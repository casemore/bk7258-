// Host tests for EPUB marker pagination. The indexer and the renderer both call
// layout_page_into(), so marker handling must be identical with and without
// glyph collection and must never turn marker bytes into visible glyphs.
//
// Build:
//   g++ -std=c++17 -Wall -Wextra -Werror -Imain -Itests/stubs
//       tests/test_epub_layout.cpp main/text_layout.cpp
//       main/chapter_detector.cpp main/epub_marker.cpp tests/stubs/font_stub.cpp
//       -o /tmp/test_epub_layout && /tmp/test_epub_layout

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

#include "epub_marker.h"
#include "text_layout.h"

namespace {

constexpr reader::font::Glyph glyphs[] = {
    {0x20, 0, 0, 0, 0, 5, 0, 0},   {0x41, 0, 0, 0, 0, 6, 0, 0},
    {0x42, 0, 0, 0, 0, 6, 0, 0},   {0x43, 0, 0, 0, 0, 6, 0, 0},
    {0x4e00, 0, 0, 0, 0, 10, 0, 0}, {0x7b2c, 0, 0, 0, 0, 10, 0, 0},
    {0x4e8c, 0, 0, 0, 0, 10, 0, 0}, {0x7ae0, 0, 0, 0, 0, 10, 0, 0},
    {0x0c, 0, 0, 0, 0, 10, 0, 0},   {0x0e, 0, 0, 0, 0, 10, 0, 0},
    {0xfffd, 0, 0, 0, 0, 10, 0, 0},
};
constexpr reader::font::Font font{
    10, 12, 9, 3, sizeof(glyphs) / sizeof(glyphs[0]), 0, glyphs, nullptr};

constexpr int kWidth = 60;
constexpr int kHeight = 60;  // 5 lines of 12 px

reader::layout::Config config(bool collect, bool markers = true) {
  reader::layout::Config c;
  c.width = kWidth;
  c.height = kHeight;
  c.line_height = 12;
  c.tab_columns = 4;
  c.beginning_of_file = true;
  c.position_glyphs = false;
  c.break_before_chapter = true;  // must be ignored in markers mode
  c.collect_glyphs = collect;
  c.markers = markers;
  return c;
}

reader::layout::Page layout(std::string_view text, bool collect, bool markers = true) {
  reader::layout::Page page;
  reader::layout::layout_page_into(page, text, font, config(collect, markers));
  return page;
}

// Both layouts must agree on every boundary field, and the glyph version must
// never contain a marker byte as a glyph.
void check_modes(std::string_view text) {
  const auto with_glyphs = layout(text, true);
  const auto bounds_only = layout(text, false);
  assert(with_glyphs.consumed_bytes == bounds_only.consumed_bytes);
  assert(with_glyphs.line_count == bounds_only.line_count);
  assert(static_cast<int>(with_glyphs.lines.size()) == bounds_only.line_count);
  assert(with_glyphs.forced_break == bounds_only.forced_break);
  assert(with_glyphs.needs_more_input == bounds_only.needs_more_input);
  assert(with_glyphs.ended_at_chapter_break == bounds_only.ended_at_chapter_break);
  for (const auto& line : with_glyphs.lines) {
    for (const auto& glyph : line.glyphs) {
      assert(glyph.codepoint != static_cast<uint8_t>(reader::epub::kChapterMarker));
      assert(glyph.codepoint != static_cast<uint8_t>(reader::epub::kImageMarker));
    }
  }
}

}  // namespace

