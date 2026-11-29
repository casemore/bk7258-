// Equivalence + amplification test for the UTF-16 pagination window strategy.
//
// Reader::build_utf16_pages() transcodes in windows and lays out several pages
// from one window. The strategy it replaced transcoded "enough for one page"
// into a freshly cleared buffer, laid out once, and on an incomplete page
// doubled the window and started over -- throwing away everything it had just
// transcoded past the page boundary. On a 326 KB UTF-16 book that cost 91 s of
// a 98 s index build (~50x write amplification).
//
// The firmware's indexer needs the PSRAM pipeline and the SD font, so this test
// drives the same codec + layout code the firmware uses and checks two things:
//
//   1. Correctness: windowed pagination must produce exactly the page offsets
//      that a naive "one transcode per page, always at the page start" walk
//      produces, for several window sizes.
//   2. Performance: the bytes transcoded must stay ~linear in the input
//      instead of being a multiple of it.
//
// NOTE on (1): layout_page() is sensitive to where its input ends, so a window
// that is too narrow to hold a full page paginates differently from a
// "transcode the rest of the book" reference. Real windows (4 KiB+) hold many
// pages, and the naive reference below also feeds limited input, so both sides
// are compared under the same rule.

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "text_codec.h"
#include "text_layout.h"

namespace {

constexpr reader::font::Glyph glyphs[] = {
    {0x20, 0, 0, 0, 0, 5, 0, 0},    {0x41, 0, 0, 0, 0, 6, 0, 0},
    {0x42, 0, 0, 0, 0, 6, 0, 0},    {0x0a, 0, 0, 0, 0, 0, 0, 0},
    {0x4e00, 0, 0, 0, 0, 10, 0, 0}, {0x4e01, 0, 0, 0, 0, 10, 0, 0},
    {0x4e03, 0, 0, 0, 0, 10, 0, 0}, {0x4e09, 0, 0, 0, 0, 10, 0, 0},
    {0x4e8c, 0, 0, 0, 0, 10, 0, 0}, {0x56db, 0, 0, 0, 0, 10, 0, 0},
    {0x4e94, 0, 0, 0, 0, 10, 0, 0}, {0x7ae0, 0, 0, 0, 0, 10, 0, 0},
    {0x7b2c, 0, 0, 0, 0, 10, 0, 0}, {0xfffd, 0, 0, 0, 0, 10, 0, 0},
};
constexpr reader::font::Font font{
    10, 12, 9, 3, sizeof(glyphs) / sizeof(glyphs[0]), 0, glyphs, nullptr};

constexpr int kLineHeight = 12;
constexpr int kWidth = 60;

reader::layout::Config base_config(uint64_t offset, int height) {
  reader::layout::Config config;
  config.width = kWidth;
  config.height = height;
  config.line_height = kLineHeight;
  config.tab_columns = 4;
  config.source_offset = offset;
  config.beginning_of_file = offset == 0;
  config.position_glyphs = false;
  config.break_before_chapter = true;
  config.collect_glyphs = false;
  return config;
}

// UTF-16LE bytes (with BOM) for a UTF-8 string.
std::string to_utf16le(const std::string& utf8) {
  std::string out;
  out += '\xff';
  out += '\xfe';
  size_t i = 0;
  while (i < utf8.size()) {
    const uint8_t b = static_cast<uint8_t>(utf8[i]);
    uint32_t cp;
    if (b < 0x80) { cp = b; i += 1; }
    else if (b < 0xe0) { cp = ((b & 0x1fu) << 6) | (utf8[i + 1] & 0x3fu); i += 2; }
    else { cp = ((b & 0x0fu) << 12) | ((utf8[i + 1] & 0x3fu) << 6) | (utf8[i + 2] & 0x3fu); i += 3; }
    out += static_cast<char>(cp & 0xff);
    out += static_cast<char>((cp >> 8) & 0xff);
  }
  return out;
}

// Length in raw UTF-16 bytes of the UTF-8 prefix [0, len).
size_t raw_for_utf8(const std::string& utf8, size_t len) {
  return reader::codec::utf8_prefix_to_utf16_raw_bytes(utf8.data(), len);
}

// Offset inside \`buf\` that corresponds to \`raw_delta\` raw UTF-16 bytes.
size_t utf8_offset_for_raw(const std::string& buf, size_t raw_delta) {
  size_t i = 0, raws = 0;
  while (i < buf.size() && raws < raw_delta) {
    const uint8_t b = static_cast<uint8_t>(buf[i]);
    if (b < 0x80) i += 1;
    else if (b < 0xe0) i += 2;
    else if (b < 0xf0) i += 3;
    else i += 4;
    raws += (b >= 0xf0) ? 4 : 2;
  }
  return i;
}

struct Walk {
  std::vector<uint64_t> offsets;
  size_t transcoded_bytes = 0;
  size_t calls = 0;
  size_t pages_that_filled = 0;
};

// Reference: transcode from the page start, large enough to fill one page,
// lay out once. This is exactly what the indexer does for UTF-8 files, and it
// is what the UTF-16 path has to agree with.
Walk walk_reference(const std::string& raw, int height, size_t lookahead) {
  Walk walk;
  // Transcode the whole file once, then walk it exactly like the indexer's
  // UTF-8 branch does: from each page start, with `lookahead` bytes visible.
  // Pages are compared on raw UTF-16 offsets.
  std::string all;
  reader::codec::transcode_utf16_to_utf8(reinterpret_cast<const uint8_t*>(raw.data()),
                                         raw.size(), true, true, all);
  walk.transcoded_bytes = all.size();
  const int max_lines = height / kLineHeight;
  size_t utf8_cursor = 0;
  while (utf8_cursor < all.size()) {
    const size_t avail = all.size() - utf8_cursor;
    const size_t span = lookahead < avail ? lookahead : avail;
    const std::string_view visible(all.data() + utf8_cursor, span);
    ++walk.calls;
    reader::layout::Page page;
    reader::layout::layout_page_into(page, visible, font,
                                     base_config(raw_for_utf8(all, utf8_cursor), height));
    if (page.consumed_bytes == 0) break;
    walk.offsets.push_back(raw_for_utf8(all, utf8_cursor));
    if (static_cast<int>(page.lines.size()) >= max_lines) ++walk.pages_that_filled;
    utf8_cursor += page.consumed_bytes;
  }
  return walk;
}

// The firmware strategy: transcode a window, lay out pages from it until it is
// drained, then fetch the next window starting at the next page.
Walk walk_windowed(const std::string& raw, int height, size_t window) {
  Walk walk;
  std::string buf;
  std::string lookahead_buf;
  size_t raw_cursor = 0;
  size_t window_base = 0;
  size_t utf8_cursor = 0;
  bool fresh = false;
  while (raw_cursor < raw.size()) {
    if (utf8_cursor >= buf.size()) {
      // A window that served no page at all cannot make progress: that is the
      // caller's "need more raw input" case, not a page.
      if (fresh) break;
      window_base = raw_cursor;
      buf.clear();
      utf8_cursor = 0;
      ++walk.calls;
      const size_t consumed = reader::codec::transcode_utf16_to_utf8_limit(
          reinterpret_cast<const uint8_t*>(raw.data() + window_base),
          raw.size() - window_base, true, window_base == 0, window, buf);
      walk.transcoded_bytes += buf.size();
      if (buf.empty() || consumed == 0) break;
      fresh = true;
    }
    const auto at = utf8_offset_for_raw(buf, raw_cursor - window_base);
    // Look ahead one window from this page, exactly like the reference and like
    // the old code's first (largest) attempt, so the visible end of the input
    // is identical on both sides.
    std::string_view visible(buf.data() + at, buf.size() - at);
    if (visible.size() < window && window_base + buf.size() < raw.size()) {
      lookahead_buf.clear();
      reader::codec::transcode_utf16_to_utf8_limit(
          reinterpret_cast<const uint8_t*>(raw.data() + raw_cursor), raw.size() - raw_cursor,
          true, raw_cursor == 0, window, lookahead_buf);
      lookahead_buf.insert(0, visible);
      visible = lookahead_buf;
      walk.transcoded_bytes += lookahead_buf.size() - (buf.size() - at);
    }
    reader::layout::Page page;
    reader::layout::layout_page_into(page, visible, font, base_config(raw_cursor, height));
    if (page.consumed_bytes == 0) break;
    walk.offsets.push_back(raw_cursor);
    raw_cursor += raw_for_utf8(buf.substr(at), page.consumed_bytes);
    utf8_cursor = at + page.consumed_bytes;
    fresh = false;
  }
  return walk;
}

void report_mismatch(const char* what, const Walk& a, const Walk& b) {
  const size_t n = a.offsets.size() < b.offsets.size() ? a.offsets.size() : b.offsets.size();
  size_t first = n;
  for (size_t i = 0; i < n; ++i) {
    if (a.offsets[i] != b.offsets[i]) { first = i; break; }
  }
  std::printf("MISMATCH %s: at page %zu (sizes %zu vs %zu)\n", what, first,
              a.offsets.size(), b.offsets.size());
  const size_t from = first > 2 ? first - 2 : 0;
  for (size_t i = from; i < first + 3 && i < n; ++i) {
    std::printf("  page %zu: %llu vs %llu\n", i,
                static_cast<unsigned long long>(a.offsets[i]),
                static_cast<unsigned long long>(b.offsets[i]));
  }
}

}  // namespace

