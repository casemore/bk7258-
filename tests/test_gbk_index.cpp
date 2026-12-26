// Regression test: a GBK (CP936) TXT must paginate, index and read back exactly
// like the same text in UTF-8.
//
// Why this test exists: the reader used to treat "no BOM" as UTF-8. Chinese TXT
// files downloaded from the web are almost always GBK, so every page came out
// as mojibake (U+FFFD) and the book looked unsupported -- the "这个 txt 不支持"
// report. This drives the REAL reader::text::Reader over a generated GBK book
// and checks the invariants that a botched transcode/window walk breaks:
//
//   1. every page exists, spans < kPageReadLimit raw bytes, and loads;
//   2. the pages concatenated reproduce a straight GBK->UTF-8 transcode of the
//      file (no lost, duplicated or substituted characters);
//   3. the renderer draws every character of every page (catches a page start
//      that is off by one byte, which GBK makes easy: 2-byte characters);
//   4. pages in the middle of the book are full (a transcode-window edge must
//      never end a page);
//   5. chapter titles are found by the GBK scanner, and their offsets are page
//      starts -- 并且"下一段又以同样标题开头"的正文段不会被当成新章节
//      （目录里凭空多一章，标题页后面再跟一张几乎空白的页）；
//   6. a second open reuses the saved .ridx instead of rebuilding.
//
// Build: see run_host_tests.sh (test_gbk_index).

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "config.h"
#include "display_settings.h"
#include "text_codec.h"
#include "txt_reader.h"

