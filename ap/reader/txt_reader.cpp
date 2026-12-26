#include "txt_reader.h"
#include "pal/pal_file.h"

#include <algorithm>
#include <csetjmp>
#include <cerrno>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <new>
#include <utility>
#include <string_view>
#include <sys/stat.h>
#include <unistd.h>

#include "bk_vfs_shim.h"
#include "config.h"
#include "chapter_detector.h"
#include "display_settings.h"
#include "epub/epub_marker.h"
#include "pal/pal_log.h"
#include "reader_font.h"
#include "text_codec.h"
#include "text_layout.h"

namespace reader::text {
namespace {
constexpr char TAG[] = "txt";

// Escape hatch for operator new failures during an index build. The build runs
// on one task at a time, so one file-scope jump target plus a per-task flag is
// enough. See build_index_pipeline().
jmp_buf index_oom_jump;
thread_local bool t_inside_index_build = false;
// Where the build was when the allocation failed, for the OOM report.
thread_local bool t_sd_font_was_released = false;
thread_local const char* t_oom_stage = nullptr;
thread_local size_t oom_progress_pages = 0;
thread_local size_t oom_progress_pending_size = 0;
thread_local size_t oom_progress_pending_cap = 0;
thread_local size_t oom_progress_chapters = 0;
// Transcode accounting for the index timing report; the UTF-16 page walk is a
// member function but runs on the same task as the build, like the counters
// above.
thread_local size_t t_transcode_calls = 0;
thread_local size_t t_transcode_bytes = 0;
// The advance table may live in either heap. The OOM longjmp skips destructors,
// and a leaked 64 KiB block matters only in the small internal heap, so record
// the owner here for the handler in build_index_pipeline().
thread_local uint8_t* t_index_advance = nullptr;
thread_local bool t_index_advance_psram = false;

constexpr size_t kBlockSize = IDX_READ_BLOCK_SIZE;
constexpr size_t kPageReadLimit = 16 * 1024;
constexpr uint32_t kQueueWaitMs = 30000;
// A UTF-16 index build transcodes in windows and lays out several pages from
// one window. The first window matches the old per-page budget so a page can
// always be filled from it; it doubles (up to the cap) if a page ever needs
// more. 64 KiB is the ceiling: READER_ERR_INVALID_SIZE is raised for pages
// longer than kPageReadLimit, so growing past that could not help.
constexpr size_t kUtf16FirstWindow = 4 * 1024;
constexpr size_t kUtf16MaxWindow = 64 * 1024;
// The UTF-16 walk drops the already-consumed prefix of its UTF-8 buffer once it
// is this long. The window budget is measured from the page start, so without
// compaction the budget shrinks page by page until it reaches zero and the walk
// starts asking the caller for more input on every page.
constexpr size_t kUtf16CompactThreshold = 8 * 1024;
// Upper bound of the UTF-8 buffer handed to layout. One page may never be
// longer than kPageReadLimit in raw bytes, and a window is measured in UTF-8
// bytes after transcoding, so this holds unless a file is mostly surrogate
// pairs (4 raw bytes -> 4 UTF-8 bytes, still bounded).
constexpr size_t kUtf8Slack = kPageReadLimit;

struct PsramDeleter {
  void operator()(uint8_t* value) const { pal_psram_free(value); }
};
using PsramBuffer = std::unique_ptr<uint8_t, PsramDeleter>;

// The advance table may come from either heap; remember which one owns it.
struct MixedDeleter {
  bool psram = false;
  void operator()(uint8_t* value) const {
    if (value == nullptr) return;
    if (psram) {
      pal_psram_free(value);
    } else {
      pal_internal_free(value);
    }
  }
};
using AdvanceBuffer = std::unique_ptr<uint8_t, MixedDeleter>;

// Clears t_index_advance on every normal exit from the build; a longjmp skips
// this destructor and leaves the pointer for the OOM handler to free.
class AdvanceRegistration {
 public:
  AdvanceRegistration(uint8_t* storage, bool psram) {
    t_index_advance = storage;
    t_index_advance_psram = psram;
  }
  ~AdvanceRegistration() { t_index_advance = nullptr; }
};

struct PsramWideDeleter {
  void operator()(layout::ExtendedAdvance* value) const { pal_psram_free(value); }
};
using WideBuffer = std::unique_ptr<layout::ExtendedAdvance, PsramWideDeleter>;

class SdFontRestore {
 public:
  explicit SdFontRestore(bool restore) : restore_(restore) {}
  void disarm() { restore_ = false; }
  ~SdFontRestore() {
    if (restore_) {
      const reader_err_t result = font::discover_sd_fonts();
      if (result != READER_OK && result != READER_ERR_NOT_FOUND) {
        PAL_LOGW("txt", "cannot restore SD font after indexing: %s", reader_err_name(result));
      }
    }
  }

