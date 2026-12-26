// Regression test: a UTF-16 index must cover the file, and every page must be
// loadable by read_page().
//
// This drives the REAL reader::text::Reader (txt_reader.cpp), not a hand-written
// model of it. The earlier test_index_pipeline.cpp reimplemented the windowed
// walk, so it kept passing while the firmware's own walk double-advanced the raw
// cursor at every transcode window: pages after a window boundary spanned
// 27-53 KB instead of ~1 KB, read_page() rejected them (kPageReadLimit is
// 16 KiB), and the whole book opened with no readable page at all -- the
// "this TXT is not supported" symptom.
//
// Build: see run_host_tests.sh (test_utf16_index).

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

void put16le(std::string& out, uint16_t value) {
  out.push_back(static_cast<char>(value & 0xff));
  out.push_back(static_cast<char>((value >> 8) & 0xff));
}

// A UTF-16LE file with a BOM: many short paragraphs, so pagination produces
// hundreds of pages and several transcode windows.
std::string make_book(size_t paragraphs) {
  std::string out;
  put16le(out, 0xfeff);
  for (size_t i = 0; i < paragraphs; ++i) {
    // Vary the length so line and page boundaries land at different offsets.
    const size_t chars = 18 + (i * 7) % 23;
    for (size_t c = 0; c < chars; ++c) put16le(out, static_cast<uint16_t>(0x4e00 + (i + c) % 400));
    put16le(out, 0x000d);
    put16le(out, 0x000a);
    if (i % 12 == 11) { put16le(out, 0x000d); put16le(out, 0x000a); }
  }
  return out;
}

void write_file(const char* path, const std::string& data) {
  FILE* file = std::fopen(path, "wb");
  assert(file != nullptr);
  assert(data.empty() || std::fwrite(data.data(), 1, data.size(), file) == data.size());
  std::fclose(file);
}

// The reader must reproduce the file byte for byte, so the test compares against
// a fresh transcode of the bytes it wrote rather than trusting the reader.
void check_coverage(const char* path, const std::string& raw, reader::text::Reader& reader) {
  std::string reference;
  reader::codec::transcode_utf16_to_utf8(
      reinterpret_cast<const uint8_t*>(raw.data()), raw.size(), true, true, reference);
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
}

// Re-lays out each page exactly as ui_renderer.cpp does and checks that every
// character of the page text is actually drawn.
//
// This is the check that catches a page start that is off by one character: the
// page then begins with the previous page's trailing newline, which takes a line
// of its own, so the last line of the page no longer fits and is silently
// dropped. The page text itself still looks plausible, so comparing page text
// against the file (check_coverage above) does not notice.
void check_drawn(reader::text::Reader& reader) {
  const auto& font = reader::font::body_font();
  const int width = LAYOUT_TEXT_WIDTH;
  const int height = reader::display::text_layout_height();
  size_t lossy = 0;
  for (uint32_t p = 0; p < reader.page_count(); ++p) {
    std::string text;
    if (reader.read_page(p, text) != READER_OK) {
      std::printf("read_page(%u) failed\n", p);
      assert(false);
    }
    reader::layout::Config config;
    config.width = width;
    config.height = height;
    config.line_height = font.line_height;
    config.tab_columns = 4;
    config.source_offset = 0;
    config.beginning_of_file = p == 0;
    config.position_glyphs = false;
    config.collect_glyphs = true;
    config.markers = false;
    config.break_before_chapter = false;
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
        std::printf("page %u draws %zu of %zu chars (page starts with 0x%02X)\n", p, glyphs,
                    visible, static_cast<unsigned>(static_cast<unsigned char>(text[0])));
      }
      ++lossy;
    }
  }
  std::printf("pages that do not draw all their text: %zu/%u\n", lossy, reader.page_count());
  assert(lossy == 0);
}

// Every page except the last must be a full page. A short page in the middle of
// the book means the paginator ended a page for a reason that has nothing to do
// with the text: the UTF-16 walk committed a page when its transcode window ran
// out, so the page stopped a few lines in and the next page started with the
// rest of the paragraph. The user sees a sentence cut in half across a page
// break (e.g. "由老师擅自" / "决定学长的未来").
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
  // Same rule the indexer uses, so a page that ends at a chapter title is
  // expected to be short.
  config.break_before_chapter = true;
  const int max_lines = config.height / config.line_height;

  size_t short_pages = 0;
  for (uint32_t p = 0; p + 1 < reader.page_count(); ++p) {
    std::string text;
    assert(reader.read_page(p, text) == READER_OK);
    config.source_offset = reader.page_offset(p);
    reader::layout::Page page;
    reader::layout::layout_page_into(page, text, font, config);
    if (page.line_count < max_lines && !page.ended_at_chapter_break) {
      if (short_pages == 0) {
        std::printf("page %u holds %u of %d lines (span %llu bytes, starts with 0x%02X)\n", p,
                    static_cast<unsigned>(page.line_count), max_lines,
                    static_cast<unsigned long long>(reader.page_offset(p + 1) -
                                                    reader.page_offset(p)),
                    text.empty() ? 0u : static_cast<unsigned>(static_cast<unsigned char>(text[0])));
      }
      ++short_pages;
    }
  }
  std::printf("pages that end before they are full: %zu/%u\n", short_pages, reader.page_count());
  assert(short_pages == 0);
}

}  // namespace

int main(int argc, char** argv) {
  const char* path = argc > 1 ? argv[1] : "/tmp/reader_utf16_index_fixture.txt";
  const std::string raw = make_book(4000);
  write_file(path, raw);

  reader::text::Reader reader;
  const reader_err_t opened = reader.open(path);
  std::printf("open: %s\n", reader_err_name(opened));
  assert(opened == READER_OK);

  reader::text::PageIndex index;
  const reader_err_t built = reader.build_index(index);
  std::printf("build_index: %s pages=%u\n", reader_err_name(built), reader.page_count());
  assert(built == READER_OK);
  assert(reader.page_count() > 100);

  // Every page must be inside read_page()'s limit. This is the invariant the
  // double-advance broke.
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

  // Every page must load, and the pages together must reproduce the file.
  check_coverage(path, raw, reader);
  // ...and the renderer must actually draw every character of every page.
  check_drawn(reader);
  // ...and no page may stop short of a full page (a window boundary must never
  // end a page).
  check_pages_full(reader);

  // A second open must reuse the saved .ridx instead of rebuilding.
  reader::text::Reader again;
  assert(again.open(path) == READER_OK);
  reader::text::PageIndex reused;
  assert(again.build_index(reused) == READER_OK);
  assert(again.page_count() == reader.page_count());

  std::remove(path);
  std::remove((std::string(path) + ".ridx").c_str());

  std::printf("PASS utf16 index coverage\n");
  return 0;
}
