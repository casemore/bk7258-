#include <cassert>
#include <cstdint>
#include <string_view>

#include "text_layout.h"
#include "chapter_detector.h"

namespace {

constexpr reader::font::Glyph glyphs[] = {
    {0x20, 0, 0, 0, 0, 5, 0, 0},
    {0x41, 0, 0, 0, 0, 6, 0, 0},
    {0x42, 0, 0, 0, 0, 6, 0, 0},
    {0x43, 0, 0, 0, 0, 6, 0, 0},
    {0x4e00, 0, 0, 0, 0, 10, 0, 0},
    {0x4e01, 0, 0, 0, 0, 10, 0, 0},
    {0x4e03, 0, 0, 0, 0, 10, 0, 0},
    {0x4e09, 0, 0, 0, 0, 10, 0, 0},
    {0x4e8c, 0, 0, 0, 0, 10, 0, 0},
    {0x56db, 0, 0, 0, 0, 10, 0, 0},
    {0x4e94, 0, 0, 0, 0, 10, 0, 0},
    {0xfffd, 0, 0, 0, 0, 10, 0, 0},
};

constexpr reader::font::Font font{
    10, 12, 9, 3, sizeof(glyphs) / sizeof(glyphs[0]), 0, glyphs, nullptr};

reader::layout::Config config(int width, int height) {
  return {width, height, 12, 4, 0, true};
}

}  // namespace

