#include "epub_cache.h"

#include <algorithm>
#include <csetjmp>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

#include "epub_html.h"
#include "epub_marker.h"
#include "epub_meta.h"
#include "epub_xml.h"
#include "epub_zip.h"
#include "pal/pal_dir.h"
#include "pal/pal_file.h"
#include "pal/pal_log.h"
#include "pal/pal_mem.h"
#include "pal/pal_time.h"

namespace reader::epub {
namespace {

// Overridable so host tests can extract into a temporary directory.
#ifndef EPUB_CACHE_ROOT
#define EPUB_CACHE_ROOT "/sdcard/.reader_cache"
#endif
constexpr char kCacheRoot[] = EPUB_CACHE_ROOT;
constexpr char TAG[] = "epub";
constexpr size_t kPrefixBytes = 4096;
constexpr size_t kMaxManifestItems = 4096;
constexpr size_t kMaxSpineItems = 4096;
constexpr size_t kMaxTocEntries = 4096;
constexpr int kMaxNcxDepth = 64;
// SD 卡的 f_write 在 512 B 粒度下会掉到 ~1 MB/s；正文和插图都以 64 KiB
// 合并后再落盘。
constexpr size_t kWriteBufferBytes = 64 * 1024;

// ── Out-of-memory guard ──────────────────────────────────────
// Extraction builds many String/vector objects. libstdc++ is compiled
// without exceptions here, so a failed allocation would abort the firmware.
// A longjmp lets build_cache() report NoMemory instead. Files open at the time
// are tracked so they can be closed after the jump (destructors do not run).
//
// 缓冲区放在 build_cache() 的栈帧里（setjmp 所在帧），longjmp 之后仍然有效，
// 因此不会泄漏 64 KiB 的合并缓冲。
jmp_buf g_oom_jump;
thread_local bool t_in_build = false;

struct BuildIo {
  pal_file_t* source = nullptr;
  pal_file_t* text = nullptr;
  pal_file_t* image = nullptr;
  uint8_t* text_buf = nullptr;
  uint8_t* image_buf = nullptr;
  size_t text_fill = 0;
  size_t image_fill = 0;
};
thread_local BuildIo* t_build_io = nullptr;

void close_known_files() {
  BuildIo* io = t_build_io;
  if (io == nullptr) return;
  if (io->text != nullptr) {
    pal_file_close(io->text);
    io->text = nullptr;
  }
  if (io->image != nullptr) {
    pal_file_close(io->image);
    io->image = nullptr;
  }
  if (io->source != nullptr) {
    pal_file_close(io->source);
    io->source = nullptr;
  }
}

// ── Buffered file writes ─────────────────────────────────────

bool io_write(pal_file_t*& file, uint8_t* buffer, size_t& fill, const void* data,
              size_t size) {
  const auto* bytes = static_cast<const uint8_t*>(data);
  while (size != 0) {
    const size_t room = kWriteBufferBytes - fill;
    const size_t take = std::min(room, size);
    std::memcpy(buffer + fill, bytes, take);
    fill += take;
    bytes += take;
    size -= take;
    if (fill == kWriteBufferBytes) {
      if (file == nullptr || pal_file_write(file, buffer, fill) != fill) return false;
      fill = 0;
    }
  }
  return true;
}

bool io_flush(pal_file_t*& file, const uint8_t* buffer, size_t& fill) {
  if (fill == 0) return true;
  const bool ok = file != nullptr && pal_file_write(file, buffer, fill) == fill;
  fill = 0;
  return ok;
}

// Flush, close (pal_file_close 内部 fsync) 并清空。
bool io_close(pal_file_t*& file, const uint8_t* buffer, size_t& fill) {
  bool ok = io_flush(file, buffer, fill);
  if (file != nullptr) {
    if (pal_file_close(file) != READER_OK) ok = false;
    file = nullptr;
  }
  return ok;
}

// ── Path helpers ─────────────────────────────────────────────

bool make_dir(const std::string& path) {
  pal_stat_t info{};
  if (pal_file_stat(path.c_str(), &info) == READER_OK) return info.is_dir;
  return pal_dir_mkdir(path.c_str()) == READER_OK;
}

bool remove_tree(const std::string& path) {
  pal_stat_t info{};
  if (pal_file_stat(path.c_str(), &info) != READER_OK) return true;
  if (!info.is_dir) return pal_file_remove(path.c_str()) == READER_OK;
  pal_dir_t* dir = pal_dir_open(path.c_str());
  if (dir == nullptr) return false;
  bool ok = true;
  pal_dir_entry_t entry{};
  while (pal_dir_read(dir, &entry)) {
    if (std::strcmp(entry.name, ".") == 0 || std::strcmp(entry.name, "..") == 0) {
      continue;
    }
    const std::string child = path + "/" + entry.name;
    if (!remove_tree(child)) ok = false;
  }
  pal_dir_close(dir);
  if (pal_dir_remove(path.c_str()) != READER_OK) ok = false;
  return ok;
}

size_t file_read_at(void* ctx, uint64_t offset, void* dst, size_t size) {
  auto* file = static_cast<pal_file_t*>(ctx);
  if (file == nullptr) return 0;
  if (pal_file_seek(file, offset) != READER_OK) return 0;
  return pal_file_read(file, dst, size);
}

char lower_char(char ch) {
  return (ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch - 'A' + 'a') : ch;
}

bool equals_ignore_case(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    if (lower_char(a[i]) != lower_char(b[i])) return false;
  }
  return true;
}

std::string lower_ascii(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (char ch : text) out.push_back(lower_char(ch));
  return out;
}

bool ends_with_ignore_case(std::string_view text, std::string_view suffix) {
  if (text.size() < suffix.size()) return false;
  return equals_ignore_case(text.substr(text.size() - suffix.size()), suffix);
}

bool contains_ignore_case(std::string_view text, std::string_view needle) {
  if (needle.empty()) return true;
  const std::string haystack = lower_ascii(text);
  const std::string lower_needle = lower_ascii(needle);
  return haystack.find(lower_needle) != std::string::npos;
}

bool contains_word_ignore_case(std::string_view text, std::string_view word) {
  size_t i = 0;
  while (i < text.size()) {
    while (i < text.size() && (text[i] == ' ' || text[i] == '\t' || text[i] == '\r' ||
                               text[i] == '\n')) {
      ++i;
    }
    const size_t start = i;
    while (i < text.size() && text[i] != ' ' && text[i] != '\t' && text[i] != '\r' &&
           text[i] != '\n') {
      ++i;
    }
    if (equals_ignore_case(text.substr(start, i - start), word)) return true;
  }
  return false;
}

std::string trim_ascii(std::string_view text) {
  size_t begin = 0;
  size_t end = text.size();
  while (begin < end && (text[begin] == ' ' || text[begin] == '\t' || text[begin] == '\r' ||
                         text[begin] == '\n')) {
    ++begin;
  }
  while (end > begin && (text[end - 1] == ' ' || text[end - 1] == '\t' ||
                         text[end - 1] == '\r' || text[end - 1] == '\n')) {
    --end;
  }
  return std::string(text.substr(begin, end - begin));
}

const ZipEntry* find_entry_ignore_case(const ZipArchive& archive, std::string_view name) {
  if (const ZipEntry* exact = archive.find(name)) return exact;
  for (const auto& entry : archive.entries()) {
    if (equals_ignore_case(archive.entry_name(entry), name)) return &entry;
  }
  return nullptr;
}

bool write_all(pal_file_t* file, std::string_view data) {
  return data.empty() || pal_file_write(file, data.data(), data.size()) == data.size();
}

// ── Package model ────────────────────────────────────────────

struct ManifestItem {
  String id;
  String path;      // resolved archive path
  String href;      // raw href
  String media_type;
  String properties;
};

struct SpineRef {
  String idref;
  bool linear = true;
};

struct Package {
  String title;
  String author;
  String cover_id;
  String toc_id;
  std::vector<ManifestItem, PsramAllocator<ManifestItem>> items;
  std::vector<SpineRef, PsramAllocator<SpineRef>> spine;
};

const ManifestItem* find_item(const Package& package, std::string_view id) {
  for (const auto& item : package.items) {
    if (item.id == id) return &item;
  }
  return nullptr;
}

bool is_xhtml_item(const ManifestItem& item) {
  if (item.media_type == "application/xhtml+xml" || item.media_type == "text/html") return true;
  return ends_with_ignore_case(item.path, ".xhtml") || ends_with_ignore_case(item.path, ".html") ||
         ends_with_ignore_case(item.path, ".htm");
}

bool is_ncx_item(const ManifestItem& item) {
  return item.media_type == "application/x-dtbncx+xml" ||
         ends_with_ignore_case(item.path, ".ncx");
}

bool is_cover_image_item(const ManifestItem& item) {
  if (item.media_type.rfind("image/", 0) == 0) return true;
  return ends_with_ignore_case(item.path, ".jpg") || ends_with_ignore_case(item.path, ".jpeg") ||
         ends_with_ignore_case(item.path, ".bmp");
}

std::string document_basename(std::string_view path) {
  const size_t slash = path.rfind('/');
  std::string name(slash == std::string_view::npos ? path : path.substr(slash + 1));
  const size_t dot = name.rfind('.');
  if (dot != std::string::npos) name.resize(dot);
  return name;
}

// ── Image sniffing ───────────────────────────────────────────

enum class ImageKind { None, Jpeg, Bmp };

struct ImageInfo {
  ImageKind kind = ImageKind::None;
  uint32_t width = 0;
  uint32_t height = 0;
};

uint16_t read_le16(const uint8_t* p) {
  return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

uint32_t read_le32(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

uint32_t read_be16(const uint8_t* p) {
  return (static_cast<uint32_t>(p[0]) << 8) | p[1];
}

ImageKind sniff_image(const uint8_t* data, size_t size, ImageInfo& info) {
  info = {};
  if (size >= 4 && data[0] == 0xff && data[1] == 0xd8) {
    size_t position = 2;
    while (position + 4 <= size) {
      if (data[position] != 0xff) {
        ++position;
        continue;
      }
      const uint8_t marker = data[position + 1];
      if (marker == 0xff) {
        ++position;
        continue;
      }
      if (marker == 0xd8 || marker == 0x01 || (marker >= 0xd0 && marker <= 0xd7)) {
        position += 2;
        continue;
      }
      if (marker == 0xd9 || marker == 0xda) return ImageKind::None;  // no SOF before scan
      const uint16_t length = static_cast<uint16_t>(
          (static_cast<uint16_t>(data[position + 2]) << 8) | data[position + 3]);
      if (length < 2 || position + 2 + length > size) return ImageKind::None;
      const bool sof = (marker >= 0xc0 && marker <= 0xc3) ||
                       (marker >= 0xc5 && marker <= 0xc7) ||
                       (marker >= 0xc9 && marker <= 0xcb) ||
                       (marker >= 0xcd && marker <= 0xcf);
      if (sof) {
        if (position + 9 > size) return ImageKind::None;
        info.height = read_be16(data + position + 5);
        info.width = read_be16(data + position + 7);
        if (marker == 0xc0 || marker == 0xc1 || marker == 0xc2) {
          // baseline / extended sequential / progressive。
          // progressive 由 epub_jpeg_progressive.cpp 的 stb 兜底解码。
          info.kind = ImageKind::Jpeg;
          return ImageKind::Jpeg;
        }
        return ImageKind::None;  // arithmetic/hierarchical 等暂不支持
      }
      position += 2 + length;
    }
    return ImageKind::None;
  }

  if (size >= 54 && data[0] == 'B' && data[1] == 'M') {
    const uint32_t dib_size = read_le32(data + 14);
    if (dib_size < 40) return ImageKind::None;
    const int32_t width = static_cast<int32_t>(read_le32(data + 18));
    int32_t height = static_cast<int32_t>(read_le32(data + 22));
    const uint16_t bits = read_le16(data + 28);
    const uint32_t compression = read_le32(data + 30);
    if (width <= 0 || height == 0) return ImageKind::None;
    if (height < 0) height = -height;
    if (compression != 0) return ImageKind::None;
    if (bits != 1 && bits != 2 && bits != 24) return ImageKind::None;
    if (read_le32(data + 10) < 54) return ImageKind::None;
    info.kind = ImageKind::Bmp;
    info.width = static_cast<uint32_t>(width);
    info.height = static_cast<uint32_t>(height);
    return ImageKind::Bmp;
  }
  return ImageKind::None;
}

// ── Image extraction state ───────────────────────────────────

struct StoredImage {
  std::string zip_path;
  uint32_t index = 0;
};

struct BuildState {
  const ZipArchive* archive = nullptr;
  std::string temp_dir;
  std::vector<StoredImage> images;
  CacheMeta meta;
  uint64_t total_image_bytes = 0;
  std::vector<uint8_t> prefix;
  Status error = Status::Ok;
  std::string detail;
};

enum class ImageResult { Added, Reused, Unsupported, Small, Error };

struct ImageSink {
  BuildIo* io = nullptr;
  uint64_t written = 0;
};

bool image_sink(void* raw, const uint8_t* data, size_t size) {
  auto* sink = static_cast<ImageSink*>(raw);
  if (!io_write(sink->io->image, sink->io->image_buf, sink->io->image_fill, data, size)) {
    return false;
  }
  sink->written += size;
  return true;
}

ImageResult extract_image(BuildState& state, const ZipEntry& entry,
                          std::string_view zip_path, bool allow_small,
                          uint32_t& index) {
  for (const auto& stored : state.images) {
    if (stored.zip_path == zip_path) {
      index = stored.index;
      return ImageResult::Reused;
    }
  }
  if (state.images.size() >= kMaxImages || entry.uncompressed_size > kMaxImageBytes) {
    return ImageResult::Unsupported;
  }

  const size_t prefix_size =
      static_cast<size_t>(std::min<uint64_t>(entry.uncompressed_size, state.prefix.size()));
  if (prefix_size < 4) return ImageResult::Unsupported;
  size_t got = 0;
  const Status prefix_status =
      state.archive->read_prefix(entry, state.prefix.data(), prefix_size, got);
  if (prefix_status != Status::Ok || got < 4) return ImageResult::Unsupported;

  ImageInfo info;
  const ImageKind kind = sniff_image(state.prefix.data(), got, info);
  if (kind == ImageKind::None || info.width == 0 || info.height == 0) {
    return ImageResult::Unsupported;
  }
  if (kind == ImageKind::Jpeg && entry.uncompressed_size > kMaxJpegImageBytes) {
    return ImageResult::Unsupported;
  }
  if (!allow_small) {
    const uint32_t min_edge = std::min(info.width, info.height);
    const uint64_t area = static_cast<uint64_t>(info.width) * info.height;
    if (min_edge < static_cast<uint32_t>(kMinInlineImageEdge) ||
        area < static_cast<uint64_t>(kMinInlineImageArea)) {
      return ImageResult::Small;
    }
  }
  if (state.total_image_bytes + entry.uncompressed_size > kMaxImageTotalBytes) {
    return ImageResult::Unsupported;
  }

  BuildIo* io = t_build_io;
  if (io == nullptr) return ImageResult::Error;
  index = static_cast<uint32_t>(state.meta.images.size());
  const std::string name =
      "img_" + std::to_string(index) + (kind == ImageKind::Jpeg ? ".jpg" : ".bmp");
  const std::string target = state.temp_dir + "/" + name;
  io->image = pal_file_open_write(target.c_str());
  if (io->image == nullptr) {
    state.error = Status::CacheIo;
    state.detail = "无法写入插图缓存";
    return ImageResult::Error;
  }
  io->image_fill = 0;
  ImageSink sink{io, 0};
  const Status stream_status = state.archive->stream(entry, image_sink, &sink, true);
  const bool close_ok = io_close(io->image, io->image_buf, io->image_fill);

  if (stream_status == Status::Aborted || !close_ok) {
    pal_file_remove(target.c_str());
    state.error = Status::CacheIo;
    state.detail = "插图写入失败";
    return ImageResult::Error;
  }
  if (stream_status != Status::Ok || sink.written != entry.uncompressed_size) {
    pal_file_remove(target.c_str());
    return ImageResult::Unsupported;  // corrupt image: a placeholder is enough
  }

  ImageMeta meta;
  meta.kind = kind == ImageKind::Jpeg ? kImageJpeg : kImageBmp;
  meta.width = info.width;
  meta.height = info.height;
  meta.file_size = entry.uncompressed_size;
  meta.name.assign(name.data(), name.size());
  state.meta.images.push_back(std::move(meta));
  state.images.push_back({std::string(zip_path), index});
  state.total_image_bytes += entry.uncompressed_size;
  return ImageResult::Added;
}

// ── Text sink and chapter delegate ───────────────────────────

// Collapses runs of blank lines to at most one and drops leading newlines.
// Consecutive structural callbacks (paragraph break over a decorative image,
// then another paragraph break before the next image) would otherwise leave
// four newlines, which the paginator renders as wasted blank lines.
struct TextSink {
  BuildIo* io = nullptr;
  uint64_t size = 0;
  bool last_newline = true;

  bool write(std::string_view data) {
    if (data.empty()) return true;
    std::string out;
    out.reserve(data.size() + 2);
    for (char ch : data) {
      if (ch == '\n') {
        if (wrote_ && pending_ < 2) ++pending_;
      } else {
        if (pending_ > 0) {
          out.append(static_cast<size_t>(pending_), '\n');
          pending_ = 0;
        }
        out.push_back(ch);
        wrote_ = true;
      }
    }
    last_newline = pending_ > 0 || !wrote_;
    if (out.empty()) return true;
    if (!io_write(io->text, io->text_buf, io->text_fill, out.data(), out.size())) {
      return false;
    }
    size += out.size();
    return true;
  }

  bool flush() {
    last_newline = true;
    if (pending_ == 0) return true;
    std::string newlines(static_cast<size_t>(pending_), '\n');
    pending_ = 0;
    if (!io_write(io->text, io->text_buf, io->text_fill, newlines.data(), newlines.size())) {
      return false;
    }
    size += newlines.size();
    return true;
  }

 private:
  int pending_ = 0;
  bool wrote_ = false;
};

class ChapterWriter : public HtmlDelegate {
 public:
  ChapterWriter(TextSink& sink, BuildState& state, std::string chapter_title,
                std::string fallback_title)
      : sink_(sink),
        state_(state),
        chapter_title_(std::move(chapter_title)),
        fallback_title_(std::move(fallback_title)) {}

  bool on_text(const char* data, size_t size) override {
    if (!marker_written_) return true;
    if (!flush_pending()) return false;
    if (sink_.size + size > kMaxTextBytes) {
      state_.error = Status::TooLarge;
      state_.detail = "正文超过上限";
      return false;
    }
    // The cache uses control bytes as markers; never let extracted text carry
    // them into the reader.
    clean_.clear();
    clean_.reserve(size);
    for (size_t i = 0; i < size; ++i) {
      const char ch = data[i];
      if (ch == kChapterMarker || ch == kImageMarker) {
        clean_.push_back(' ');
      } else if (static_cast<unsigned char>(ch) >= 0x20 || ch == '\n' || ch == '\t') {
        clean_.push_back(ch);
      }
    }
    if (!sink_.write(clean_)) {
      state_.error = Status::CacheIo;
      state_.detail = "正文写入失败";
      return false;
    }
    wrote_any_ = true;
    return true;
  }

  bool on_newline() override {
    if (wrote_any_ && pending_ < 1) pending_ = 1;
    return true;
  }

  bool on_paragraph_break() override {
    if (wrote_any_) pending_ = 2;
    return true;
  }

  bool on_image(const HtmlImageRef& image) override {
    if (!flush_pending()) return false;
    if (image.zip_path.empty()) return true;
    const ZipEntry* entry = find_entry_ignore_case(*state_.archive, image.zip_path);
    if (entry == nullptr) return true;

    uint32_t index = 0;
    const ImageResult result = extract_image(state_, *entry, image.zip_path, false, index);
    if (result == ImageResult::Error) return false;
    if (result == ImageResult::Added || result == ImageResult::Reused) {
      if (!sink_.last_newline && !sink_.write("\n")) return fail_io();
      std::string marker;
      marker.push_back(kImageMarker);
      marker += std::to_string(index);
      marker.push_back('\n');
      if (!sink_.write(marker)) return fail_io();
      wrote_any_ = true;
      pending_ = 0;
      return true;
    }
    if (result == ImageResult::Unsupported) {
      std::string placeholder = "[图片]";
      if (!image.alt.empty()) {
        placeholder += " (";
        placeholder += image.alt;
        placeholder += ")";
      }
      return on_text(placeholder.data(), placeholder.size());
    }
    return true;  // Small decorative image: drop it.
  }

  bool on_body_start(std::string_view html_title) override {
    if (marker_written_) return true;
    std::string chosen = chapter_title_;
    if (chosen.empty()) chosen.assign(html_title);
    const std::string title = sanitize_title(chosen, fallback_title_);
    if (!sink_.last_newline && !sink_.write("\n")) return fail_io();
    std::string marker;
    marker.push_back(kChapterMarker);
    marker += title;
    marker.push_back('\n');
    if (!sink_.write(marker)) return fail_io();
    marker_written_ = true;
    wrote_any_ = false;
    pending_ = 0;
    return true;
  }

  void tick() override {
    const int64_t now = pal_now_us();
    if (now - last_tick_ >= 100000) {
      last_tick_ = now;
      pal_delay_ms(1);
    }
  }

  // Closes the last line so the cached text ends on a line boundary. Trailing
  // paragraph breaks are dropped; the next chapter marker starts a new page
  // anyway, and two blank lines at a chapter end would waste page space.
  bool finish_document() {
    pending_ = 0;
    if (sink_.last_newline) return true;
    return sink_.write("\n") || fail_io();
  }

 private:
  bool fail_io() {
    state_.error = Status::CacheIo;
    state_.detail = "正文写入失败";
    return false;
  }

  bool flush_pending() {
    if (pending_ == 0) return true;
    if (!wrote_any_) {
      pending_ = 0;
      return true;
    }
    std::string newlines(static_cast<size_t>(pending_), '\n');
    pending_ = 0;
    return sink_.write(newlines) || fail_io();
  }

  TextSink& sink_;
  BuildState& state_;
  std::string chapter_title_;
  std::string fallback_title_;
  std::string clean_;
  int pending_ = 0;
  bool wrote_any_ = false;
  bool marker_written_ = false;
  int64_t last_tick_ = 0;
};

// ── XML package parsing ──────────────────────────────────────

Status parse_container(const ZipArchive& archive, std::string& opf_path,
                       std::string& detail) {
  const ZipEntry* entry = find_entry_ignore_case(archive, "META-INF/container.xml");
  if (entry == nullptr) {
    detail = "缺少 META-INF/container.xml";
    return Status::NotEpub;
  }
  String xml;
  const Status status = archive.read_all(*entry, xml, kMaxXmlBytes);
  if (status != Status::Ok) {
    detail = "container.xml 读取失败";
    return status;
  }

  XmlReader reader(xml);
  std::string first;
  for (;;) {
    const XmlToken token = reader.next();
    if (token == XmlToken::Eof) break;
    if (token != XmlToken::StartTag || reader.name() != "rootfile") continue;
    const XmlAttribute* full_path = reader.attribute("full-path");
    if (full_path == nullptr) continue;
    std::string resolved;
    if (!resolve_url("", full_path->value, resolved)) continue;
    const XmlAttribute* media = reader.attribute("media-type");
    if (media != nullptr && media->value == "application/oebps-package+xml") {
      opf_path = std::move(resolved);
      return Status::Ok;
    }
    if (first.empty()) first = std::move(resolved);
  }
  if (first.empty()) {
    detail = "container.xml 没有 rootfile";
    return Status::NotEpub;
  }
  opf_path = std::move(first);
  return Status::Ok;
}

Status parse_opf(std::string_view xml, std::string_view opf_path, Package& package) {
  XmlReader reader(xml);
  bool in_metadata = false;
  bool in_manifest = false;
  bool in_spine = false;
  bool in_title = false;
  bool in_author = false;
  for (;;) {
    const XmlToken token = reader.next();
    if (token == XmlToken::Eof) break;
    if (token == XmlToken::StartTag) {
      const std::string_view name = reader.name();
      if (name == "metadata") {
        in_metadata = true;
      } else if (name == "manifest") {
        in_manifest = true;
      } else if (name == "spine") {
        in_spine = true;
        if (const XmlAttribute* toc = reader.attribute("toc")) package.toc_id = toc->value.c_str();
      } else if (in_metadata && name == "title") {
        in_title = package.title.empty() && !reader.self_closing();
      } else if (in_metadata && name == "creator") {
        in_author = package.author.empty() && !reader.self_closing();
      } else if (in_metadata && name == "meta") {
        const XmlAttribute* meta_name = reader.attribute("name");
        const XmlAttribute* content = reader.attribute("content");
        if (meta_name != nullptr && meta_name->value == "cover" && content != nullptr) {
          package.cover_id = content->value.c_str();
        }
      } else if (in_manifest && name == "item") {
        if (package.items.size() >= kMaxManifestItems) return Status::TooLarge;
        ManifestItem item;
        const XmlAttribute* id = reader.attribute("id");
        const XmlAttribute* href = reader.attribute("href");
        const XmlAttribute* media = reader.attribute("media-type");
        const XmlAttribute* properties = reader.attribute("properties");
        if (id) item.id = id->value.c_str();
        if (href) {
          item.href = href->value.c_str();
          std::string resolved;
          resolve_url(opf_path, href->value, resolved);
          item.path = resolved.c_str();
        }
        if (media) item.media_type = media->value.c_str();
        if (properties) item.properties = properties->value.c_str();
        if (!item.path.empty()) package.items.push_back(std::move(item));
      } else if (in_spine && name == "itemref") {
        if (package.spine.size() >= kMaxSpineItems) return Status::TooLarge;
        SpineRef ref;
        if (const XmlAttribute* idref = reader.attribute("idref")) ref.idref = idref->value.c_str();
        if (const XmlAttribute* linear = reader.attribute("linear")) {
          ref.linear = !equals_ignore_case(linear->value, "no");
        }
        package.spine.push_back(std::move(ref));
      }
    } else if (token == XmlToken::EndTag) {
      const std::string_view name = reader.name();
      if (name == "title") {
        in_title = false;
      } else if (name == "creator") {
        in_author = false;
      } else if (name == "metadata") {
        in_metadata = false;
      } else if (name == "manifest") {
        in_manifest = false;
      } else if (name == "spine") {
        in_spine = false;
      }
    } else if (token == XmlToken::Text && in_title) {
      package.title.append(reader.text().data(), reader.text().size());
    } else if (token == XmlToken::Text && in_author) {
      package.author.append(reader.text().data(), reader.text().size());
    }
  }
  return Status::Ok;
}

void write_listing(const std::string& dir, const Package& package, bool cover) {
  std::string data = cover ? "1\n" : "0\n";
  for (const auto* field : {&package.title, &package.author}) {
    size_t n = std::min<size_t>(180, field->size());
    while (n && n < field->size() && ((*field)[n] & 0xc0) == 0x80) --n;
    for (size_t i = 0; i < n; ++i) {
      const auto c = static_cast<unsigned char>((*field)[i]);
      if (c >= 32) data.push_back(c);
    }
    data += '\n';
  }
  const auto path = dir + "/listing";
  if (auto* file = pal_file_open_write(path.c_str())) {
    const bool ok = write_all(file, data);
    if (pal_file_close(file) != READER_OK || !ok) pal_file_remove(path.c_str());
  }
}

std::vector<std::string> spine_documents(const Package& package) {
  bool any_linear = false;
  for (const auto& ref : package.spine) {
    if (ref.linear) any_linear = true;
  }
  std::vector<std::string> documents;
  for (const auto& ref : package.spine) {
    if (any_linear && !ref.linear) continue;
    const ManifestItem* item = find_item(package, ref.idref);
    if (item == nullptr || item->path.empty() || !is_xhtml_item(*item)) continue;
    const std::string path(item->path.data(), item->path.size());
    if (std::find(documents.begin(), documents.end(), path) != documents.end()) continue;
    documents.push_back(path);
  }
  return documents;
}

// ── Table of contents ────────────────────────────────────────

struct TocEntry {
  std::string path;
  std::string title;
};

bool toc_has_path(const std::vector<TocEntry>& entries, std::string_view path) {
  for (const auto& entry : entries) {
    if (entry.path == path) return true;
  }
  return false;
}

void add_toc_entry(std::vector<TocEntry>& entries, std::string path, std::string title) {
  if (path.empty() || entries.size() >= kMaxTocEntries) return;
  const std::string trimmed = trim_ascii(title);
  if (trimmed.empty() || toc_has_path(entries, path)) return;
  entries.push_back({std::move(path), sanitize_title(trimmed, "")});
}

// NCX navPoints are emitted child-first (a parent closes after its children).
// If both point at the same document, the outer entry is the real chapter title
// and must replace the nested one.
void set_toc_entry(std::vector<TocEntry>& entries, const std::string& path,
                   std::string title) {
  if (path.empty()) return;
  const std::string trimmed = trim_ascii(title);
  if (trimmed.empty()) return;
  for (auto& entry : entries) {
    if (entry.path == path) {
      entry.title = sanitize_title(trimmed, "");
      return;
    }
  }
  add_toc_entry(entries, path, std::move(title));
}

bool nav_is_toc(const XmlReader& reader) {
  const XmlAttribute* type = reader.attribute("type");
  if (type != nullptr && contains_word_ignore_case(type->value, "toc")) return true;
  const XmlAttribute* role = reader.attribute("role");
  if (role != nullptr &&
      (contains_word_ignore_case(role->value, "doc-toc") ||
       contains_word_ignore_case(role->value, "toc"))) {
    return true;
  }
  return false;
}

bool parse_nav_toc(std::string_view xml, std::string_view nav_path,
                   std::vector<TocEntry>& entries) {
  bool has_toc_nav = false;
  {
    XmlReader reader(xml);
    for (;;) {
      const XmlToken token = reader.next();
      if (token == XmlToken::Eof) break;
      if (token == XmlToken::StartTag && reader.name() == "nav" && nav_is_toc(reader)) {
        has_toc_nav = true;
        break;
      }
    }
  }

  XmlReader reader(xml);
  int nav_depth = 0;
  int selected_depth = 0;
  bool selected = false;
  bool first_nav_used = false;
  bool in_link = false;
  std::string href;
  std::string link_text;

  for (;;) {
    const XmlToken token = reader.next();
    if (token == XmlToken::Eof) break;
    if (token == XmlToken::StartTag) {
      const std::string_view name = reader.name();
      if (name == "nav") {
        ++nav_depth;
        if (nav_depth == 1) {
          if (has_toc_nav) {
            selected = nav_is_toc(reader);
          } else if (!first_nav_used) {
            selected = true;
            first_nav_used = true;
          } else {
            selected = false;
          }
          if (selected) selected_depth = nav_depth;
        }
      } else if (selected && name == "a") {
        in_link = true;
        link_text.clear();
        href.clear();
        if (const XmlAttribute* attribute = reader.attribute("href")) href = attribute->value;
      }
    } else if (token == XmlToken::EndTag) {
      const std::string_view name = reader.name();
      if (name == "a" && in_link) {
        std::string path;
        if (resolve_url(nav_path, href, path)) add_toc_entry(entries, std::move(path), link_text);
        in_link = false;
      } else if (name == "nav") {
        if (nav_depth > 0) --nav_depth;
        if (selected && nav_depth < selected_depth) selected = false;
      }
    } else if (token == XmlToken::Text && in_link) {
      link_text.append(reader.text());
    }
  }
  return true;
}

struct NcxFrame {
  std::string title;
  std::string source;
  bool in_label = false;
  bool in_text = false;
};

bool parse_ncx_toc(std::string_view xml, std::string_view ncx_path,
                   std::vector<TocEntry>& entries) {
  XmlReader reader(xml);
  std::vector<NcxFrame> stack;
  for (;;) {
    const XmlToken token = reader.next();
    if (token == XmlToken::Eof) break;
    if (token == XmlToken::StartTag) {
      const std::string_view name = reader.name();
      if (name == "navPoint") {
        if (static_cast<int>(stack.size()) >= kMaxNcxDepth) return false;
        stack.emplace_back();
      } else if (!stack.empty() && name == "navLabel") {
        stack.back().in_label = true;
      } else if (!stack.empty() && stack.back().in_label && name == "text") {
        stack.back().in_text = true;
      } else if (!stack.empty() && name == "content") {
        if (const XmlAttribute* source = reader.attribute("src")) {
          stack.back().source = source->value;
        }
      }
    } else if (token == XmlToken::EndTag) {
      const std::string_view name = reader.name();
      if (name == "text" && !stack.empty()) {
        stack.back().in_text = false;
      } else if (name == "navLabel" && !stack.empty()) {
        stack.back().in_label = false;
      } else if (name == "navPoint" && !stack.empty()) {
        NcxFrame frame = std::move(stack.back());
        stack.pop_back();
        std::string path;
        if (resolve_url(ncx_path, frame.source, path)) {
          set_toc_entry(entries, path, std::move(frame.title));
        }
      }
    } else if (token == XmlToken::Text && !stack.empty() && stack.back().in_text) {
      stack.back().title.append(reader.text());
    }
  }
  return true;
}

void build_toc(const ZipArchive& archive, const Package& package,
               std::vector<TocEntry>& entries) {
  const ManifestItem* nav = nullptr;
  const ManifestItem* ncx = nullptr;
  for (const auto& item : package.items) {
    if (nav == nullptr && contains_word_ignore_case(item.properties, "nav") &&
        is_xhtml_item(item)) {
      nav = &item;
    }
    if (is_ncx_item(item) && (ncx == nullptr || item.id == package.toc_id)) ncx = &item;
  }

  if (nav != nullptr) {
    const ZipEntry* entry = find_entry_ignore_case(archive, nav->path);
    if (entry != nullptr) {
      String xml;
      if (archive.read_all(*entry, xml, kMaxTocXmlBytes) == Status::Ok) {
        parse_nav_toc(xml, nav->path, entries);
      }
    }
  }
  if (!entries.empty()) return;
  if (ncx != nullptr) {
    const ZipEntry* entry = find_entry_ignore_case(archive, ncx->path);
    if (entry != nullptr) {
      String xml;
      if (archive.read_all(*entry, xml, kMaxTocXmlBytes) == Status::Ok) {
        parse_ncx_toc(xml, ncx->path, entries);
      }
    }
  }
}

std::string toc_title(const std::vector<TocEntry>& entries, std::string_view path) {
  for (const auto& entry : entries) {
    if (entry.path == path) return entry.title;
  }
  return {};
}

// ── DRM ──────────────────────────────────────────────────────

bool is_ignorable_encrypted_path(std::string_view path) {
  if (path.rfind("META-INF/", 0) == 0) return true;
  return ends_with_ignore_case(path, ".ttf") || ends_with_ignore_case(path, ".otf") ||
         ends_with_ignore_case(path, ".woff") || ends_with_ignore_case(path, ".woff2");
}

Status check_drm(const ZipArchive& archive, std::string& detail) {
  if (find_entry_ignore_case(archive, "META-INF/rights.xml") != nullptr ||
      find_entry_ignore_case(archive, "META-INF/sinf.xml") != nullptr) {
    detail = "EPUB 带有 DRM 权利文件";
    return Status::DrmProtected;
  }
  const ZipEntry* encryption = find_entry_ignore_case(archive, "META-INF/encryption.xml");
  if (encryption == nullptr) return Status::Ok;

  String xml;
  const Status status = archive.read_all(*encryption, xml, kMaxXmlBytes);
  if (status != Status::Ok) {
    detail = "encryption.xml 读取失败或过大";
    return Status::DrmProtected;
  }
  XmlReader reader(xml);
  for (;;) {
    const XmlToken token = reader.next();
    if (token == XmlToken::Eof) break;
    if (token != XmlToken::StartTag || reader.name() != "CipherReference") continue;
    const XmlAttribute* uri = reader.attribute("URI");
    if (uri == nullptr) uri = reader.attribute("uri");
    if (uri == nullptr) continue;
    // OCF encryption URIs are relative to the ZIP root, not to META-INF/.
    std::string path;
    if (!resolve_url("", uri->value, path)) {
      detail = "无法解析加密条目";
      return Status::DrmProtected;  // fail closed
    }
    if (is_ignorable_encrypted_path(path)) continue;
    detail = "加密内容: ";
    detail += path;
    return Status::DrmProtected;
  }
  return Status::Ok;
}

// ── Cover selection ──────────────────────────────────────────

const ManifestItem* select_cover(const Package& package) {
  for (const auto& item : package.items) {
    if (contains_word_ignore_case(item.properties, "cover-image")) return &item;
  }
  if (!package.cover_id.empty()) {
    const ManifestItem* item = find_item(package, package.cover_id);
    if (item != nullptr) return item;
  }
  for (const auto& item : package.items) {
    if (!is_cover_image_item(item)) continue;
    if (contains_ignore_case(item.id, "cover") || contains_ignore_case(item.href, "cover")) {
      return &item;
    }
  }
  return nullptr;
}

// ── Build ────────────────────────────────────────────────────

struct FeedContext {
  HtmlToText* parser = nullptr;
};

bool feed_sink(void* raw, const uint8_t* data, size_t size) {
  return static_cast<FeedContext*>(raw)->parser->feed(data, size);
}

Status build_cache_impl(const CachePaths& paths, std::string& detail, ListingCover* preview) {
  const int64_t build_start_us = pal_now_us();
  BuildIo* io = t_build_io;
  pal_stat_t source_info{};
  if (pal_file_stat(paths.source.c_str(), &source_info) != READER_OK ||
      source_info.is_dir) {
    detail = "EPUB 文件不存在";
    return Status::NotFound;
  }
  if (!make_dir(kCacheRoot)) {
    detail = "无法创建缓存目录";
    return Status::CacheIo;
  }
  if (!remove_tree(paths.temp_dir)) {
    detail = "无法清理缓存临时目录";
    return Status::CacheIo;
  }
  if (!make_dir(paths.temp_dir)) {
    detail = "无法创建缓存临时目录";
    return Status::CacheIo;
  }

  io->source = pal_file_open_read(paths.source.c_str());
  if (io->source == nullptr) {
    detail = "EPUB 文件无法打开";
    return Status::NotFound;
  }
  ZipIo zip_io{io->source, file_read_at, source_info.size};
  ZipArchive archive;
  Status status = archive.open(zip_io);
  if (status != Status::Ok) {
    detail = status_text(status);
    return status;
  }
  status = check_drm(archive, detail);
  if (status != Status::Ok) return status;
  PAL_LOGI(TAG, "zip: %llu bytes, %u entries",
           static_cast<unsigned long long>(source_info.size),
           static_cast<unsigned>(archive.entries().size()));

  std::string opf_path;
  status = parse_container(archive, opf_path, detail);
  if (status != Status::Ok) return status;

  const ZipEntry* opf_entry = find_entry_ignore_case(archive, opf_path);
  if (opf_entry == nullptr) {
    detail = "OPF 文件缺失: " + opf_path;
    return Status::BadPackage;
  }
  String opf_xml;
  status = archive.read_all(*opf_entry, opf_xml, kMaxXmlBytes);
  if (status != Status::Ok) {
    detail = "OPF 读取失败";
    return status;
  }
  Package package;
  status = parse_opf(opf_xml, opf_path, package);
  if (status != Status::Ok) {
    detail = status == Status::TooLarge ? "OPF 条目过多" : "OPF 解析失败";
    return status;
  }
  if (preview) {
    // Use the same ZIP limits, image validation, and allocation guard as a
    // full open. Never overwrite img_0.* in an existing reading cache.
    if (!make_dir(paths.dir)) return Status::CacheIo;
    const ManifestItem* cover = select_cover(package);
    if (cover && is_cover_image_item(*cover)) {
      if (const auto* entry = find_entry_ignore_case(archive, cover->path)) {
        BuildState state;
        state.archive = &archive;
        state.temp_dir = paths.temp_dir;
        state.prefix.resize(kPrefixBytes);
        uint32_t index = 0;
        if (extract_image(state, *entry, cover->path, true, index) == ImageResult::Added) {
          const auto& img = state.meta.images[index];
          preview->kind = img.kind;
          preview->path = paths.temp_dir + "/" + img.name.c_str();
        }
      }
    }
    write_listing(paths.dir, package, !preview->path.empty());
    return Status::Ok;
  }
  const std::vector<std::string> documents = spine_documents(package);
  if (documents.empty()) {
    detail = "spine 没有可读的 XHTML";
    return Status::Empty;
  }

  std::vector<TocEntry> toc;
  build_toc(archive, package, toc);
  PAL_LOGI(TAG, "package: title=\"%s\", %u spine documents, %u toc entries",
           package.title.c_str(), static_cast<unsigned>(documents.size()),
           static_cast<unsigned>(toc.size()));

  const std::string text_path = paths.temp_dir + "/content.etxt";
  io->text = pal_file_open_write(text_path.c_str());
  if (io->text == nullptr) {
    detail = "无法创建缓存正文";
    return Status::CacheIo;
  }
  io->text_fill = 0;
  TextSink sink;
  sink.io = io;

  BuildState state;
  state.archive = &archive;
  state.temp_dir = paths.temp_dir;
  state.prefix.resize(kPrefixBytes);

  bool have_cover = false;
  const ManifestItem* cover = select_cover(package);
  if (cover != nullptr && is_cover_image_item(*cover)) {
    const ZipEntry* cover_entry = find_entry_ignore_case(archive, cover->path);
    if (cover_entry != nullptr) {
      uint32_t index = 0;
      const ImageResult result = extract_image(state, *cover_entry, cover->path, true, index);
      if (result == ImageResult::Error) {
        detail = state.detail;
        return state.error;
      }
      if (result == ImageResult::Added) {
        have_cover = true;
        std::string marker;
        marker.push_back(kImageMarker);
        marker += std::to_string(index);
        marker.push_back('\n');
        if (!sink.write(marker)) {
          detail = "封面标记写入失败";
          return Status::CacheIo;
        }
      }
    }
  }

  for (size_t i = 0; i < documents.size(); ++i) {
    const ZipEntry* entry = find_entry_ignore_case(archive, documents[i]);
    if (entry == nullptr) continue;
    std::string fallback = document_basename(documents[i]);
    if (fallback.empty()) fallback = "第" + std::to_string(i + 1) + "章";
    ChapterWriter writer(sink, state, toc_title(toc, documents[i]), std::move(fallback));
    HtmlToText parser(writer, documents[i]);
    FeedContext context{&parser};
    const Status stream_status = archive.stream(*entry, feed_sink, &context, true);
    if (stream_status != Status::Ok) {
      detail = stream_status == Status::Aborted ? state.detail : status_text(stream_status);
      return stream_status == Status::Aborted && state.error != Status::Ok ? state.error
                                                                           : stream_status;
    }
    if (!parser.finish()) {
      detail = state.detail.empty() ? "XHTML 解析失败" : state.detail;
      return state.error != Status::Ok ? state.error : Status::BadPackage;
    }
    if (!writer.finish_document()) {
      detail = state.detail;
      return state.error != Status::Ok ? state.error : Status::CacheIo;
    }
    if (state.error != Status::Ok) {
      detail = state.detail;
      return state.error;
    }
  }

  if (!sink.flush()) {
    detail = "正文收尾失败";
    return Status::CacheIo;
  }
  if (!io_close(io->text, io->text_buf, io->text_fill)) {
    detail = "正文缓存落盘失败";
    return Status::CacheIo;
  }

  if (sink.size == 0) {
    detail = "EPUB 没有可读文本";
    return Status::Empty;
  }

  // The optional shelf file is independent of the text cache and its offsets.
  write_listing(paths.temp_dir, package, have_cover);
  state.meta.extractor_version = kExtractorVersion;
  state.meta.source_size = source_info.size;
  state.meta.source_mtime = 0;  // pal_file_stat 不提供 mtime，改由 sample_hash 判定
  state.meta.source_sample_hash = sample_hash(zip_io);
  state.meta.text_size = sink.size;

  std::string meta_bytes;
  if (!encode_meta(state.meta, meta_bytes)) {
    detail = "缓存元数据编码失败";
    return Status::BadPackage;
  }
  const std::string meta_path = paths.temp_dir + "/meta.bin";
  pal_file_t* meta_file = pal_file_open_write(meta_path.c_str());
  if (meta_file == nullptr) {
    detail = "无法写入缓存元数据";
    return Status::CacheIo;
  }
  const bool meta_ok = write_all(meta_file, meta_bytes);
  const bool meta_close_ok = pal_file_close(meta_file) == READER_OK;
  if (!meta_ok || !meta_close_ok) {
    detail = "缓存元数据落盘失败";
    return Status::CacheIo;
  }

  pal_file_close(io->source);
  io->source = nullptr;

  if (!remove_tree(paths.dir)) {
    detail = "无法替换旧缓存";
    return Status::CacheIo;
  }
  if (pal_file_rename(paths.temp_dir.c_str(), paths.dir.c_str()) != READER_OK) {
    detail = "无法启用新缓存";
    return Status::CacheIo;
  }
  PAL_LOGI(TAG, "cache built: text=%llu bytes, %u images, %u toc entries, %lld ms",
           static_cast<unsigned long long>(sink.size),
           static_cast<unsigned>(state.meta.images.size()),
           static_cast<unsigned>(toc.size()),
           static_cast<long long>((pal_now_us() - build_start_us) / 1000));
  (void)build_start_us;  // 宿主上 PAL_LOGI 是空宏
  return Status::Ok;
}

}  // namespace

Status cache_paths(std::string_view epub, CachePaths& paths) {
  if (epub.empty()) return Status::NotFound;
  char name[17];
  std::snprintf(name, sizeof(name), "%016llx",
                static_cast<unsigned long long>(fnv1a64(epub)));
  paths.source.assign(epub);
  paths.dir = std::string(kCacheRoot) + "/" + name;
  paths.temp_dir = paths.dir + ".tmp";
  paths.text = paths.dir + "/content.etxt";
  paths.meta = paths.dir + "/meta.bin";
  return Status::Ok;
}

Status inspect_cache(const CachePaths& paths, bool& fresh, CacheMeta* fresh_meta) {
  fresh = false;
  pal_stat_t source_info{};
  if (pal_file_stat(paths.source.c_str(), &source_info) != READER_OK ||
      source_info.is_dir) {
    return Status::NotFound;
  }

  pal_stat_t meta_info{};
  if (pal_file_stat(paths.meta.c_str(), &meta_info) != READER_OK ||
      meta_info.size < 56 || meta_info.size > static_cast<uint64_t>(kMaxXmlBytes)) {
    return Status::Ok;
  }
  String meta_bytes;
  meta_bytes.resize(static_cast<size_t>(meta_info.size));
  pal_file_t* meta_file = pal_file_open_read(paths.meta.c_str());
  if (meta_file == nullptr) return Status::Ok;
  const bool read_ok =
      pal_file_read_exact(meta_file, meta_bytes.data(), meta_bytes.size()) != 0;
  pal_file_close(meta_file);
  if (!read_ok) return Status::Ok;

  CacheMeta meta;
  if (!decode_meta(meta_bytes, meta) || meta.extractor_version != kExtractorVersion) {
    return Status::Ok;
  }
  if (meta.source_size != source_info.size) {
    return Status::Ok;
  }

  pal_file_t* source = pal_file_open_read(paths.source.c_str());
  if (source == nullptr) return Status::Ok;
  ZipIo io{source, file_read_at, source_info.size};
  const uint64_t hash = sample_hash(io);
  pal_file_close(source);
  if (hash == 0 || hash != meta.source_sample_hash) return Status::Ok;

  pal_stat_t text_info{};
  if (pal_file_stat(paths.text.c_str(), &text_info) != READER_OK ||
      text_info.size != meta.text_size) {
    return Status::Ok;
  }
  for (const auto& image : meta.images) {
    pal_stat_t image_info{};
    const std::string image_path = paths.dir + "/" + std::string(image.name.data(), image.name.size());
    if (pal_file_stat(image_path.c_str(), &image_info) != READER_OK ||
        image_info.size != image.file_size) {
      return Status::Ok;
    }
  }
  if (fresh_meta) *fresh_meta = std::move(meta);
  fresh = true;
  return Status::Ok;
}

static Status run_extraction(const CachePaths& paths, std::string& detail, ListingCover* preview) {
  BuildIo io;
  io.text_buf = static_cast<uint8_t*>(pal_psram_malloc(kWriteBufferBytes));
  io.image_buf = static_cast<uint8_t*>(pal_psram_malloc(kWriteBufferBytes));
  if (io.text_buf == nullptr) io.text_buf = static_cast<uint8_t*>(pal_internal_malloc(kWriteBufferBytes));
  if (io.image_buf == nullptr) io.image_buf = static_cast<uint8_t*>(pal_internal_malloc(kWriteBufferBytes));
  if (io.text_buf == nullptr || io.image_buf == nullptr) {
    if (io.text_buf != nullptr) pal_psram_free(io.text_buf);
    if (io.image_buf != nullptr) pal_psram_free(io.image_buf);
    detail = "内存不足";
    return Status::NoMemory;
  }

  t_build_io = &io;
  t_in_build = false;
  const std::new_handler previous = std::set_new_handler([] {
    if (t_in_build) longjmp(g_oom_jump, 1);
    abort();
  });
  t_in_build = true;
  Status status = Status::NoMemory;
  if (setjmp(g_oom_jump) == 0) {
    status = build_cache_impl(paths, detail, preview);
  } else {
    detail = "内存不足";
  }
  t_in_build = false;
  std::set_new_handler(previous);
  close_known_files();
  t_build_io = nullptr;
  pal_psram_free(io.text_buf);
  pal_psram_free(io.image_buf);

  if (status != Status::Ok) {
    remove_tree(paths.temp_dir);
  }
  return status;
}

Status build_cache(const CachePaths& paths, std::string& detail) {
  return run_extraction(paths, detail, nullptr);
}

Status prepare_listing(const CachePaths& paths, ListingCover& cover) {
  cover = {};
  std::string detail;
  return run_extraction(paths, detail, &cover);
}

Status ensure_cache(const char* epub, CacheInfo& info, std::string& detail,
                    void (*before_build)(), CacheMeta* fresh_meta) {
  if (epub == nullptr || *epub == '\0') return Status::NotFound;
  Status status = cache_paths(epub, info.paths);
  if (status != Status::Ok) return status;
  bool fresh = false;
  status = inspect_cache(info.paths, fresh, fresh_meta);
  if (status != Status::Ok) return status;
  info.fresh = fresh;
  if (fresh) return Status::Ok;
  if (before_build) before_build();
  status = build_cache(info.paths, detail);
  if (status != Status::Ok) return status;
  info.fresh = false;
  return Status::Ok;
}

}  // namespace reader::epub