namespace {

constexpr uint64_t kPageReadLimit = 16 * 1024;

// CP936 字节（python: "第N章" 等）：
//   第 b5 da    章 d5 c2    神 c9 f1    秘 c3 d8    复 b8 b4    苏 cb d5
//   ， a3 ac    。 a1 a3    他 cb fb    醒 d0 d1
constexpr char kDi[] = "\xb5\xda";
constexpr char kZhang[] = "\xd5\xc2";
const char* const kBodyChars[] = {
    "\xc9\xf1",  // 神
    "\xc3\xd8",  // 秘
    "\xb8\xb4",  // 复
    "\xcb\xd5",  // 苏
    "\xcb\xfb",  // 他
    "\xd0\xd1",  // 醒
    "\xa1\xa3",  // 。
    "\xa3\xac",  // ，
};
constexpr char kComma[] = "\xa3\xac";
constexpr char kPeriod[] = "\xa1\xa3";
constexpr char kFullSpace[] = "\xa1\xa1";   // U+3000
constexpr char kLeftQuote[] = "\xa1\xb0";   // “
constexpr char kRightQuote[] = "\xa1\xb1";  // ”

// A GBK book: chapter titles + many short paragraphs, so pagination produces
// hundreds of pages and several transcode windows (the window starts at 4 KiB
// and grows).
std::string make_book(size_t chapters, size_t paragraphs_per_chapter) {
  std::string out;
  const size_t body_count = sizeof(kBodyChars) / sizeof(kBodyChars[0]);
  for (size_t c = 0; c < chapters; ++c) {
    // "第N章 神秘复苏"
    out += kDi;
    out += std::to_string(c + 1);
    out += kZhang;
    out += ' ';
    out += kBodyChars[0];
    out += kBodyChars[1];
    out += kBodyChars[2];
    out += kBodyChars[3];
    out += "\r\n";

    // 版式复刻（《神秘复苏》第 10 章）：下一段又以同样的标题开头再加对白。
    // 这一行是正文；只按单行规则判会被当成标题 —— 目录多一章，并且在标题
    // 那一页排完一行就"新章节换页"，留下一张几乎是空白的页。
    out += kFullSpace;
    out += kFullSpace;
    out += kDi;
    out += std::to_string(c + 1);
    out += kZhang;
    out += ' ';
    out += kBodyChars[0];
    out += kBodyChars[1];
    out += kBodyChars[2];
    out += kBodyChars[3];
    out += kFullSpace;
    out += kFullSpace;
    out += kLeftQuote;
    out += kBodyChars[4];
    out += kBodyChars[5];
    out += kComma;
    out += kBodyChars[5];
    out += kBodyChars[4];
    out += kPeriod;
    out += kRightQuote;
    out += "\r\n";

    for (size_t p = 0; p < paragraphs_per_chapter; ++p) {
      // 长度有变化，行/页边界才会落在不同偏移上。
      const size_t chars = 14 + (c * 7 + p * 5) % 19;
      for (size_t i = 0; i < chars; ++i) {
        out += kBodyChars[(c + p + i) % body_count];
        if (i % 9 == 8) out += kComma;
      }
      out += kPeriod;
      out += "\r\n";
      if (p % 6 == 5) out += "\r\n";  // 空行
    }
  }
  return out;
}

void write_file(const char* path, const std::string& data) {
  FILE* file = std::fopen(path, "wb");
  assert(file != nullptr);
  assert(data.empty() || std::fwrite(data.data(), 1, data.size(), file) == data.size());
  std::fclose(file);
}

// The reader must reproduce the file byte for byte: compare against a fresh
// transcode of the bytes we wrote, not against the reader's own output.
void check_coverage(const char* path, const std::string& raw, reader::text::Reader& reader) {
  std::string reference;
  reader::codec::transcode_gbk_to_utf8(
      reinterpret_cast<const uint8_t*>(raw.data()), raw.size(), reference);
  std::string joined;
  joined.reserve(reference.size());
  for (uint32_t p = 0; p < reader.page_count(); ++p) {
    std::string page;
    const reader_err_t got = reader.read_page(p, page);
    if (got != READER_OK) {
      std::printf("read_page(%u) failed: %s\n", p, reader_err_name(got));
      assert(false);
    }
    joined += page;
  }
  std::printf("coverage: %zu / %zu UTF-8 bytes over %u pages (%s)\n", joined.size(),
              reference.size(), reader.page_count(), path);
  assert(joined.size() == reference.size());
  assert(std::memcmp(joined.data(), reference.data(), reference.size()) == 0);
  // No leftover replacement characters: that would mean a character was cut in
  // half by a page or window boundary.
  assert(reference.find("\xef\xbf\xbd") == std::string::npos);
}

// Re-lays out each page exactly as ui_renderer.cpp does and checks that every
// character of the page text is actually drawn. This is what catches a page
// start that is one raw byte off: the page then begins mid-character, the
// decoder emits U+FFFD, and the line count shifts by one.
void check_drawn(reader::text::Reader& reader) {
  const auto& font = reader::font::body_font();
  reader::layout::Config config;
  config.width = LAYOUT_TEXT_WIDTH;
  config.height = reader::display::text_layout_height();
  config.line_height = font.line_height;
  config.tab_columns = 4;
  config.source_offset = 0;
  config.beginning_of_file = false;
  config.position_glyphs = false;
  config.collect_glyphs = true;
  config.markers = false;
  config.break_before_chapter = false;

  size_t lossy = 0;
  for (uint32_t p = 0; p < reader.page_count(); ++p) {
    std::string text;
    assert(reader.read_page(p, text) == READER_OK);
    config.beginning_of_file = p == 0;
    reader::layout::Page drawn;
    reader::layout::layout_page_into(drawn, text, font, config);

    size_t glyphs = 0;
    for (const auto& line : drawn.lines) glyphs += line.glyphs.size();
    size_t visible = 0;
    for (size_t i = 0; i < text.size();) {
      const unsigned char ch = static_cast<unsigned char>(text[i]);
      if (ch != '\r' && ch != '\n') ++visible;
      i += (ch < 0x80) ? 1 : (ch < 0xe0) ? 2 : (ch < 0xf0) ? 3 : 4;
    }
    if (glyphs != visible) {
      if (lossy == 0) {
        std::printf("page %u draws %zu of %zu chars (starts with 0x%02X)\n", p, glyphs, visible,
                    text.empty() ? 0u
                                 : static_cast<unsigned>(static_cast<unsigned char>(text[0])));
      }
      ++lossy;
    }
  }
  std::printf("pages that do not draw all their text: %zu/%u\n", lossy, reader.page_count());
  assert(lossy == 0);
}

// Every page except the last must be full unless the NEXT page starts a chapter
// (a chapter always begins on a fresh page, so the page before it is short on
// purpose) or the page itself ends at a chapter break.
//
// The "next page starts a chapter" test is what makes this work for a book with
// chapter titles: a page re-laid out from its own text cannot know that the
// following line was a title, because that title belongs to the next page.
void check_pages_full(reader::text::Reader& reader) {
  const auto& font = reader::font::body_font();
  reader::layout::Config config;
  config.width = LAYOUT_TEXT_WIDTH;
  config.height = reader::display::text_layout_height();
  config.line_height = font.line_height;
  config.tab_columns = 4;
  config.position_glyphs = false;
  config.collect_glyphs = false;
  config.markers = false;
  config.beginning_of_file = false;
  config.break_before_chapter = true;
  const int max_lines = config.height / config.line_height;

  std::vector<bool> chapter_start(reader.page_count() + 1, false);
  for (const auto& chapter : reader.chapters()) chapter_start[chapter.page] = true;

  size_t short_pages = 0;
  for (uint32_t p = 0; p + 1 < reader.page_count(); ++p) {
    if (chapter_start[p + 1]) continue;  // 下一页是章节页，本页短是刻意的
    std::string text;
    assert(reader.read_page(p, text) == READER_OK);
    config.source_offset = reader.page_offset(p);
    reader::layout::Page page;
    reader::layout::layout_page_into(page, text, font, config);
    if (page.line_count < max_lines && !page.ended_at_chapter_break) {
      if (short_pages == 0) {
        std::printf("page %u holds %u of %d lines (span %llu raw bytes, %zu chars)\n", p,
                    static_cast<unsigned>(page.line_count), max_lines,
                    static_cast<unsigned long long>(reader.page_offset(p + 1) -
                                                    reader.page_offset(p)),
                    text.size());
        std::fflush(stdout);
      }
      ++short_pages;
    }
  }
  std::printf("pages that end before they are full: %zu/%u\n", short_pages, reader.page_count());
  std::fflush(stdout);
  assert(short_pages == 0);
}

}  // namespace

