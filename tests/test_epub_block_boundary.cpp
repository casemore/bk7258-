// Regression test: an EPUB chapter marker line that ends exactly on a 512 KiB
// read-block boundary must not become a blank page.
//
// layout_page_into() reports "consumed a chapter marker but laid out no line"
// as forced_break, which is right for a genuinely empty chapter and wrong when
// the input block simply ended right after the marker. The indexer used to
// commit that page, so the reader showed an empty page at the start of the
// chapter (reproduced: a 20-byte page containing only the invisible marker).
//
// Invariant: no page may consist solely of structural markers and whitespace.
//
// Build: see run_host_tests.sh (test_epub_block_boundary).
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "config.h"
#include "epub/epub_marker.h"
#include "txt_reader.h"

namespace {

constexpr char kChapterMarker = '\f';
constexpr char kImageMarker = '\x0e';
constexpr size_t kBlock = 512 * 1024;  // IDX_READ_BLOCK_SIZE
constexpr const char* kTitle = "横跨边界章节";

// Text of exactly `bytes` UTF-8 bytes, ending on a paragraph break so the next
// line starts a new paragraph.
std::string fill(size_t bytes) {
  std::string out;
  const char* para =
      "　　这一行用来把正文填充到指定的字节数，内容本身并不重要，"
      "只要它由完整的汉字组成、段落之间有两个换行即可。\n\n";
  while (out.size() + std::strlen(para) <= bytes) out += para;
  while (out.size() < bytes) out.push_back('x');
  if (!out.empty()) out.back() = '\n';
  return out;
}

// A chapter marker line starting at `marker_start` (which must be a line start).
std::string build(size_t marker_start, size_t total) {
  std::string out = fill(marker_start);
  out.push_back(kChapterMarker);
  out += kTitle;
  out.push_back('\n');
  out += "　　标记之后的正文，应当出现在紧接标记的这一页上。\n\n";
  if (total > out.size()) out += fill(total - out.size());
  return out;
}

// True when every byte of the page is a structural marker line or whitespace,
// i.e. the reader would draw nothing.
bool blank_page(std::string_view page) {
  size_t i = 0;
  while (i < page.size()) {
    const reader::epub::Marker marker = reader::epub::scan_marker_line(page, i);
    if (marker.kind == reader::epub::MarkerKind::Chapter ||
        marker.kind == reader::epub::MarkerKind::Image) {
      i = marker.end;
      continue;
    }
    const char ch = page[i];
    if (ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n') return false;
    ++i;
  }
  return true;
}

void write_file(const char* path, const std::string& data) {
  FILE* file = std::fopen(path, "wb");
  assert(file != nullptr);
  assert(data.empty() || std::fwrite(data.data(), 1, data.size(), file) == data.size());
  std::fclose(file);
}

// Returns true when the case is handled correctly.
bool run_case(const char* path, size_t marker_start, size_t total) {
  const std::string text = build(marker_start, total);
  write_file(path, text);
  std::remove((std::string(path) + ".ridx").c_str());

  reader::text::Reader reader;
  reader::text::OpenOptions options;
  options.explicit_markers = true;
  if (reader.open(path, options) != READER_OK) return false;
  reader::text::PageIndex index;
  if (reader.build_index(index) != READER_OK) return false;

  std::string joined;
  size_t blanks = 0;
  for (uint32_t p = 0; p < reader.page_count(); ++p) {
    std::string page;
    if (reader.read_page(p, page) != READER_OK) return false;
    if (!page.empty() && blank_page(page)) {
      if (blanks == 0) {
        std::printf("blank page %u (span %llu bytes)\n", p,
                    (unsigned long long)((p + 1 < reader.page_count()
                                              ? reader.page_offset(p + 1)
                                              : index.file_size) -
                                         reader.page_offset(p)));
      }
      ++blanks;
    }
    joined += page;
  }
  bool chapter_found = false;
  for (const auto& chapter : reader.chapters()) {
    if (chapter.title.find("横跨边界") != std::string::npos) chapter_found = true;
  }
  const bool ok = joined == text && chapter_found && blanks == 0;
  std::remove(path);
  std::remove((std::string(path) + ".ridx").c_str());
  return ok;
}

// Cache-like text with many chapters and images: the general EPUB pagination
// shape, well over two read blocks.
void check_general_shape(const char* path) {
  std::string text;
  const char* body[] = {
      "　　这是一个用来测试分页的段落，它需要足够长，长到一行放不下，"
      "于是排版器会在适当的位置折行，而页边界绝对不能落在句子中间。\n\n",
      "　　第二段文字稍微短一点，但也要有几十个汉字，确保每一页都被填满。\n\n",
      "　　「引号里的对白也算正文。」他说完便转身离开了教室。\n\n",
  };
  for (size_t c = 0; c < 420; ++c) {
    char line[128];
    std::snprintf(line, sizeof line, "%c第%zu章 测试章节标题\n", kChapterMarker, c + 1);
    text += line;
    std::snprintf(line, sizeof line, "第%zu章 测试章节标题\n\n", c + 1);
    text += line;
    for (size_t p = 0; p < 26; ++p) text += body[(c + p) % 3];
    if (c % 5 == 0) {
      std::snprintf(line, sizeof line, "%c%zu\n", kImageMarker, c / 5);
      text += line;
    }
  }
  write_file(path, text);
  std::remove((std::string(path) + ".ridx").c_str());

  reader::text::Reader reader;
  reader::text::OpenOptions options;
  options.explicit_markers = true;
  assert(reader.open(path, options) == READER_OK);
  reader::text::PageIndex index;
  assert(reader.build_index(index) == READER_OK);

  std::string joined;
  for (uint32_t p = 0; p < reader.page_count(); ++p) {
    std::string page;
    assert(reader.read_page(p, page) == READER_OK);
    joined += page;
  }
  std::printf("general shape: %zu / %zu bytes over %u pages, chapters=%zu\n", joined.size(),
              text.size(), reader.page_count(), reader.chapters().size());
  assert(joined == text);

  std::remove(path);
  std::remove((std::string(path) + ".ridx").c_str());
}

}  // namespace

int main() {
  const char* path = "/tmp/reader_epub_block_boundary.txt";
  const size_t total = 2 * kBlock + 150000;
  const size_t marker_len = 1 + std::strlen(kTitle) + 1;  // marker + title + '\n'

  // Put the END of the marker line on the block boundary, plus a few offsets
  // either side, and also deep inside a block as a control.
  const long deltas[] = {-6, -3, -2, -1, 0, 1, 2, 3, 6, 5000};
  size_t failures = 0;
  for (long delta : deltas) {
    const size_t end = static_cast<size_t>(static_cast<long>(kBlock) + delta);
    const size_t start = end >= marker_len ? end - marker_len : 0;
    const bool ok = run_case(path, start, total);
    std::printf("marker ends at block%+ld: %s\n", delta, ok ? "OK" : "FAIL");
    if (!ok) ++failures;
  }

  check_general_shape(path);

  assert(failures == 0);
  std::printf("PASS epub block boundary\n");
  return 0;
}