int main() {
  {
    // Five three-byte CJK characters at two characters per line. A two-line
    // page consumes exactly four characters, preserving the UTF-8 boundary.
    constexpr std::string_view text = "一二三四五";
    const auto page = reader::layout::layout_page(text, font, config(20, 24));
    assert(page.lines.size() == 2);
    assert(page.consumed_bytes == 12);
    assert(page.lines[0].glyphs.size() == 2);
    assert(page.lines[1].glyphs.size() == 2);
  }
  {
    // Explicit CRLF is consumed as one line ending and never appears as a
    // glyph. Source offsets still count both original bytes.
    constexpr std::string_view text = "A\r\nB";
    const auto page = reader::layout::layout_page(text, font, config(20, 12));
    assert(page.lines.size() == 1);
    assert(page.lines[0].glyphs.size() == 1);
    assert(page.lines[0].glyphs[0].codepoint == 'A');
    assert(page.consumed_bytes == 3);
  }
  {
    // A wrapped line distributes spare pixels from left to right. 3 glyphs
    // are 18 px wide in a 20 px line, producing x positions 0, 7, 14.
    constexpr std::string_view text = "ABCA";
    const auto page = reader::layout::layout_page(text, font, config(20, 12));
    assert(page.lines[0].wrapped);
    assert(page.lines[0].glyphs.size() == 3);
    assert(page.lines[0].glyphs[0].x == 0);
    assert(page.lines[0].glyphs[1].x == 7);
    assert(page.lines[0].glyphs[2].x == 14);
    assert(page.consumed_bytes == 3);
  }
  {
    // A chapter title may only sit on the first line of a page: reaching one
    // after any other line ends the page right before the title, so the whole
    // title moves to the next page instead of being split or leaving a
    // half-empty page behind.
    constexpr std::string_view text = "A\nB\n第二章 一\nC\n";
    auto cfg = config(20, 24);  // 2 lines per page
    cfg.break_before_chapter = true;
    const auto page = reader::layout::layout_page(text, font, cfg);
    assert(page.lines.size() == 2);          // A and B only
    assert(page.lines[0].glyphs[0].codepoint == 'A');
    assert(page.lines[1].glyphs[0].codepoint == 'B');
    // The next page starts exactly at the title.
    assert(page.consumed_bytes == 4);
    assert(reader::layout::is_chapter_title_line(text, page.consumed_bytes));

    const auto next = reader::layout::layout_page(text.substr(page.consumed_bytes), font, cfg);
    assert(next.lines.size() == 2);
    // The title starts on line 0 (it wraps here because the test page is only
    // 20 px wide, but it is never pushed below another line).
    assert(next.lines[0].glyphs[0].codepoint == 0x7b2c);  // 第
    assert(next.lines[1].glyphs[0].codepoint == 0x7ae0 ||
           next.lines[1].glyphs[0].codepoint == 0x4e8c ||
           next.lines[1].glyphs[0].codepoint == ' ');
  }
  {
    // A title that already starts a page is laid out normally and does not
    // produce an empty page.
    constexpr std::string_view text = "第二章 一\nA\nB\n";
    auto cfg = config(20, 24);
    cfg.break_before_chapter = true;
    const auto page = reader::layout::layout_page(text, font, cfg);
    assert(!page.lines.empty());
    // First line belongs to the title, so no empty page was created before it.
    assert(page.lines[0].glyphs[0].codepoint == 0x7b2c);  // 第
    assert(page.consumed_bytes > 0);
  }
  {
    // 同一章把标题又抄一遍当正文段落开头（《神秘复苏》第 10 章就是这样）：
    //   第二章 一二
    //   　　第二章 一二　　“三四五。”
    // 第二行是正文。以前它也是"章节标题"，于是第一页排完标题就换页，留下
    // 一张几乎空白的页。现在这一行与原标题相同时按正文继续排。
    constexpr std::string_view text =
        "第二章 一二\n"
        "　　第二章 一二　　“三四五。”\n";
    auto cfg = config(200, 36);
    cfg.break_before_chapter = true;
    const auto page = reader::layout::layout_page(text, font, cfg);
    assert(page.lines.size() == 2);
    assert(!page.ended_at_chapter_break);
    assert(page.consumed_bytes == text.size());

    // 真正的新章节仍然整页换页，不受上面那条影响。
    constexpr std::string_view chapters =
        "第二章 一二\n"
        "三四五。\n"
        "第三章 一二\n";
    const auto first = reader::layout::layout_page(chapters, font, cfg);
    assert(first.lines.size() == 2);
    assert(first.ended_at_chapter_break);
    assert(first.consumed_bytes == std::string_view("第二章 一二\n三四五。\n").size());
  }
  {
    // Without the flag (how the renderer lays out an already indexed page) the
    // title is placed wherever it falls, so rendering never drops content.
    constexpr std::string_view text = "A\nB\n第二章 一\nC\n";
    const auto page = reader::layout::layout_page(text, font, config(20, 24));
    assert(page.lines.size() == 2);
    assert(page.lines[0].glyphs[0].codepoint == 'A');
    assert(page.lines[1].glyphs[0].codepoint == 'B');
    assert(page.consumed_bytes == 4);
  }
  {
    // Long lines are never mistaken for titles, and title detection needs a
    // real line start.
    constexpr std::string_view text = "第二章 一\n";
    assert(reader::layout::is_chapter_title_line(text, 0));
    assert(!reader::layout::is_chapter_title_line(text, 3));
  }
  {
    // The indexer runs with collect_glyphs disabled to avoid recording glyphs
    // it never uses. That must not move a single page boundary: the two modes
    // have to walk the book identically, or indexed pages and rendered pages
    // disagree and text shifts.
    constexpr std::string_view text =
        "一二三四五\n"
        "A BC DEFG\n"
        "第二章 一\n"
        "一二三四五六\n"
        "\t缩进一二三\n"
        "一二三，四五六。\n";
    // Realistic widths: at these sizes every line can always place at least one
    // glyph, so the page always advances. (With a very narrow line a leading tab
    // that does not fit can produce a zero-length page; the indexer rejects
    // that as "layout made no progress" instead of looping.)
    for (int width : {60, 90, 140}) {
      for (bool break_before_chapter : {false, true}) {
        reader::layout::Page with_glyphs;
        reader::layout::Page bounds_only;
        size_t cursor = 0;
        while (cursor < text.size()) {
          reader::layout::Config cfg{width, 24, 12, 4, cursor, cursor == 0};
          cfg.break_before_chapter = break_before_chapter;
          cfg.collect_glyphs = true;
          reader::layout::layout_page_into(with_glyphs, text.substr(cursor), font, cfg);

          reader::layout::Config bounds_cfg = cfg;
          bounds_cfg.collect_glyphs = false;
          reader::layout::layout_page_into(bounds_only, text.substr(cursor), font, bounds_cfg);

          assert(with_glyphs.consumed_bytes == bounds_only.consumed_bytes);
          assert(with_glyphs.ended_at_chapter_break == bounds_only.ended_at_chapter_break);
          assert(bounds_only.lines.empty());  // nothing recorded
          assert(bounds_only.consumed_bytes > 0);
          cursor += with_glyphs.consumed_bytes;
        }
      }
    }
  }
  {
    // Characters above U+FFFF cannot be indexed by the 64 KiB per-codepoint
    // table, so the indexer keeps their advances in a small sorted table before
    // it releases the font. Paginating through that table must agree with
    // paginating against the real font, otherwise the index and the renderer
    // break lines at different places and text shifts.
    constexpr reader::font::Glyph wide_glyphs[] = {
        {0xfffd, 0, 0, 0, 0, 34, 0, 0},
        {0x20000, 0, 0, 0, 0, 10, 0, 0},  // narrow, unlike the fallback
    };
    const reader::font::Font real{
        34, 44, 34, -10, sizeof(wide_glyphs) / sizeof(wide_glyphs[0]), 0,
        wide_glyphs, nullptr};
    const reader::font::Glyph fallback = wide_glyphs[0];
    const reader::font::Font stub{34, 44, 34, -10, 1, 0, &fallback, nullptr};

    const reader::layout::ExtendedAdvance extended[] = {{0x20000, 10}};
    constexpr std::string_view text =
        "\xF0\xA0\x80\x80\xF0\xA0\x80\x80\xF0\xA0\x80\x80";  // 3x U+20000

    auto paginate = [&](const reader::font::Font& font,
                        const reader::layout::ExtendedAdvance* table,
                        size_t count) {
      reader::layout::Page page;
      size_t cursor = 0;
      size_t pages = 0;
      while (cursor < text.size()) {
        reader::layout::Config cfg;
        cfg.width = 20;  // fits two 10 px glyphs, only one 34 px glyph
        cfg.height = 44;
        cfg.line_height = 44;
        cfg.tab_columns = 4;
        cfg.source_offset = cursor;
        cfg.beginning_of_file = cursor == 0;
        cfg.extended_advances = table;
        cfg.extended_count = count;
        cfg.position_glyphs = false;
        cfg.collect_glyphs = false;
        reader::layout::layout_page_into(page, text.substr(cursor), font, cfg);
        assert(page.consumed_bytes > 0);
        cursor += page.consumed_bytes;
        ++pages;
      }
      return pages;
    };

    // Real width 10 px: two per line. Without the table the fallback 34 px is
    // used and only one fits per line, so the page counts differ.
    assert(paginate(real, nullptr, 0) == paginate(stub, extended, 1));
    assert(paginate(real, nullptr, 0) != paginate(stub, nullptr, 0));
  }
  return 0;
}