 private:
  bool restore_ = false;
};

// FATFS splits a transfer larger than its sector window into several
// transfers, so fread() on an SD card may still write only part of a buffer
// and still return a short count even though the card holds every byte. A
// short read is therefore ambiguous: re-read the rest before deciding the
// file is damaged, otherwise the index build aborts on a healthy file.
bool read_block_fully(pal_file_t* file, uint8_t* buffer, size_t wanted, size_t* received) {
  size_t got = 0;
  while (got < wanted) {
    const size_t chunk = pal_file_read(file, buffer + got, wanted - got);
    if (chunk == 0) break;
    got += chunk;
  }
  if (received != nullptr) *received = got;
  return got == wanted;
}

// Cheap pre-filter for the UTF-16 chapter scan. A line can only match one of
// is_chapter_title()'s rules when its first non-space character is one of the
// title leads, so ordinary body lines can be rejected without transcoding them
// into a std::string. Transcoding every line was most of the scan time on a
// 326 KB UTF-16 novel.
bool utf16_line_may_be_title(const uint8_t* data, size_t begin, size_t end, bool is_le) {
  for (size_t pos = begin; pos + 2 <= end; pos += 2) {
    const uint16_t code_unit = is_le
        ? static_cast<uint16_t>(data[pos] | (data[pos + 1] << 8))
        : static_cast<uint16_t>(data[pos + 1] | (data[pos] << 8));
    // Same leading-whitespace set as is_chapter_title().
    if (code_unit == ' ' || code_unit == '\t' || code_unit == 0x3000) continue;
    return can_start_chapter_title(code_unit);
  }
  return false;
}

struct Block {
  uint8_t* data = nullptr;
  size_t size = 0;
  uint64_t offset = 0;
  int slot = -1;
  bool eof = false;
  reader_err_t error = READER_OK;
};

struct ProducerContext {
  pal_file_t* file = nullptr;
  uint64_t file_size = 0;
  uint8_t* buffers[2]{};
  reader_queue_t free_slots = nullptr;
  reader_queue_t ready_blocks = nullptr;
  int64_t read_us = 0;
  size_t read_bytes = 0;
};

void producer_task(void* argument) {
  auto* context = static_cast<ProducerContext*>(argument);
  uint64_t offset = 0;
  while (offset < context->file_size) {
    int slot = -1;
    if (!reader_queue_recv(context->free_slots, &slot, PAL_WAIT_FOREVER)) break;
    const size_t wanted = static_cast<size_t>(std::min<uint64_t>(kBlockSize, context->file_size - offset));
    const int64_t rd_start = pal_now_us();
    size_t bytes = 0;
    const bool complete = read_block_fully(context->file, context->buffers[slot], wanted, &bytes);
    context->read_us += pal_now_us() - rd_start;
    context->read_bytes += bytes;
    Block block{context->buffers[slot], bytes, offset, slot, false,
                complete ? READER_OK : READER_FAIL};
    reader_queue_send(context->ready_blocks, &block, PAL_WAIT_FOREVER);
    // A short final read still carries every byte that could be read, so it is
    // handed to the consumer (which knows the real file size) instead of
    // failing the whole build here.
    if (bytes == 0 && !complete) break;
    offset += bytes;
  }
  Block end{};
  end.offset = offset;
  end.eof = true;
  reader_queue_send(context->ready_blocks, &end, PAL_WAIT_FOREVER);
  reader_task_delete_self();
}

index_format::Metadata metadata_for(const std::string& path, uint64_t file_size,
                                    codec::Encoding encoding, bool explicit_markers) {
  struct stat info{};
  const uint64_t modified = stat(path.c_str(), &info) == 0 ? static_cast<uint64_t>(info.st_mtime) : 0;
  const auto& font = font::body_font();
  // 编码码让同名文件的不同编码、以及 EPUB 缓存，各自拥有互不覆盖的索引：
  // 同样的字节在标记语义/不同编码下分页不同，缓存格式也可能随提取器版本变化。
  const uint32_t enc_code = explicit_markers ? 3 :
      encoding == codec::Encoding::Utf16Le ? 1 :
      encoding == codec::Encoding::Utf16Be ? 2 :
      encoding == codec::Encoding::Gbk ? 4 : 0;
  return {
      file_size,
      modified,
      index_format::layout_signature(
          LAYOUT_TEXT_WIDTH,
          display::text_layout_height(),
          font.line_height, font.pixel_size, 4, font.glyph_count, enc_code,
          font::body_font_layout_hash()),
  };
}

}  // namespace

// ── Chapter scanning ─────────────────────────────────────────

bool is_ascii_sample(const uint8_t* data, size_t size) {
  for (size_t i = 0; i < size; ++i) {
    if (data[i] >= 0x80) return false;
  }
  return true;
}

/* 读一段样本并判定编码。
 *
 * 只取文件开头是不够的：有的书以纯英文前言/版权页开头，后面才是 GBK 正文，
 * 纯 ASCII 样本对 UTF-8 和 GBK 都"合法"。所以开头的样本没有高位字节时，
 * 再从文件中间取一段重新判一次。
 *
 * 缓冲区走 PSRAM：这条路径可能跑在只有 4 KiB 栈的触摸任务里（open 由
 * reading_session 调用），放一个几 KiB 的栈数组会直接踩穿。 */
codec::Encoding detect_sample_encoding(pal_file_t* file) {
  constexpr size_t kSampleBytes = 4096;
  const int64_t file_size = pal_file_size(file);
  if (file_size <= 0) return codec::Encoding::Utf8;

  uint8_t* sample = static_cast<uint8_t*>(pal_psram_malloc(kSampleBytes));
  if (sample == nullptr) {
    // 判不了编码就按 UTF-8 走：这也是以前的行为，不至于打不开书。
    PAL_LOGW(TAG, "cannot allocate %u B for encoding sample; assuming UTF-8",
             static_cast<unsigned>(kSampleBytes));
    return codec::Encoding::Utf8;
  }

  codec::Encoding guess = codec::Encoding::Utf8;
  const auto read_at = [&](uint64_t offset, size_t* got) {
    if (pal_file_seek(file, offset) != READER_OK) {
      *got = 0;
      return;
    }
    size_t bytes = 0;
    read_block_fully(file, sample, kSampleBytes, &bytes);
    *got = bytes;
  };

  size_t head = 0;
  read_at(0, &head);
  if (head != 0) {
    guess = codec::detect_encoding(sample, head);
    if (guess == codec::Encoding::Utf8 && is_ascii_sample(sample, head) &&
        static_cast<uint64_t>(file_size) > kSampleBytes) {
      size_t mid = 0;
      read_at(static_cast<uint64_t>(file_size) / 2, &mid);
      if (mid != 0) guess = codec::detect_encoding(sample, mid);
    }
  }
  pal_psram_free(sample);
  return guess;
}

void Reader::record_chapter(uint64_t offset, std::string_view utf8_line) {
  // 网文里"单独一行标题 + 下一段又以同一标题开头"极常见（第 10 章就是：
  // `第10章 生命倒计时` 的下一行是 `　　第10章 生命倒计时　　“都手牵手…”`）。
  // 后一行是正文，认成标题会让目录多出一章，并且标题页后紧跟一张几乎空白的页。
  if (!chapters_.empty() && is_duplicate_title(chapters_.back().title, utf8_line)) {
    return;
  }
  chapters_.push_back({offset, 0, std::string(trim_chapter_title(utf8_line))});
}

void Reader::scan_chapters(const uint8_t* data, size_t size, uint64_t base_offset) {
  size_t pos = 0;
  // Chapter titles are only ever line starts, and a block begins at an
  // arbitrary byte offset: its first line is normally the tail of a line whose
  // start lives in the previous block. Judging that tail on its own would
  // report a phantom chapter and force a bogus page break, so it is skipped
  // (the previous block already saw the line in full, or will see it next).
  if (base_offset != 0) {
    while (pos < size && data[pos] != '\n' && data[pos] != '\r') ++pos;
    if (pos >= size) return;  // whole block is mid-line
    if (data[pos] == '\r') ++pos;
    if (pos < size && data[pos] == '\n') ++pos;
  }
  while (pos < size) {
    const size_t line_start = pos;
    // Find end of line (\n, \r, or end of data)
    while (pos < size && data[pos] != '\n' && data[pos] != '\r') ++pos;
    const size_t line_end = pos;
    // A line that runs to the very end of the block may continue in the next
    // block, so this is only a prefix of it. Never judge a prefix: a shorter
    // line can match a title rule that the full line would not. The next
    // block's scan starts right after the real line ending, so the title is
    // still found exactly once, by the block that sees the whole line.
    if (pos >= size) break;
    // Skip line ending bytes
    if (data[pos] == '\r') ++pos;
    if (pos < size && data[pos] == '\n') ++pos;

    const std::string_view line(reinterpret_cast<const char*>(data + line_start), line_end - line_start);
    if (is_chapter_title(line)) {
      record_chapter(base_offset + line_start, line);
    }
  }
}

void Reader::scan_chapters_utf16(const uint8_t* data, size_t size, uint64_t base_offset, bool is_le) {
  // Read code unit helper
  auto read_cu = [is_le](const uint8_t* p) -> uint16_t {
    if (is_le) return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
    return static_cast<uint16_t>(p[1]) | (static_cast<uint16_t>(p[0]) << 8);
  };

  size_t pos = 0;
  // Skip BOM if this block starts at the very beginning of the file
  if (base_offset == 0 && size >= 2 && read_cu(data) == 0xfeff) pos = 2;
  // Blocks start at arbitrary byte offsets, so a non-first block opens with the
  // tail of a line that the previous block already handled. Skip it for the
  // same reason as in scan_chapters(): a line tail is not a line.
  if (base_offset != 0) {
    while (pos + 2 <= size) {
      const uint16_t cu = read_cu(data + pos);
      if (cu == 0x000a || cu == 0x000d) break;
      pos += 2;
    }
    if (pos + 2 > size) return;  // whole block is mid-line
    if (read_cu(data + pos) == 0x000d) pos += 2;
    if (pos + 2 <= size && read_cu(data + pos) == 0x000a) pos += 2;
  }

  // One scratch buffer for every candidate line, so titles do not allocate a
  // fresh string (and body lines do not allocate at all).
  std::string utf8_line;
  utf8_line.reserve(128);

  while (pos + 2 <= size) {
    const size_t line_start = pos;
    // Find end of line (U+000A \n, U+000D \r, or end of data)
    while (pos + 2 <= size) {
      const uint16_t cu = read_cu(data + pos);
      if (cu == 0x000a || cu == 0x000d) break;
      pos += 2;
    }
    // A line running to the end of the block may continue in the next block;
    // judging this prefix could match a rule the full line would not.
    if (pos + 2 > size) break;
    const size_t line_end = pos;
    // Skip line ending code units
    {
      const uint16_t cu = read_cu(data + pos);
      if (cu == 0x000d) pos += 2;
      if (pos + 2 <= size && read_cu(data + pos) == 0x000a) pos += 2;
    }

    // Transcode only lines that could possibly be titles; is_chapter_title()
    // would reject the rest on their first character anyway.
    const size_t line_raw_size = line_end - line_start;
    if (line_raw_size > 0 &&
        utf16_line_may_be_title(data, line_start, line_end, is_le)) {
      utf8_line.clear();
      codec::transcode_utf16_to_utf8(data + line_start, line_raw_size,
                                      is_le, false, utf8_line);
      if (is_chapter_title(utf8_line)) {
        record_chapter(base_offset + line_start, utf8_line);
      }
    }
  }
}

void Reader::scan_chapters_gbk(const uint8_t* data, size_t size,
                               uint64_t base_offset) {
  // GBK 的尾字节范围是 0x40..0xFE，不含 0x0A/0x0D，所以可以直接按字节找行尾，
  // 双字节字符不会被切开 —— 这一点让 GBK 比 UTF-16 好处理得多。
  //
  // 判断标题前只解"第一个非空白字符"这一个字；正文行连转码都不做。整行
  // 转码是 UTF-16 扫描里最耗时的一步（326 KB 的书里占了大部分扫描时间）。
  size_t pos = 0;
  // 块从任意偏移开始，它的第一行通常是上一块某行的尾巴：尾巴不是行首，
  // 拿它做判断会造出幽灵章节（与 scan_chapters 同理）。
  if (base_offset != 0) {
    while (pos < size && data[pos] != '\n' && data[pos] != '\r') ++pos;
    if (pos >= size) return;  // 整块都在行中间
    if (data[pos] == '\r') ++pos;
    if (pos < size && data[pos] == '\n') ++pos;
  }

  std::string utf8_line;
  utf8_line.reserve(128);
  while (pos < size) {
    const size_t line_start = pos;
    while (pos < size && data[pos] != '\n' && data[pos] != '\r') ++pos;
    // 行尾正好落在块边界上时，这行可能还有下文，交给下一块判断。
    if (pos >= size) break;
    const size_t line_end = pos;
    if (data[pos] == '\r') ++pos;
    if (pos < size && data[pos] == '\n') ++pos;
    if (line_end == line_start) continue;

    uint32_t first = 0;
    bool found = false;
    for (size_t probe = line_start; probe < line_end;) {
      uint32_t cp = 0;
      const size_t used = codec::gbk_decode_one(data + probe, line_end - probe, &cp);
      probe += used == 0 ? 1 : used;
      // 与 is_chapter_title() 忽略的前导空白一致（含全角空格）。
      if (cp == ' ' || cp == '\t' || cp == 0x3000) continue;
      first = cp;
      found = true;
      break;
    }
    if (!found || !can_start_chapter_title(first)) continue;

    utf8_line.clear();
    codec::transcode_gbk_to_utf8(data + line_start, line_end - line_start, utf8_line);
    if (is_chapter_title(utf8_line)) {
      record_chapter(base_offset + line_start, utf8_line);
    }
  }
}

void Reader::map_chapters_to_pages(const index_format::OffsetVector& offsets) {
  if (chapters_.empty() || offsets.empty()) return;
  for (auto& ch : chapters_) {
    const auto it = std::upper_bound(offsets.begin(), offsets.end(), ch.offset);
    ch.page = static_cast<uint32_t>(it - offsets.begin());
    if (ch.page > 0) --ch.page;
  }
}

// ── Reader implementation ────────────────────────────────────

Reader::~Reader() { close(); }

reader_err_t Reader::open(const char* path) { return open(path, OpenOptions{}); }

reader_err_t Reader::open(const char* path, OpenOptions options) {
  close();
  explicit_markers_ = options.explicit_markers;
  if (path == nullptr) {
    explicit_markers_ = false;
    return READER_ERR_INVALID_ARG;
  }
  file_ = pal_file_open_read(path);
  if (file_ == nullptr) {
    PAL_LOGW(TAG, "cannot open %s: errno=%d", path, errno);
    explicit_markers_ = false;
    return READER_ERR_NOT_FOUND;
  }
  path_ = path;
  index_ = {};
  chapters_.clear();

  // Detect encoding: a BOM is decisive, otherwise the sniffed encoding is only
  // a guess. GBK has no BOM at all, so a Chinese TXT downloaded from the web
  // (GBK) and a UTF-8 TXT look identical from the first four bytes -- the
  // content has to be looked at.
  encoding_ = codec::Encoding::Utf8;
  {
    uint8_t bom[4]{};
    if (pal_file_read(file_, bom, sizeof(bom)) > 0) {
      encoding_ = codec::sniff_encoding(bom, sizeof(bom));
    }
    (void)pal_file_seek(file_, 0);
  }
  if (encoding_ == codec::Encoding::Utf8) {
    encoding_ = detect_sample_encoding(file_);
    (void)pal_file_seek(file_, 0);
  }
  PAL_LOGI(TAG, "encoding detected: %s%s",
           encoding_ == codec::Encoding::Utf16Le ? "UTF-16-LE" :
           encoding_ == codec::Encoding::Utf16Be ? "UTF-16-BE" :
           encoding_ == codec::Encoding::Gbk ? "GBK" : "UTF-8",
           explicit_markers_ ? " (EPUB markers)" : "");
  if (explicit_markers_ && encoding_ != codec::Encoding::Utf8) {
    // 缓存写入端永远输出 UTF-8；其它编码下继续按 ASCII 解析标记行只会
    // 得到乱码，直接拒绝。
    PAL_LOGE(TAG, "EPUB cache is not UTF-8");
    close();
    return READER_ERR_NOT_SUPPORTED;
  }
  return READER_OK;
}

void Reader::close() {
  /* 空操作保护。Session::open() 先 close() 一次，Reader::open() 开头又
   * close() 一次；没有这道判断时 "reader closed" 会连打两行（日志里确实
   * 出现过），而且把已经释放的容器再 swap 一遍纯属浪费。 */
  if (file_ == nullptr) return;
  pal_file_close(file_);
  file_ = nullptr;

  // Release the containers, not just their contents. `index_ = {}` and
  // `chapters_.clear()` keep both objects alive and can leave allocator blocks
  // behind (std::deque even keeps its map). Those leftovers are small, but a
  // small allocation in the middle of the free PSRAM is enough to split the
  // heap and make the next multi-MiB font allocation fail. Swapping in fresh
  // objects makes every reader-owned PSRAM block go back to the heap.
  std::string().swap(path_);
  PageIndex empty_index;
  std::swap(index_, empty_index);
  std::vector<Chapter>().swap(chapters_);
  encoding_ = codec::Encoding::Utf8;
  explicit_markers_ = false;

  PAL_LOGI(TAG, "reader closed: psram free=%u largest=%u",
           static_cast<unsigned>(pal_psram_free_size()),
           static_cast<unsigned>(pal_psram_largest_free_block()));
}

bool Reader::index_needs_rebuild() {
  if (file_ == nullptr) return true;
  const int64_t probe = pal_file_size(file_);
  if (probe < 0) return true;
  const uint64_t end = static_cast<uint64_t>(probe);
  const auto metadata = metadata_for(path_, end, encoding_, explicit_markers_);
  PageIndex check;
  return load_index(metadata, check) != READER_OK;
}

bool Reader::index_is_fresh() {
  if (file_ == nullptr) return false;
  const int64_t probe = pal_file_size(file_);
  if (probe < 0) return false;
  const uint64_t end = static_cast<uint64_t>(probe);
  const auto metadata = metadata_for(path_, end, encoding_, explicit_markers_);

  // Header-only probe: kHeaderSize bytes, no CRC, no page table. The caller runs
  // this before the blocking open, so it must not read the whole index; the
  // full check stays in load_index().
  pal_file_t* stored = pal_file_open_read(index_path().c_str());
  if (stored == nullptr) return false;
  uint8_t header[index_format::kHeaderSize];
  const int64_t stored_size = pal_file_size(stored);
  bool ok = stored_size >= static_cast<int64_t>(index_format::kHeaderSize) &&
            pal_file_seek(stored, 0) == READER_OK &&
            pal_file_read_exact(stored, header, sizeof header) != 0;
  pal_file_close(stored);
  if (!ok) return false;
  // index_format::decode() checks exactly these header fields before it looks
  // at the body, so a header match here means the body would at least be
  // considered; a CRC failure is the rare case this fast path tolerates.
  return index_format::header_matches(header, sizeof header, metadata);
}

reader_err_t Reader::seek(uint64_t offset) {
  if (file_ == nullptr || offset > static_cast<uint64_t>(INT64_MAX)) return READER_ERR_INVALID_STATE;
  return pal_file_seek(file_, offset);
}

std::string Reader::index_path() const { return path_ + IDX_EXT; }

reader_err_t Reader::load_index(const index_format::Metadata& metadata, PageIndex& index) {
  pal_file_t* stored = pal_file_open_read(index_path().c_str());
  if (stored == nullptr) return READER_ERR_NOT_FOUND;
  if (pal_file_size(stored) < 0) { pal_file_close(stored); return READER_FAIL; }
  const int64_t size = pal_file_size(stored);
  if (size < 0 || pal_file_seek(stored, 0) != READER_OK) { pal_file_close(stored); return READER_FAIL; }
  std::vector<uint8_t> bytes(static_cast<size_t>(size));
  const bool read_ok = bytes.empty() || pal_file_read_exact(stored, bytes.data(), bytes.size()) != 0;
  pal_file_close(stored);
  if (!read_ok) return READER_FAIL;

  std::vector<index_format::ChapterRecord> records;
  if (!index_format::decode(bytes.data(), bytes.size(), metadata, index.offsets, records)) {
    return READER_ERR_INVALID_CRC;
  }
  if (index.offsets.front() != 0 || index.offsets.back() > metadata.file_size ||
      !std::is_sorted(index.offsets.begin(), index.offsets.end())) return READER_ERR_INVALID_SIZE;
  index.file_size = metadata.file_size;

  chapters_.clear();
  chapters_.reserve(records.size());
  for (const auto& r : records) {
    chapters_.push_back({r.offset, 0, r.title});
  }
  map_chapters_to_pages(index.offsets);
  return READER_OK;
}

reader_err_t Reader::save_index(const index_format::Metadata& metadata, const PageIndex& index) {
  // Build chapter records from chapters_
  std::vector<index_format::ChapterRecord> records;
  records.reserve(chapters_.size());
  for (const auto& ch : chapters_) {
    records.push_back({ch.offset, ch.title});
  }

  std::vector<uint8_t> bytes;
  if (!index_format::encode(metadata, index.offsets, records, bytes)) return READER_ERR_INVALID_SIZE;
  const std::string target = index_path();
  const std::string temporary = target + IDX_TEMP_SUFFIX;
  pal_file_t* output = pal_file_open_write(temporary.c_str());
  if (output == nullptr) return READER_FAIL;
  /* pal_file_close() 内部会 fsync，保证 .ridx 落盘后再 rename */
  const size_t written = pal_file_write(output, bytes.data(), bytes.size());
  bool ok = written == bytes.size();
  if (!ok) {
    PAL_LOGW(TAG, "short RIDX write: %u/%u bytes",
             static_cast<unsigned>(written), static_cast<unsigned>(bytes.size()));
  }
  if (pal_file_close(output) != READER_OK) ok = false;
  /* 必须走 bk_vfs_*：本工程故意不 include bk_posix.h（它的宏会劫持
   * C++ 成员函数名），于是裸 unlink()/rename() 链接到的是 newlib 的
   * 桩函数（lib_a-rename.o / lib_a-unlinkr.o），一律返回 -1——索引
   * 明明写成功了，“改名”却永远失败，整本书等于没索引，打开后 0 页。
   * bk_vfs_shim.h 里已有对应声明。 */
  if (!ok) { bk_vfs_unlink(temporary.c_str()); return READER_FAIL; }
  bk_vfs_unlink(target.c_str());
  if (bk_vfs_rename(temporary.c_str(), target.c_str()) != 0) {
    PAL_LOGW(TAG, "cannot rename %s -> %s", temporary.c_str(), target.c_str());
    bk_vfs_unlink(temporary.c_str());
    return READER_FAIL;
  }
  return READER_OK;
}

reader_err_t Reader::build_index_pipeline(const index_format::Metadata& metadata, PageIndex& index) {
  // The pagination loop keeps growing std::string / std::vector objects for a
  // whole book. This build uses -fno-exceptions, so operator new cannot report
  // failure by throwing: with no new_handler installed, libstdc++ aborts and
  // the device reboots with a bare backtrace in __cxa_allocate_exception.
  // Install a handler for the duration of the build that unwinds the index
  // builder instead of rebooting, and keep it quiet when some unrelated task
  // is the one that ran out of memory.
  // Remember whether the SD font was in use so the OOM path can put it back:
  // build_index_pipeline_impl() releases it and relies on SdFontRestore, whose
  // destructor a longjmp never runs.
  t_sd_font_was_released = false;
  const std::new_handler previous = std::set_new_handler([] {
    if (t_inside_index_build) longjmp(index_oom_jump, 1);
    abort();
  });
  t_inside_index_build = true;
  reader_err_t result = READER_ERR_NO_MEM;
  if (setjmp(index_oom_jump) == 0) {
    result = build_index_pipeline_impl(metadata, index);
  } else {
    // Every container that survived the longjmp is dropped so the caller
    // restarts from a clean state.
    PAL_LOGE(TAG, "OOM during index build: stage=%s pages=%u pending=%u/%u chapters=%u | "
                  "psram free=%u largest=%u | internal free=%u largest=%u",
             t_oom_stage != nullptr ? t_oom_stage : "unknown",
             static_cast<unsigned>(oom_progress_pages),
             static_cast<unsigned>(oom_progress_pending_size),
             static_cast<unsigned>(oom_progress_pending_cap),
             static_cast<unsigned>(oom_progress_chapters),
             static_cast<unsigned>(pal_psram_free_size()),
             static_cast<unsigned>(pal_psram_largest_free_block()),
             static_cast<unsigned>(pal_internal_free_size()),
             static_cast<unsigned>(pal_internal_largest_free_block()));
    // The longjmp unwound build_index_pipeline_impl without running its
    // destructors: the released SD font, the advance table and both 512 KiB
    // read blocks are still owned by nobody. Free the table in the heap that
    // allocated it -- a leaked 64 KiB internal block would permanently shrink
    // the SRAM heap -- then restore the font and let the freed PSRAM go back to
    // the heap, otherwise the next attempt starts from a worse place than this
    // one did.
    if (t_index_advance != nullptr) {
      if (t_index_advance_psram) {
        pal_psram_free(t_index_advance);
      } else {
        pal_internal_free(t_index_advance);
      }
      t_index_advance = nullptr;
    }
    if (t_sd_font_was_released) {
      const reader_err_t restored = font::discover_sd_fonts();
      if (restored != READER_OK && restored != READER_ERR_NOT_FOUND) {
        PAL_LOGW(TAG, "cannot restore SD font after OOM: %s", reader_err_name(restored));
      }
    }
    index = {};
    chapters_.clear();
  }
  t_inside_index_build = false;
  std::set_new_handler(previous);
  return result;
}

// UTF-16 pagination.
//
// The previous implementation transcoded, per page, "at least 4 KiB of UTF-8
// into a cleared buffer", laid out once, and -- if the page had not filled --
// doubled the window and retried from scratch. Two mistakes compounded:
//
//   1. The retry cleared the buffer, so every byte transcoded beyond the page
//      boundary was thrown away and transcoded again next round.
//   2. The window started at 4 KiB for every page, so every page re-climbed the
//      same doubling ladder instead of reusing what the previous page learned.
//
// Together they re-transcoded each page's neighbourhood ~5.7 times over
// (~50x write amplification). A 326 KB UTF-16 book spent 91 s of a 98 s build
// in this loop while doing only 1 s of actual layout.
//
// Now one window is transcoded once and consumed by several pages, and the
// window size carries over to the next block. Page boundaries are unchanged:
// layout sees exactly the same UTF-8 stream, and consumed bytes are mapped back
// to raw UTF-16 bytes with the same helper as before.
void Reader::build_transcoded_pages(const std::string& raw, size_t& raw_cursor,
                                    uint64_t pending_offset, bool at_eof,
                                    const font::Font& layout_font,
                                    const uint8_t* bmp_advances,
                                    const layout::ExtendedAdvance* wide_advances,
                                    size_t wide_count, codec::Encoding encoding,
                                    size_t& utf8_cursor,
                                    size_t& window, std::string& utf8_buf,
                                    size_t& raw_after_window,
                                    layout::Page& page, PageIndex& index,
                                    reader_err_t& result, bool& done,
                                    int64_t& transcode_us, int64_t& layout_us) {
  // GBK 与 UTF-16 走的是同一条流水线：两者都不是 UTF-8，都要"按窗口转码 ->
  // 排版 -> 把排版消耗的 UTF-8 字节映射回原始字节"。区别只有两处 —— 转码
  // 函数、以及映射函数（UTF-16 可以直接数码元，GBK 必须重走原始字节）。
  const bool is_gbk = (encoding == codec::Encoding::Gbk);
  const bool is_le = (encoding == codec::Encoding::Utf16Le);
  // Budget in UTF-8 bytes a page may see past its own start. The firmware hands
  // layout a whole window (>= kUtf16FirstWindow), which is deliberately much
  // more than one page: layout_page() looks at the remaining input to decide
  // the last line, and a window that barely fits a page makes the last pages
  // of a book paginate differently from a full window.
  while (!done && raw_cursor < raw.size()) {
    const uint64_t page_offset = pending_offset + raw_cursor;

    layout::Config config;
    config.width = LAYOUT_TEXT_WIDTH;
    config.height = display::text_layout_height();
    config.line_height = layout_font.line_height;
    config.tab_columns = 4;
    config.source_offset = page_offset;
    config.beginning_of_file = page_offset == 0;
    config.bmp_advances = bmp_advances;
    config.extended_advances = wide_advances;
    config.extended_count = wide_count;
    config.position_glyphs = false;
    config.break_before_chapter = true;
    config.collect_glyphs = false;   // only page boundaries are needed
    config.markers = explicit_markers_;
    const int max_lines = config.height / config.line_height;

    // Make sure the buffer holds input for the page about to be laid out. The
    // buffer is transcoded in windows so a book never has to be held in memory,
    // but a window boundary is an arbitrary point in the text: layout stops
    // there because it has no more input, not because the page is full. A page
    // that ended at a window edge used to be committed as-is, so a paragraph
    // was cut in half across the page break ("由老师擅自" / "决定学长的未来").
    // Whenever a page comes out short of a full screen and the file has more
    // text, the window is extended and the page is laid out again from the same
    // page offset.
    //
    // Buffer layout: utf8_buf[0..utf8_cursor) is already consumed by previous
    // pages, utf8_cursor is the page start, and the buffer ends at raw offset
    // raw_after_window of `raw`. `window` is the UTF-8 budget of one transcode
    // pass, measured from the page start.
    if (utf8_cursor >= utf8_buf.size()) {
      // Nothing buffered for this page. Transcode a fresh window from the page
      // start; raw_cursor stays put because it is the page's raw offset and is
      // advanced below by exactly what the page consumes.
      utf8_buf.clear();
      utf8_cursor = 0;
      raw_after_window = raw_cursor;
    }

    // Grow until the page either fills, ends at a chapter title, or the file
    // runs out. One growth step transcodes only what the buffer does not hold
    // yet, so nothing is transcoded twice and the buffer never shrinks.
    for (;;) {
      // Top up the buffer to the current window budget, if there is raw input
      // left and the budget has room for more.
      const size_t held = utf8_buf.size();
      if (raw_after_window < raw.size() && window > utf8_cursor + held) {
        t_oom_stage = "transcode_window";
        const int64_t tc_start = pal_now_us();
        // The window is transcoded from the page start. `raw_cursor` must stay
        // there: it is the raw offset of the page about to be laid out, and it
        // is advanced below by exactly the raw bytes that page consumes.
        // Advancing it here as well (by the whole window) made every page that
        // starts right after a window look like it began a whole window further
        // into the file, which produced page spans of 27-53 KB instead of
        // ~1 KB. read_page() rejects anything over kPageReadLimit (16 KiB), so
        // every page past the first window boundary failed to load and the book
        // looked unsupported.
        const size_t extra_raw = is_gbk
            ? codec::transcode_gbk_to_utf8_limit(
                  reinterpret_cast<const uint8_t*>(raw.data() + raw_after_window),
                  raw.size() - raw_after_window, window - utf8_cursor - held,
                  utf8_buf)
            : codec::transcode_utf16_to_utf8_limit(
                  reinterpret_cast<const uint8_t*>(raw.data() + raw_after_window),
                  raw.size() - raw_after_window, is_le,
                  // The BOM must stay in the buffer. Layout already skips a UTF-8
                  // BOM at the beginning of the file, and dropping it here instead
                  // made the buffer no longer start at raw_cursor: page N's UTF-8
                  // consumption was mapped back to raw bytes without those 2 BOM
                  // bytes, so every page from the second one on started one
                  // character too early. That page then opened with the previous
                  // page's trailing newline, which costs a line of its own, and the
                  // last line of real text was pushed off the bottom and never
                  // drawn -- characters vanishing at every page break.
                  false, window - utf8_cursor - held, utf8_buf);
        transcode_us += pal_now_us() - tc_start;
        t_transcode_calls = t_transcode_calls + 1;
        t_transcode_bytes = t_transcode_bytes + (utf8_buf.size() - held);
        // A lone high surrogate at the window edge is deliberately left
        // unconsumed so a pair is never split; the next window picks it up. If
        // the input really ends there, nothing more can be transcoded.
        raw_after_window += extra_raw;
      }

      if (utf8_cursor >= utf8_buf.size()) {
        // Nothing was transcoded for this page. At EOF this is trailing garbage
        // -- an odd trailing byte or half a surrogate pair -- so the build is
        // simply finished (the caller's at_eof check treats it the same way).
        // Before EOF the input is not what the sniffer thought it was.
        if (!at_eof) result = READER_ERR_INVALID_SIZE;
        return;
      }

      const std::string_view layout_input(utf8_buf.data() + utf8_cursor,
                                          utf8_buf.size() - utf8_cursor);
      const int64_t layout_start = pal_now_us();
      t_oom_stage = "layout_page";
      layout::layout_page_into(page, layout_input, layout_font, config);
      layout_us += pal_now_us() - layout_start;

      // page.line_count, not page.lines.size(): see the UTF-8 loop below.
      const bool complete_page = page.line_count >= max_lines ||
                                 page.ended_at_chapter_break || page.forced_break;
      if (page.consumed_bytes == 0 || page.consumed_bytes > layout_input.size()) {
        result = READER_ERR_INVALID_SIZE;
        done = true;
        return;
      }
      // The page stopped at the end of the buffer without filling. That is a
      // window edge, not a page end: extend the window and lay the page out
      // again from the same offset.
      if (complete_page || page.consumed_bytes != layout_input.size()) break;
      if (raw_after_window < raw.size()) {
        if (window < kUtf16MaxWindow) {
          window = std::min(window * 2, kUtf16MaxWindow);
          continue;
        }
        // The window is at its cap and still cannot fill one page: the page is
        // longer than kPageReadLimit could ever serve, so more transcoding would
        // not help. Commit it rather than spin.
        PAL_LOGW(TAG, "page at raw %u does not fill with a %u KiB window (lines=%u/%d)",
                 static_cast<unsigned>(raw_cursor),
                 static_cast<unsigned>(window / 1024),
                 static_cast<unsigned>(page.line_count), max_lines);
        break;
      }
      // The block itself ran out. Committing here would cut the paragraph at a
      // 512 KiB block edge, which is just as arbitrary as a window edge: ask
      // for the next block and retry this page. Only the real end of the file
      // makes a short page legitimate.
      if (!at_eof) {
        return;
      }
      break;
    }

    t_oom_stage = "offsets_push_back";
    index.offsets.push_back(page_offset);
    if (index.offsets.size() <= 20 || (index.offsets.size() % 200) == 0) {
      PAL_LOGI(TAG, "index progress: pages=%u raw=%u/%u psram_free=%u largest=%u int_free=%u largest=%u",
               static_cast<unsigned>(index.offsets.size()),
               static_cast<unsigned>(raw_cursor), static_cast<unsigned>(raw.size()),
               static_cast<unsigned>(pal_psram_free_size()),
               static_cast<unsigned>(pal_psram_largest_free_block()),
               static_cast<unsigned>(pal_internal_free_size()),
               static_cast<unsigned>(pal_internal_largest_free_block()));
    }

    // Map UTF-8 consumed bytes back to raw bytes consumed. The prefix is at a
    // character boundary because layout stops on one.
    //
    // UTF-16 can count code units; GBK cannot (one or two raw bytes per
    // character, and some characters have more than one CP936 spelling), so it
    // walks the raw window with the same decoder that produced the UTF-8.
    const size_t raw_consumed = is_gbk
        ? codec::gbk_raw_bytes_for_utf8_prefix(
              reinterpret_cast<const uint8_t*>(raw.data() + raw_cursor),
              raw_after_window - raw_cursor, page.consumed_bytes)
        : codec::utf8_prefix_to_utf16_raw_bytes(
              utf8_buf.data() + utf8_cursor, page.consumed_bytes);
    utf8_cursor += page.consumed_bytes;
    raw_cursor += raw_consumed;

    // Drop the consumed prefix once it is large enough to matter. The window
    // budget is measured from the page start, so without this the budget would
    // shrink page by page and eventually reach zero while the buffer still had
    // room to grow. raw_after_window is an absolute raw offset, so dropping
    // UTF-8 bytes does not affect it.
    if (utf8_cursor >= kUtf16CompactThreshold) {
      utf8_buf.erase(0, utf8_cursor);
      utf8_cursor = 0;
    }
  }
}

reader_err_t Reader::build_index_pipeline_impl(const index_format::Metadata& metadata, PageIndex& index) {
  if (seek(0) != READER_OK) return READER_FAIL;

  // The build needs roughly 2.7 MiB of scratch PSRAM (two 512 KiB blocks, the
  // pending reserve and the advance tables). Releasing the SD font used to
  // guarantee that headroom, but reloading it afterwards costs 0.3-1 s from the
  // card. Only drop the font when the largest free block is too small for the
  // buffers; otherwise keep it and skip the reload.
  constexpr size_t kPsramHeadroomForRetainedFont = 4 * 1024 * 1024;
  const auto& source_font = font::body_font();
  const bool release_sd_font =
      font::sd_font_loaded() &&
      pal_psram_largest_free_block() < kPsramHeadroomForRetainedFont;
  const uint8_t fallback_advance = static_cast<uint8_t>(
      std::clamp(font::advance(source_font, 0xfffd), 1, 255));
  const font::Glyph fallback_glyph{0xfffd, 0, 0, 0, 0,
                                   static_cast<int16_t>(fallback_advance), 0, 0};
  font::Font layout_font = source_font;
  SdFontRestore restore_guard(release_sd_font);

  // One byte per BMP codepoint. Prefer internal SRAM: PSRAM is mapped
  // non-cacheable by the MPU in this build, so every miss goes over QSPI, and
  // layout reads one entry per input character. But the SRAM heap is only
  // ~116 KiB (most of it task stacks) and on BK7258 it had 69000 bytes free at
  // index time: an unconditional 64 KiB allocation left 3464, and
  // rtos_core0_create_thread() then failed with kGeneralErr for index_sd's
  // 4 KiB stack. Only take internal memory when the table plus everything the
  // build allocates after it still fits: the producer stack and TCB, the two
  // queues, and a margin for tasks that allocate while the build runs.
  constexpr size_t kAdvanceBytes = 65536;
  constexpr size_t kInternalReserve =
      4096 +                    // index_sd stack
      1024 +                    // its TCB plus the queue objects
      4096;                     // headroom for concurrent SRAM allocations
  bool advance_in_psram = false;
  uint8_t* advance_storage = nullptr;
  if (pal_internal_free_size() >= kAdvanceBytes + kInternalReserve) {
    advance_storage = static_cast<uint8_t*>(pal_internal_malloc(kAdvanceBytes));
  }
  if (advance_storage == nullptr) {
    advance_storage = static_cast<uint8_t*>(pal_psram_malloc(kAdvanceBytes));
    advance_in_psram = true;
  }
  AdvanceBuffer bmp_advances(advance_storage, MixedDeleter{advance_in_psram});
  if (!bmp_advances) return READER_ERR_NO_MEM;
  AdvanceRegistration advance_registration(bmp_advances.get(), advance_in_psram);
  PAL_LOGI(TAG, "bmp_advances: %s (internal free=%u largest=%u, psram free=%u)",
           advance_in_psram ? "PSRAM (SRAM headroom too small)" : "internal SRAM",
           static_cast<unsigned>(pal_internal_free_size()),
           static_cast<unsigned>(pal_internal_largest_free_block()),
           static_cast<unsigned>(pal_psram_free_size()));
  std::memset(bmp_advances.get(), fallback_advance, 65536);
  for (uint32_t i = 0; i < source_font.glyph_count; ++i) {
    const auto& glyph = source_font.glyphs[i];
    if (glyph.codepoint <= 0xffff) {
      bmp_advances.get()[glyph.codepoint] = static_cast<uint8_t>(
          std::clamp<int>(glyph.advance, 1, 255));
    }
  }

  // Characters outside the BMP do not fit the 64 KiB per-codepoint table, and
  // the font storage (glyph metrics included) is about to be released, so their
  // advances are copied out first. Without this the indexer measured them as
  // the notdef glyph while the renderer measured them at their real width, and
  // the two disagreed about line breaks for any book containing CJK
  // Extension B ideographs or emoji.
  size_t wide_count = 0;
  for (uint32_t i = 0; i < source_font.glyph_count; ++i) {
    if (source_font.glyphs[i].codepoint > 0xffff) ++wide_count;
  }
  WideBuffer wide_advances;
  if (wide_count != 0) {
    wide_advances.reset(static_cast<layout::ExtendedAdvance*>(pal_psram_malloc(
        wide_count * sizeof(layout::ExtendedAdvance))));
    if (wide_advances) {
      size_t next = 0;
      for (uint32_t i = 0; i < source_font.glyph_count && next < wide_count; ++i) {
        const auto& glyph = source_font.glyphs[i];
        if (glyph.codepoint <= 0xffff) continue;
        wide_advances.get()[next++] = {glyph.codepoint,
                                 static_cast<uint8_t>(std::clamp<int>(glyph.advance, 1, 255))};
      }
    } else {
      PAL_LOGW(TAG, "cannot store %u advances above U+FFFF; those glyphs use the fallback width",
               static_cast<unsigned>(wide_count));
      wide_count = 0;
    }
  }

  if (release_sd_font) {
    layout_font = {source_font.pixel_size, source_font.line_height, source_font.ascender,
                   source_font.descender, 1, 0, &fallback_glyph, nullptr};
    font::release_sd_font();
    t_sd_font_was_released = true;
    PAL_LOGI(TAG, "released SD font for index build (psram largest=%u)",
             static_cast<unsigned>(pal_psram_largest_free_block()));
  } else if (font::sd_font_loaded()) {
    PAL_LOGI(TAG, "keeping SD font during index build (psram largest=%u)",
             static_cast<unsigned>(pal_psram_largest_free_block()));
  }

  const int64_t t_after_metrics = pal_now_us();
  PsramBuffer buffers[2];
  for (auto& buffer : buffers) {
    buffer.reset(static_cast<uint8_t*>(pal_psram_malloc(kBlockSize)));
    if (!buffer) return READER_ERR_NO_MEM;
  }
  const int64_t t_after_buffers = pal_now_us();

  std::string pending;
  std::string utf8_buf;
  // pending must never reallocate once the loop starts. std::string::erase()
  // keeps the capacity, so a reserve of "one block" is not enough: after the
  // first erase() the size is near zero for an instant and the next append()
  // has to grow the buffer again, asking for a fresh contiguous block while
  // the old one is still alive. That doubling hits a fragmented PSRAM heap
  // even with megabytes free, and the build died with READER_ERR_NO_MEM on the
  // second block of a large book. Reserve at least two blocks so a full block
  // can be appended on top of the not-yet-consumed tail without growing, and
  // only fall back to letting it grow for unexpectedly large chapter pages.
  constexpr size_t kPendingSlack = 2 * kBlockSize + kPageReadLimit;
  pending.reserve(kPendingSlack);
  utf8_buf.reserve(kUtf8Slack);
  const int64_t t_after_reserve = pal_now_us();
  // Print the memory picture right before the loop starts: the largest free
  // block matters more than the free total, because every PSRAM request must
  // be satisfied from one contiguous region.
  PAL_LOGI(TAG, "index setup timing: buffers=%lld ms reserve=%lld ms",
           static_cast<long long>((t_after_buffers - t_after_metrics) / 1000),
           static_cast<long long>((t_after_reserve - t_after_buffers) / 1000));
  PAL_LOGI(TAG, "index memory: psram free=%u largest=%u | internal free=%u largest=%u | pending cap=%u",
           static_cast<unsigned>(pal_psram_free_size()),
           static_cast<unsigned>(pal_psram_largest_free_block()),
           static_cast<unsigned>(pal_internal_free_size()),
           static_cast<unsigned>(pal_internal_largest_free_block()),
           static_cast<unsigned>(pending.capacity()));
  // Print the pagination settings that are actually in effect: a positional
  // Config initialiser can silently assign the wrong field, and a wrong
  // collect_glyphs or break_before_chapter changes both speed and page breaks
  // without any compile error.
  PAL_LOGI(TAG, "index layout: collect_glyphs=off break_before_chapter=on non_bmp_advances=%u",
           static_cast<unsigned>(wide_count));

  index = {};
  index.file_size = metadata.file_size;
  chapters_.clear();

  reader_queue_t free_slots = reader_queue_create(2, sizeof(int));
  reader_queue_t ready_blocks = reader_queue_create(2, sizeof(Block));
  if (free_slots == nullptr || ready_blocks == nullptr) {
    if (free_slots) reader_queue_delete(free_slots);
    if (ready_blocks) reader_queue_delete(ready_blocks);
    return READER_ERR_NO_MEM;
  }
  int slots[] = {0, 1};
  reader_queue_send(free_slots, &slots[0], PAL_NO_WAIT);
  reader_queue_send(free_slots, &slots[1], PAL_NO_WAIT);
  ProducerContext context{file_, metadata.file_size, {buffers[0].get(), buffers[1].get()}, free_slots, ready_blocks};

  if (reader_task_create_on_core(0, producer_task, "index_sd", 4096, &context, 5) != 0) {
    reader_queue_delete(free_slots); reader_queue_delete(ready_blocks); return READER_ERR_NO_MEM;
  }

  size_t pending_cursor = 0;
  uint64_t pending_offset = 0;
  reader_err_t result = READER_OK;
  bool done = false;

  const bool is_utf16 = (encoding_ == codec::Encoding::Utf16Le ||
                         encoding_ == codec::Encoding::Utf16Be);
  const bool is_le = (encoding_ == codec::Encoding::Utf16Le);
  const bool is_gbk = (encoding_ == codec::Encoding::Gbk);
  // 非 UTF-8 都要走"窗口转码"那条路：UTF-16 大小端与 GBK 的区别被
  // build_transcoded_pages() 内部消化掉了。
  const bool needs_transcode = is_utf16 || is_gbk;

  int64_t wait_total_us = 0, scan_total_us = 0, layout_total_us = 0;
  // 一整块（recv 之后到处理完）的墙钟总和，见下面的 block_other_us。
  int64_t block_total_us = 0;
  // Reused across every page of the book: see layout_page_into().
  layout::Page page;
  int64_t last_yield_us = pal_now_us();
  int64_t transcode_total_us = 0;
  t_transcode_calls = 0;
  t_transcode_bytes = 0;
  // UTF-16 only. The window is kept across pages: resetting it to the first
  // window for every page made the build re-transcode the same bytes over and
  // over (see the transcode loop below).
  size_t utf16_window = kUtf16FirstWindow;
  // How far into utf8_buf the current page has been laid out, in UTF-8 bytes.
  size_t utf8_cursor = 0;
  // Raw offset where the buffered UTF-8 stream ends (see build_utf16_pages).
  size_t raw_after_window = 0;
  while (!done) {
    Block block{};
    const int64_t wait_start = pal_now_us();
    if (!reader_queue_recv(ready_blocks, &block, (uint32_t)kQueueWaitMs) ) {
      result = READER_ERR_TIMEOUT;
      break;
    }
    wait_total_us += pal_now_us() - wait_start;
    // 从拿到一块数据到处理完这块，中间除了 scan/transcode/layout 还有
    // 缓冲区搬运、下标 push_back 等开销。分项加起来对不上总数时，差值就
    // 是这些"看不见"的时间，必须单独统计出来才能决定下一步优化哪儿。
    const int64_t block_entry_us = pal_now_us();
    t_oom_stage = "block_received";
    // A short read is fatal only when it happens before the final byte; the
    // tail of the file read short is simply the end of the file.
    if (block.error != READER_OK && block.size != 0 &&
        block.offset + block.size < metadata.file_size) {
      result = block.error;
      done = true;
    }
    oom_progress_pages = index.offsets.size();
    oom_progress_chapters = chapters_.size();
    oom_progress_pending_size = pending.size();
    oom_progress_pending_cap = pending.capacity();
    t_oom_stage = "pending_erase";
    if (pending_cursor != 0) {
      // `raw` is `pending`, and raw_after_window is an offset into it, so it
      // moves down with the erase. It must NOT be reset: the buffered UTF-8
      // still holds everything up to the old offset, and utf8_cursor still
      // points at the pending page inside that buffer. Claiming the buffer was
      // empty would re-transcode the same text and duplicate it.
      raw_after_window -= pending_cursor;
      pending.erase(0, pending_cursor);
      pending_offset += pending_cursor;
      pending_cursor = 0;
    }
    oom_progress_pending_size = pending.size();
    oom_progress_pending_cap = pending.capacity();

    PAL_LOGI(TAG, "index block: offset=%llu size=%u slot=%d eof=%d pending_size=%u cursor=%u",
             static_cast<unsigned long long>(block.offset), static_cast<unsigned>(block.size),
             block.slot, block.eof ? 1 : 0,
             static_cast<unsigned>(pending.size()), static_cast<unsigned>(pending_cursor));

    // Scan raw block for chapter titles before layout. EPUB 章节来自显式标记，
    // 扫描原始块既会误判又可能漏掉跨越块边界的标记行。
    const int64_t scan_start = pal_now_us();
    if (!explicit_markers_ && block.size != 0) {
      if (is_utf16) {
        scan_chapters_utf16(block.data, block.size, block.offset, is_le);
      } else if (is_gbk) {
        scan_chapters_gbk(block.data, block.size, block.offset);
      } else {
        PAL_LOGI(TAG, "index scan: begin %u bytes, chapters=%u",
                 static_cast<unsigned>(block.size), static_cast<unsigned>(chapters_.size()));
        scan_chapters(block.data, block.size, block.offset);
        PAL_LOGI(TAG, "index scan: done, chapters=%u chapters_cap=%u internal_free=%u",
                 static_cast<unsigned>(chapters_.size()),
                 static_cast<unsigned>(chapters_.capacity()),
                 static_cast<unsigned>(pal_internal_free_size()));
      }
    }

    scan_total_us += pal_now_us() - scan_start;
    t_oom_stage = "pending_append";
    if (block.size != 0) pending.append(reinterpret_cast<const char*>(block.data), block.size);
    oom_progress_pending_size = pending.size();
    oom_progress_pending_cap = pending.capacity();
    // If whole blocks accumulate without a single page being produced, the
    // layout is stuck on the same input and will keep growing the buffer until
    // it fails. Bail out with a real error instead of exhausting the heap.
    if (pending_cursor == 0 && pending.size() > 3 * kBlockSize) {
      PAL_LOGE(TAG, "layout is not advancing: %u bytes buffered with no page produced at offset %llu",
               static_cast<unsigned>(pending.size()),
               static_cast<unsigned long long>(pending_offset));
      result = READER_ERR_INVALID_SIZE;
      done = true;
    }
    const bool at_eof = block.eof || pending_offset + pending.size() >= metadata.file_size;

    // 非 UTF-8（UTF-16 / GBK）有自己的循环：一次转码窗口喂多页，所以
    // "输入一段就出一页"不成立。它算出的页偏移与下面 UTF-8 循环完全一致，
    // pending_cursor 的推进方式也相同：(pending_offset + pending_cursor)
    // 永远是下一页的起始偏移。
    if (needs_transcode) {
      const size_t pages_before = index.offsets.size();
      build_transcoded_pages(pending, pending_cursor, pending_offset, at_eof, layout_font,
                             bmp_advances.get(), wide_advances.get(), wide_count, encoding_,
                             utf8_cursor, utf16_window, utf8_buf, raw_after_window, page, index,
                             result, done, transcode_total_us, layout_total_us);
      // The helper walks many pages per call; feed the idle task here the same
      // way the UTF-8 loop does per page, so the task watchdog never fires.
      if (index.offsets.size() != pages_before && pal_now_us() - last_yield_us >= 100000) {
        last_yield_us = pal_now_us();
        pal_delay_ms(1);
      }
    }
    // UTF-8: lay out directly against the pending buffer, one page per pass.
    while (!needs_transcode && pending_cursor < pending.size()) {
      const std::string_view raw_remaining(pending.data() + pending_cursor, pending.size() - pending_cursor);
      const uint64_t page_offset = pending_offset + pending_cursor;

      // Chapters must start on a fresh page. That decision is made while
      // laying out (a title line is never split across pages and never sits
      // below the first line), so a chapter page is a full page and no page
      // ends up with a ragged tail. Doing it afterwards by moving offsets
      // around produces half-empty chapter pages.
      // Field-by-field: a positional initialiser silently reinterprets every
      // value after an inserted field, and getting break_before_chapter or
      // collect_glyphs wrong here changes pagination without any error.
      layout::Config config;
      config.width = LAYOUT_TEXT_WIDTH;
      config.height = display::text_layout_height();
      config.line_height = layout_font.line_height;
      config.tab_columns = 4;
      config.source_offset = page_offset;
      config.beginning_of_file = page_offset == 0;
      config.bmp_advances = bmp_advances.get();
      config.extended_advances = wide_advances.get();
      config.extended_count = wide_count;
      config.position_glyphs = false;
      config.break_before_chapter = true;
      config.collect_glyphs = false;   // only page boundaries are needed
      config.markers = explicit_markers_;
      const int max_lines = config.height / config.line_height;

      const std::string_view layout_input = raw_remaining;
      const int64_t layout_start = pal_now_us();
      t_oom_stage = "layout_page";
      layout::layout_page_into(page, layout_input, layout_font, config);
      layout_total_us += pal_now_us() - layout_start;

      // A page that stopped at a chapter title is short on purpose. Treating it
      // as "not enough input yet" made the loop buffer the whole book while
      // re-laying out the same page: pending grew by one 512 KiB block per
      // iteration and died on a std::string reallocation after ~2 MiB, with
      // pages still at 0.
      // page.line_count, not page.lines.size(): the indexer lays out with
      // collect_glyphs=false, so `lines` is empty even when the page is full.
      const bool complete_page = page.line_count >= max_lines ||
                                 page.ended_at_chapter_break || page.forced_break;
      // A page holding nothing but an invisible chapter marker is either a
      // genuinely empty chapter or a block that ended right after the marker.
      // layout_page_into() cannot tell them apart -- it reports both as
      // forced_break -- so the decision belongs here, where the remaining input
      // is known. Committing the second case produced a blank page at the start
      // of a chapter whenever the marker line happened to end exactly on a
      // 512 KiB read-block boundary (reproduced: a 20-byte page holding only the
      // marker). Before EOF the block simply needs more input.
      const bool marker_only_page = page.line_count == 0 && page.forced_break &&
                                    explicit_markers_ && page.consumed_bytes > 0 &&
                                    epub::scan_marker_line(layout_input, 0).kind ==
                                        epub::MarkerKind::Chapter;
      if (marker_only_page && !at_eof && page.consumed_bytes == layout_input.size()) break;
      if (page.needs_more_input) {
        // 标记行跨在待排版缓冲的末尾。EOF 时说明缓存被截断/损坏；否则
        // 再取一个块，用完整的标记行重排这一页。
        if (!at_eof) break;
        PAL_LOGE(TAG, "truncated EPUB marker at offset %llu",
                 static_cast<unsigned long long>(page_offset));
        result = READER_ERR_INVALID_SIZE;
        done = true;
        break;
      }
      if (!complete_page && !at_eof) {
        // Safety net: a page that neither fills nor advances cannot make
        // progress no matter how much more input arrives.
        if (page.consumed_bytes == 0) {
          PAL_LOGE(TAG, "layout made no progress at offset %llu (lines=%u max=%d)",
                   static_cast<unsigned long long>(page_offset),
                   static_cast<unsigned>(page.line_count), max_lines);
          result = READER_ERR_INVALID_SIZE;
          done = true;
          break;
        }
        break;
      }
      if (page.consumed_bytes == 0 || page.consumed_bytes > layout_input.size()) {
        result = READER_ERR_INVALID_SIZE; done = true; break;
      }

      t_oom_stage = "offsets_push_back";
      index.offsets.push_back(page_offset);
      // EPUB 章节是显式的：页面第一个字节是章节标记，就从这一页开始记录。
      // 用已接受的页面而不是原始块扫描，可以跨过 512 KiB 块边界，并且在
      // 分页之后仍然精确。
      if (explicit_markers_) {
        const epub::Marker marker = epub::scan_marker_line(layout_input, 0);
        if (marker.kind == epub::MarkerKind::Chapter) {
          chapters_.push_back({page_offset, 0, epub::sanitize_title(marker.title, "")});
        }
      }
      if (index.offsets.size() <= 20 || (index.offsets.size() % 200) == 0) {
        PAL_LOGI(TAG, "index progress: pages=%u pending=%u/%u psram_free=%u largest=%u int_free=%u largest=%u",
                 static_cast<unsigned>(index.offsets.size()),
                 static_cast<unsigned>(pending.size()),
                 static_cast<unsigned>(pending.capacity()),
                 static_cast<unsigned>(pal_psram_free_size()),
                 static_cast<unsigned>(pal_psram_largest_free_block()),
                 static_cast<unsigned>(pal_internal_free_size()),
                 static_cast<unsigned>(pal_internal_largest_free_block()));
      }

      pending_cursor += page.consumed_bytes;

      // Feed the idle task so the task watchdog does not fire on large books.
      // A fixed page count is not enough when a single page is cheap; yield
      // whenever we have been running for a while without blocking.
      if (pal_now_us() - last_yield_us >= 100000) {
        last_yield_us = pal_now_us();
        pal_delay_ms(1);
      }
    }
    block_total_us += pal_now_us() - block_entry_us;
    if (block.slot >= 0) reader_queue_send(free_slots, &block.slot, PAL_WAIT_FOREVER);
    if (block.eof) done = true;
  }

  const int64_t block_other_us =
      block_total_us - (scan_total_us + transcode_total_us + layout_total_us);

  PAL_LOGI(TAG, "index build timing: sd_read=%lld ms (%u bytes) scan=%lld ms transcode=%lld ms (%u calls, %u bytes) layout=%lld ms wait=%lld ms block=%lld ms other=%lld ms",
           static_cast<long long>(context.read_us / 1000),
           static_cast<unsigned>(context.read_bytes),
           static_cast<long long>(scan_total_us / 1000),
           static_cast<long long>(transcode_total_us / 1000),
           static_cast<unsigned>(t_transcode_calls),
           static_cast<unsigned>(t_transcode_bytes),
           static_cast<long long>(layout_total_us / 1000),
           static_cast<long long>(wait_total_us / 1000),
           static_cast<long long>(block_total_us / 1000),
           static_cast<long long>(block_other_us / 1000));
  /* 生产者线程以 EOF 或队列消费结束后自行退出；此处无需显式删除。 */
  reader_queue_delete(free_slots);
  reader_queue_delete(ready_blocks);
  if (result != READER_OK) return result;
  if (index.offsets.empty()) index.offsets.push_back(0);

  // Chapter starts are already page starts: layout_page() refused to place a
  // title anywhere but on the first line of a page. Just map the recorded
  // chapter offsets to page numbers for the jump menu.
  map_chapters_to_pages(index.offsets);

  PAL_LOGI(TAG, "index memory after build: psram free=%u largest=%u | internal free=%u largest=%u",
           static_cast<unsigned>(pal_psram_free_size()),
           static_cast<unsigned>(pal_psram_largest_free_block()),
           static_cast<unsigned>(pal_internal_free_size()),
           static_cast<unsigned>(pal_internal_largest_free_block()));
  PAL_LOGI(TAG, "PSRAM index pipeline complete: pages=%u chapters=%u bytes=%llu buffers=%u KiB x2",
           static_cast<unsigned>(index.offsets.size()),
           static_cast<unsigned>(chapters_.size()),
           static_cast<unsigned long long>(index.file_size),
           static_cast<unsigned>(kBlockSize / 1024));
  restore_guard.disarm();
  t_sd_font_was_released = false;
  return READER_OK;
}

reader_err_t Reader::build_index(PageIndex& index) {
  if (file_ == nullptr) return READER_ERR_INVALID_STATE;
  const int64_t probe = pal_file_size(file_);
  if (probe < 0) return READER_FAIL;
  const uint64_t end = static_cast<uint64_t>(probe);
  const auto metadata = metadata_for(path_, end, encoding_, explicit_markers_);
  const bool indexed_with_sd_font = font::sd_font_loaded();

  const int64_t started_us = pal_now_us();
  reader_err_t result = load_index(metadata, index);
  if (result == READER_OK) {
    index_ = std::move(index);
    PAL_LOGI(TAG, "loaded RIDX: pages=%u chapters=%u bytes=%llu in %lld ms",
             static_cast<unsigned>(index_.offsets.size()),
             static_cast<unsigned>(chapters_.size()),
             static_cast<unsigned long long>(index_.file_size),
             static_cast<long long>((pal_now_us() - started_us) / 1000));
    return READER_OK;
  }
  PAL_LOGI(TAG, "RIDX unavailable or stale (%s); rebuilding", reader_err_name(result));
  if (build_index_pipeline(metadata, index) != READER_OK) { PAL_LOGE(TAG, "index pipeline failed"); return READER_FAIL; }
  const int64_t elapsed_us = std::max<int64_t>(pal_now_us() - started_us, 1);
  const uint64_t kib_per_second = metadata.file_size * 1000000ULL / static_cast<uint64_t>(elapsed_us) / 1024ULL;
  PAL_LOGI(TAG, "RIDX rebuild performance: %lld ms, %llu KiB/s",
           static_cast<long long>(elapsed_us / 1000),
           static_cast<unsigned long long>(kib_per_second));
  const reader_err_t save_result = save_index(metadata, index);
  if (save_result != READER_OK) {
    PAL_LOGW(TAG, "cannot save RIDX: %s", reader_err_name(save_result));
    if (!font::sd_font_loaded()) font::discover_sd_fonts();
    return save_result;
  }

  // The index pipeline releases the SD font only when PSRAM is tight. In that
  // case drop all index-owned allocations first, restore the font while the
  // heap is contiguous, then reload the cache that was just written. When the
  // build kept the font loaded the parsed index is still valid, so keep it.
  if (!font::sd_font_loaded()) {
    index_ = {};
    index = {};
    chapters_.clear();
    const reader_err_t restore_result = font::discover_sd_fonts();
    if (restore_result != READER_OK && restore_result != READER_ERR_NOT_FOUND) {
      PAL_LOGW(TAG, "cannot restore SD font after indexing: %s", reader_err_name(restore_result));
    }
    // The card can change or a font reload can fail while indexing. Never
    // display an index built for different native advances.
    if ((indexed_with_sd_font || font::sd_font_loaded()) &&
        metadata_for(path_, end, encoding_, explicit_markers_).layout_signature != metadata.layout_signature)
      return READER_ERR_INVALID_STATE;
    const reader_err_t reload_result = load_index(metadata, index);
    if (reload_result != READER_OK) {
      PAL_LOGW(TAG, "cannot reload saved RIDX: %s", reader_err_name(reload_result));
      return reload_result;
    }
  }
  index_ = std::move(index);
  return READER_OK;
}

reader_err_t Reader::read_page(uint32_t page, std::string& utf8) {
  if (file_ == nullptr || page >= index_.offsets.size()) return READER_ERR_INVALID_ARG;
  const uint64_t start = index_.offsets[page];
  const uint64_t end = page + 1 < index_.offsets.size() ? index_.offsets[page + 1] : index_.file_size;
  if (end < start || end - start > kPageReadLimit) return READER_ERR_INVALID_SIZE;
  if (seek(start) != READER_OK) { PAL_LOGE(TAG, "cannot seek to page"); return READER_FAIL; }

  const bool is_utf16 = (encoding_ == codec::Encoding::Utf16Le ||
                         encoding_ == codec::Encoding::Utf16Be);
  const bool is_le = (encoding_ == codec::Encoding::Utf16Le);

  if (is_utf16) {
    // Read raw UTF-16 bytes and transcode to UTF-8
    std::string raw;
    raw.resize(static_cast<size_t>(end - start));
    if (!raw.empty() && !read_block_fully(file_, reinterpret_cast<uint8_t*>(raw.data()), raw.size(), nullptr)) {
      utf8.clear();
      return READER_FAIL;
    }
    utf8.clear();
    codec::transcode_utf16_to_utf8(
        reinterpret_cast<const uint8_t*>(raw.data()), raw.size(),
        is_le, start == 0, utf8);
    return READER_OK;
  }

  if (encoding_ == codec::Encoding::Gbk) {
    // 页边界就是字符边界（偏移来自索引，索引是按字符推进的），所以整段
    // 直接转码即可，不需要跨页拼接。
    std::string raw;
    raw.resize(static_cast<size_t>(end - start));
    if (!raw.empty() && !read_block_fully(file_, reinterpret_cast<uint8_t*>(raw.data()), raw.size(), nullptr)) {
      utf8.clear();
      return READER_FAIL;
    }
    utf8.clear();
    codec::transcode_gbk_to_utf8(
        reinterpret_cast<const uint8_t*>(raw.data()), raw.size(), utf8);
    return READER_OK;
  }

  // UTF-8: read directly
  utf8.resize(static_cast<size_t>(end - start));
  if (!utf8.empty() && !read_block_fully(file_, reinterpret_cast<uint8_t*>(utf8.data()), utf8.size(), nullptr)) {
    utf8.clear();
    return READER_FAIL;
  }
  return READER_OK;
}

}  // namespace reader::text