int main() {
  {
    // An invisible chapter marker at the top of a page does not occupy a line
    // and does not appear in the glyph stream.
    constexpr std::string_view text = "\f第一章\nAAA\n";
    check_modes(text);
    const auto page = layout(text, true);
    assert(page.line_count == 1);
    assert(page.lines.size() == 1);
    assert(page.lines[0].glyphs[0].codepoint == 'A');
    assert(!page.forced_break);
    assert(page.consumed_bytes == text.size());
  }
  {
    // A marker reached after the page has lines starts a new page instead of
    // sharing one with the previous chapter's tail.
    constexpr std::string_view text = "AAA\n\f第二章\nBBB\n";
    check_modes(text);
    const auto page = layout(text, true);
    assert(page.line_count == 1);
    assert(page.forced_break);
    assert(page.consumed_bytes == 4);  // "AAA\n"
    const auto next = layout(text.substr(page.consumed_bytes), true);
    assert(next.line_count == 1);
    assert(next.lines[0].glyphs[0].codepoint == 'B');
    assert(next.consumed_bytes == text.size() - page.consumed_bytes);
  }
  {
    // A full page naturally ends before the marker; the marker is left for the
    // next page and still produces no empty page.
    std::string text;
    for (int i = 0; i < 5; ++i) text += "AAA\n";
    text += "\f第二章\nBBB\n";
    check_modes(text);
    const auto first = layout(text, true);
    assert(first.line_count == 5);
    assert(!first.forced_break);
    assert(first.consumed_bytes == 20);
    const auto second = layout(std::string_view(text).substr(first.consumed_bytes), true);
    assert(second.line_count == 1);
    assert(second.lines[0].glyphs[0].codepoint == 'B');
  }
  {
    // An image marker alone makes a zero-line image page.
    constexpr std::string_view text = "\x0e" "5\nbody";
    check_modes(text);
    const auto page = layout(text, true);
    assert(page.line_count == 0);
    assert(page.lines.empty());
    assert(page.forced_break);
    assert(page.consumed_bytes == 3);  // marker byte, digit, newline
    uint32_t index = 0;
    assert(reader::epub::page_image_index(text.substr(0, page.consumed_bytes), index));
    assert(index == 5);
  }
  {
    // A chapter that begins with an illustration: chapter marker then image
    // marker, both consumed into the image page.
    constexpr std::string_view text = "\f第一章\n\x0e" "7\nbody";
    check_modes(text);
    const auto page = layout(text, true);
    assert(page.line_count == 0);
    assert(page.forced_break);
    assert(page.consumed_bytes == std::string_view("\f第一章\n\x0e" "7\n").size());
    uint32_t index = 0;
    assert(reader::epub::page_image_index(text.substr(0, page.consumed_bytes), index));
    assert(index == 7);
  }
  {
    // An image marker after text ends the text page; the image page comes next.
    constexpr std::string_view text = "AAA\n\x0e" "2\n";
    check_modes(text);
    const auto page = layout(text, true);
    assert(page.line_count == 1);
    assert(page.forced_break);
    assert(page.consumed_bytes == 4);
    const auto next = layout(text.substr(page.consumed_bytes), true);
    assert(next.line_count == 0);
    assert(next.forced_break);
    assert(next.consumed_bytes == std::string_view("\x0e" "2\n").size());
  }
  {
    // Incomplete marker at the start: ask for more input, consume nothing.
    constexpr std::string_view text = "\f第一章";
    check_modes(text);
    const auto page = layout(text, true);
    assert(page.needs_more_input);
    assert(!page.forced_break);
    assert(page.consumed_bytes == 0);
  }
  {
    // Incomplete marker after text: finish the current page first.
    constexpr std::string_view text = "AAA\n\f第二章";
    check_modes(text);
    const auto page = layout(text, true);
    assert(!page.needs_more_input);
    assert(page.forced_break);
    assert(page.consumed_bytes == 4);
  }
  {
    // An empty chapter (marker at end of input) is a complete empty page, not
    // a stall: the indexer must advance past it.
    constexpr std::string_view text = "\f第一章\n";
    check_modes(text);
    const auto page = layout(text, true);
    assert(page.line_count == 0);
    assert(page.forced_break);
    assert(page.consumed_bytes == text.size());
  }
  {
    // markers=false is the old TXT behaviour: control bytes are ordinary text
    // and the heuristic chapter detector still applies.
    constexpr std::string_view text = "\fX\n";
    const auto page = layout(text, true, false);
    assert(page.line_count == 1);
    assert(page.lines[0].glyphs[0].codepoint == 0x0c);
    assert(!page.forced_break);
  }
  {
    // REGRESSION: the renderer must lay a page out with the same marker mode the
    // paginator used, or it silently drops the last lines of the page.
    //
    // The indexer paginates the EPUB cache with markers=true, so a page span may
    // begin with invisible marker lines that cost no vertical space. The reader
    // then re-lays out exactly that span to draw it. If it does so with
    // markers=false, the marker bytes become visible glyphs, the page runs out
    // of lines earlier, and whatever no longer fits is never drawn: the page is
    // only ever asked for [offsets[N], offsets[N+1]) and nothing re-draws the
    // overflow. That is the "characters missing between page N and N+1" bug.
    //
    // A full page of 5 lines, each exactly as wide as the page, preceded by a
    // chapter marker.
    std::string text = "\f第一章\n";
    constexpr std::string_view kFullLine = "一丁七万三六\n";  // 6 glyphs = 60 px
    for (int line = 0; line < 5; ++line) text += kFullLine;
    check_modes(text);

    const auto indexed = layout(text, false, true);
    assert(indexed.line_count == 5);           // marker is invisible
    assert(indexed.consumed_bytes == text.size());

    const std::string_view span(text.data(), indexed.consumed_bytes);
    // Same marker mode as the paginator: the whole span is consumed, so every
    // byte of the page reaches the screen.
    const auto drawn_ok = layout(span, true, true);
    assert(drawn_ok.consumed_bytes == span.size());
    assert(drawn_ok.line_count == 5);

    // Wrong marker mode: the marker line eats one of the five lines, so the
    // last full line of real text no longer fits and is silently dropped.
    const auto drawn_bad = layout(span, true, false);
    assert(drawn_bad.consumed_bytes == span.size() - kFullLine.size());
    assert(drawn_bad.line_count == 5);
  }

  std::printf("PASS epub layout markers\n");
  return 0;
}