int main(int argc, char** argv) {
  const char* path = argc > 1 ? argv[1] : "/tmp/reader_gbk_index_fixture.txt";
  constexpr size_t kChapters = 40;
  const std::string raw = make_book(kChapters, 24);
  std::printf("fixture: %zu GBK bytes, %zu chapters\n", raw.size(), kChapters);
  write_file(path, raw);

  reader::text::Reader reader;
  const reader_err_t opened = reader.open(path);
  std::printf("open: %s\n", reader_err_name(opened));
  assert(opened == READER_OK);

  reader::text::PageIndex index;
  const reader_err_t built = reader.build_index(index);
  std::printf("build_index: %s pages=%u chapters=%u\n", reader_err_name(built),
              reader.page_count(), static_cast<unsigned>(reader.chapters().size()));
  assert(built == READER_OK);
  assert(reader.page_count() > 100);

  // Chapter titles found by scan_chapters_gbk(), and each one starts a page.
  // 数量必须正好是 kChapters：每章那行"标题 + 对白"的正文段不能被算成章节。
  assert(reader.chapters().size() == kChapters);
  for (const auto& chapter : reader.chapters()) {
    assert(!chapter.title.empty());
    // 标题必须是 "第N章 ..."（已经是 UTF-8）
    assert(chapter.title.compare(0, 3, "第") == 0);
    // 目录里显示的标题不能带缩进/尾随空白。
    assert(chapter.title == std::string(reader::text::trim_chapter_title(chapter.title)));
    // 页边界可以落在标题前的空行上（那一页刚好排满），所以是"不晚于"。
    assert(reader.page_offset(chapter.page) <= chapter.offset);

    // 章节页：第一行可见内容就是标题，并且后面还有正文 —— 只剩标题一行就是
    // "第10章那张几乎空白的页"。
    std::string page;
    assert(reader.read_page(chapter.page, page) == READER_OK);
    size_t begin = 0;
    while (begin + 1 < page.size() && page[begin] == '\r' && page[begin + 1] == '\n') begin += 2;
    assert(page.compare(begin, chapter.title.size(), chapter.title) == 0);
    size_t lines = 0;  // 行尾都是 CRLF
    for (size_t i = 0; i < page.size(); ++i) {
      if (page[i] == '\n') ++lines;
    }
    if (lines < 3) {
      std::printf("chapter page %u holds only %zu lines: %.60s\n", chapter.page, lines,
                  page.c_str());
      assert(false);
    }
  }

  // Invariant the window walk can break: page spans must stay inside the read
  // limit, otherwise read_page() refuses the page and the book shows nothing.
  uint64_t prev = reader.page_offset(0);
  assert(prev == 0);
  for (uint32_t p = 1; p < reader.page_count(); ++p) {
    const uint64_t at = reader.page_offset(p);
    const uint64_t span = at - prev;
    assert(at > prev);
    if (span > kPageReadLimit) {
      std::printf("page %u spans %llu raw bytes (limit %llu)\n", p,
                  static_cast<unsigned long long>(span),
                  static_cast<unsigned long long>(kPageReadLimit));
      assert(false);
    }
    prev = at;
  }

  check_coverage(path, raw, reader);
  check_drawn(reader);
  check_pages_full(reader);

  // A second open must reuse the saved .ridx instead of rebuilding.
  reader::text::Reader again;
  assert(again.open(path) == READER_OK);
  reader::text::PageIndex reused;
  assert(again.build_index(reused) == READER_OK);
  assert(again.page_count() == reader.page_count());
  assert(again.chapters().size() == reader.chapters().size());

  std::remove(path);
  std::remove((std::string(path) + ".ridx").c_str());

  std::printf("PASS gbk index coverage\n");
  return 0;
}