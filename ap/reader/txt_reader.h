#pragma once

#include "pal/pal_err.h"
#include "pal/pal_file.h"

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "chapter_detector.h"
#include "reader_font.h"
#include "text_layout.h"
#include "pal/pal_mem.h"
#include "pal/pal_rtos.h"
#include "pal/pal_time.h"
#include "reader_index.h"
#include "text_codec.h"

namespace reader::text {

struct PageIndex {
  index_format::OffsetVector offsets;
  uint64_t file_size = 0;
};

struct Chapter {
  uint64_t offset = 0;
  uint32_t page = 0;
  std::string title;
};

struct OpenOptions {
  // EPUB 缓存正文：以 0x0C（章节）/0x0E（插图）开头的行是结构标记而不是
  // 文字；启发式章节识别关闭。要求 UTF-8。
  bool explicit_markers = false;
};

class Reader {
 public:
  Reader() = default;
  ~Reader();

  reader_err_t open(const char* path);
  reader_err_t open(const char* path, OpenOptions options);
  bool explicit_markers() const { return explicit_markers_; }
  void close();
  bool index_needs_rebuild();
  /**
   * 缓存索引是否可以直接使用：索引文件存在，且文件头里的 file_size、
   * modified_time、layout_signature 都与当前参数一致。
   *
   * 只读 40 字节文件头，不做 CRC 校验，也不解析页表。调用方用它决定
   * 「要不要先给用户显示建索引提示」——那个判断发生在打开书的阻塞调用
   * 之前，不能为此读一遍整本索引。
   *
   * index_needs_rebuild() 才是完整判断（含 CRC 与页表解析），用于决定
   * 是否真的重建。
   */
  bool index_is_fresh();
  reader_err_t read_page(uint32_t page, std::string& utf8);
  reader_err_t build_index(PageIndex& index);
  uint32_t page_count() const { return static_cast<uint32_t>(index_.offsets.size()); }
  uint32_t page_for_offset(uint64_t offset) const {
    const auto it = std::upper_bound(index_.offsets.begin(), index_.offsets.end(), offset);
    return it == index_.offsets.begin() ? 0 : static_cast<uint32_t>(it - index_.offsets.begin() - 1);
  }
  uint64_t page_offset(uint32_t page) const {
    return page < index_.offsets.size() ? index_.offsets[page] : index_.file_size;
  }
  bool open() const { return file_ != nullptr; }
  const std::vector<Chapter>& chapters() const { return chapters_; }

 private:
  reader_err_t seek(uint64_t offset);
  reader_err_t load_index(const index_format::Metadata& metadata, PageIndex& index);
  reader_err_t build_index_pipeline(const index_format::Metadata& metadata, PageIndex& index);
  reader_err_t build_index_pipeline_impl(const index_format::Metadata& metadata, PageIndex& index);
  // Transcoded page walk (UTF-16 LE/BE and GBK): transcodes one window of raw
  // bytes, lays out as many pages as fit in it, then moves on. Kept separate
  // from the UTF-8 loop because the window is stateful across pages -- see the
  // definition for why.
  void build_transcoded_pages(const std::string& raw, size_t& raw_cursor, uint64_t pending_offset,
                              bool at_eof, const font::Font& layout_font,
                              const uint8_t* bmp_advances,
                              const layout::ExtendedAdvance* wide_advances, size_t wide_count,
                              codec::Encoding encoding, size_t& utf8_cursor, size_t& window,
                              std::string& utf8_buf, size_t& raw_after_window, layout::Page& page,
                              PageIndex& index, reader_err_t& result, bool& done,
                              int64_t& transcode_us, int64_t& layout_us);
  reader_err_t save_index(const index_format::Metadata& metadata, const PageIndex& index);
  void scan_chapters(const uint8_t* data, size_t size, uint64_t base_offset);
  void scan_chapters_utf16(const uint8_t* data, size_t size, uint64_t base_offset, bool is_le);
  void scan_chapters_gbk(const uint8_t* data, size_t size, uint64_t base_offset);
  // 三种扫描器共用的入库口：去掉标题首尾空白，并丢掉"上一章标题的正文复述"
  // （单独一行标题后面那段又以同样标题开头的正文）。
  void record_chapter(uint64_t offset, std::string_view utf8_line);
  void map_chapters_to_pages(const index_format::OffsetVector& offsets);
  std::string index_path() const;

  pal_file_t* file_ = nullptr;
  std::string path_;
  PageIndex index_;
  std::vector<Chapter> chapters_;
  codec::Encoding encoding_ = codec::Encoding::Utf8;
  bool explicit_markers_ = false;
};

}  // namespace reader::text