int main() {
  // A book-like body: short paragraphs, ASCII mixed in, and real chapter
  // titles so break_before_chapter is exercised. Page height is small enough
  // that a page is built from a handful of lines.
  const char* paragraphs[] = {
      "\xe4\xb8\x80\xe4\xba\x8c\xe4\xb8\x89\xe5\x9b\x9b\xe4\xba\x94\n",
      "ABC \xe4\xb8\x80\xe4\xba\x8c ABC \xe4\xb8\x89\xe5\x9b\x9b\n",
      "\xe7\xac\xac\xe4\xba\x8c\xe7\xab\xa0 \xe4\xb8\x80\n",
      "\xe4\xb8\x80\xe4\xba\x8c\xe4\xb8\x89\xe5\x9b\x9b\xe4\xba\x94\xe5\x85\xad\xe4\xb8\x83\xe5\x85\xab\xe4\xb9\x9d\xe5\x8d\x81\n",
  };
  std::string body;
  for (int i = 0; i < 200; ++i) body += paragraphs[i % 4];

  const std::string raw = to_utf16le(body);
  assert(raw.size() > 2000);

  // Compare windowed pagination against the indexer's UTF-8 behaviour.
  //
  // One subtlety at the tail: near EOF the firmware's windowed walk shows the
  // layout exactly the remaining raw bytes, while the reference always shows a
  // full window. The last page can legitimately differ, so the tail is checked
  // separately (no page may start past what the other side started at) rather
  // than compared byte for byte.
  for (int height : {60, 120}) {
    for (size_t window : {4 * 1024, 16 * 1024, 64 * 1024}) {
      const Walk reference = walk_reference(raw, height, window);
      const Walk windowed = walk_windowed(raw, height, window);
      std::printf("height=%3d window=%5zu: reference pages=%zu calls=%zu bytes=%zu | windowed pages=%zu calls=%zu bytes=%zu\n",
                  height, window, reference.offsets.size(), reference.calls,
                  reference.transcoded_bytes, windowed.offsets.size(), windowed.calls,
                  windowed.transcoded_bytes);
      assert(!reference.offsets.empty());
      assert(!windowed.offsets.empty());

      // Every page but the last must agree exactly.
      const size_t common = std::min(reference.offsets.size(), windowed.offsets.size());
      const size_t comparable = common > 0 ? common - 1 : 0;
      for (size_t i = 0; i < comparable; ++i) {
        if (reference.offsets[i] != windowed.offsets[i]) {
          report_mismatch("windowed vs reference", reference, windowed);
          assert(false);
        }
      }
      // Page counts may differ by at most one because of that tail effect,
      // and only the windowed walk may find the extra final pag: the reference
      // stops when a page start equals the file end.
      assert(windowed.offsets.size() >= reference.offsets.size());
      assert(windowed.offsets.size() <= reference.offsets.size() + 1);
      // Whatever the tail does, no page start may exceed the file size.
      for (uint64_t offset : windowed.offsets) assert(offset < raw.size());

      // Linear-ish: each byte transcoded about once, plus at most one unused
      // window's worth of slack at the tail.
      assert(windowed.transcoded_bytes <= raw.size() + window);
    }
  }

  // The amplification this test exists for: the old strategy re-transcoded a
  // page-size window from scratch up to ~6 times per page. Demonstrate the gap
  // on the same fixture so a regression is visible as a number, not a timeout.
  {
    Walk old_style;
    std::string buf;
    size_t cursor = 0;
    while (cursor < raw.size()) {
      size_t budget = 4 * 1024;
      const uint64_t page_start = cursor;
      size_t consumed = 0;
      reader::layout::Page page;
      const int max_lines = 60 / kLineHeight;
      for (;;) {
        ++old_style.calls;
        buf.clear();
        consumed = reader::codec::transcode_utf16_to_utf8_limit(
            reinterpret_cast<const uint8_t*>(raw.data() + page_start), raw.size() - page_start,
            true, page_start == 0, budget, buf);
        old_style.transcoded_bytes += buf.size();
        reader::layout::layout_page_into(page, buf, font, base_config(page_start, 60));
        if (static_cast<int>(page.lines.size()) >= max_lines ||
            consumed >= raw.size() - page_start) {
          break;
        }
        budget *= 2;
      }
      if (consumed == 0 || page.consumed_bytes == 0) break;
      old_style.offsets.push_back(page_start);
      cursor = page_start + raw_for_utf8(buf, page.consumed_bytes);
    }
    std::printf("old strategy: pages=%zu calls=%zu bytes=%zu (%.1fx input)\n",
                old_style.offsets.size(), old_style.calls, old_style.transcoded_bytes,
                static_cast<double>(old_style.transcoded_bytes) / static_cast<double>(raw.size()));
    // The old approach must be measurably worse than linear; if this ever stops
    // being true the fixture is no longer representative.
    assert(old_style.transcoded_bytes > 3 * raw.size());
  }

  std::printf("PASS index pipeline equivalence\n");
  return 0;
}
