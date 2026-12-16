#include "text_layout.h"

#include <algorithm>
#include <cctype>

#include "chapter_detector.h"
#include "epub/epub_marker.h"

namespace reader::layout {
namespace {

struct Decoded {
  uint32_t codepoint;
  size_t begin;
  size_t end;
};

Decoded decode_one(std::string_view text, size_t offset) {
  const size_t begin = offset;
  const uint8_t first = static_cast<uint8_t>(text[offset++]);
  if (first < 0x80) return {first, begin, offset};

  uint32_t codepoint = 0;
  int continuation = 0;
  uint32_t minimum = 0;
  if ((first & 0xe0) == 0xc0) { codepoint = first & 0x1f; continuation = 1; minimum = 0x80; }
  else if ((first & 0xf0) == 0xe0) { codepoint = first & 0x0f; continuation = 2; minimum = 0x800; }
  else if ((first & 0xf8) == 0xf0) { codepoint = first & 0x07; continuation = 3; minimum = 0x10000; }
  else return {0xfffd, begin, offset};

  if (offset + continuation > text.size()) return {0xfffd, begin, text.size()};
  for (int i = 0; i < continuation; ++i) {
    const uint8_t byte = static_cast<uint8_t>(text[offset]);
    if ((byte & 0xc0) != 0x80) return {0xfffd, begin, offset};
    ++offset;
    codepoint = (codepoint << 6) | (byte & 0x3f);
  }
  if (codepoint < minimum || codepoint > 0x10ffff ||
      (codepoint >= 0xd800 && codepoint <= 0xdfff)) {
    return {0xfffd, begin, offset};
  }
  return {codepoint, begin, offset};
}

bool ascii_word(uint32_t codepoint) {
  return codepoint < 128 && (std::isalnum(static_cast<unsigned char>(codepoint)) ||
                            codepoint == '_' || codepoint == '-' || codepoint == '\'');
}

bool prohibited_line_start(uint32_t cp) {
  switch (cp) {
    case 0x3001: case 0x3002: case 0xff0c: case 0xff0e: case 0xff01:
    case 0xff1f: case 0xff1a: case 0xff1b: case 0xff09: case 0x3009:
    case 0x300b: case 0x300d: case 0x300f: case 0x3011: case 0x3015:
    case 0x3017: case 0x3019: case 0x301b: case 0x2019: case 0x201d:
      return true;
    default: return false;
  }
}

// Returns the end offset (exclusive, before any CR/LF) of the line starting at
// `begin`, or `begin` when the line is too long to be a chapter title. Only the
// first kChapterTitleMaxBytes bytes are inspected: is_chapter_title() rejects
// longer lines anyway, and this keeps the check O(1) per line.
constexpr size_t kChapterTitleMaxBytes = 4 * 40 + 8;

size_t title_line_end(std::string_view utf8, size_t begin) {
  const size_t limit = std::min(utf8.size(), begin + kChapterTitleMaxBytes);
  size_t pos = begin;
  while (pos < limit && utf8[pos] != '\r' && utf8[pos] != '\n') ++pos;
  // A line that is still going at the limit cannot be a title.
  if (pos == limit && limit < utf8.size() &&
      utf8[pos] != '\r' && utf8[pos] != '\n') return begin;
  return pos;
}

int glyph_advance(const font::Font& font, uint32_t cp, const Config& config) {
  if (cp <= 0xffff) {
    if (config.bmp_advances != nullptr) return std::max<int>(config.bmp_advances[cp], 1);
  } else if (config.extended_advances != nullptr) {
    // Binary search the sorted non-BMP table. Anything absent from the font
    // falls through to font::advance(), which returns the notdef advance and
    // is what the renderer computes for the same character.
    size_t low = 0, high = config.extended_count;
    while (low < high) {
      const size_t mid = low + (high - low) / 2;
      if (config.extended_advances[mid].codepoint < cp) low = mid + 1;
      else high = mid;
    }
    if (low < config.extended_count && config.extended_advances[low].codepoint == cp) {
      return std::max<int>(config.extended_advances[low].advance, 1);
    }
  }
  return std::max(font::advance(font, cp), 1);
}

void position_line(Line& line, int width, const font::Font& font, const Config& config) {
  int base_width = 0;
  for (const auto& glyph : line.glyphs) base_width += glyph_advance(font, glyph.codepoint, config);
  const int gaps = static_cast<int>(line.glyphs.size()) - 1;
  const int remaining = line.wrapped && gaps > 0 ? std::max(width - base_width, 0) : 0;
  const int extra = gaps > 0 ? remaining / gaps : 0;
  const int remainder = gaps > 0 ? remaining % gaps : 0;
  int x = 0;
  for (size_t i = 0; i < line.glyphs.size(); ++i) {
    line.glyphs[i].x = x;
    x += glyph_advance(font, line.glyphs[i].codepoint, config);
    if (i + 1 < line.glyphs.size()) x += extra + (static_cast<int>(i) < remainder ? 1 : 0);
  }
}

}  // namespace

bool is_chapter_title_line(std::string_view utf8, size_t offset) {
  if (offset >= utf8.size()) return false;
  const size_t end = title_line_end(utf8, offset);
  if (end == offset) return false;
  return text::is_chapter_title(utf8.substr(offset, end - offset));
}

Page layout_page(std::string_view utf8, const font::Font& font, Config config) {
  Page page;
  layout_page_into(page, utf8, font, config);
  return page;
}

void layout_page_into(Page& page, std::string_view utf8, const font::Font& font, Config config) {
  // Reuse the caller's storage. The indexer lays out one page per source block
  // and the glyph vectors are tiny (a few hundred bytes each), so under
  // CONFIG_SPIRAM_MALLOC_ALWAYSINTERNAL they are served from internal RAM.
  // Allocating and freeing ~23 of them per page ground the internal heap into
  // fragments until an allocation failed even with the PSRAM almost empty.
  // Keeping the vectors alive across pages lets their capacity be reused, and
  // every line keeps its capacity because clear() does not shrink it.
  const bool collect = config.collect_glyphs;
  std::vector<Line> recycled;
  if (collect) recycled = std::move(page.lines);
  page.lines.clear();
  page.consumed_bytes = 0;
  page.line_count = 0;
  page.ended_at_chapter_break = false;
  page.forced_break = false;
  page.needs_more_input = false;
  size_t reused = 0;

  if (config.width <= 0 || config.height <= 0 || config.line_height <= 0) return;
  const int max_lines = config.height / config.line_height;
  if (max_lines <= 0) return;

  size_t cursor = 0;
  if (config.beginning_of_file && utf8.size() >= 3 &&
      static_cast<uint8_t>(utf8[0]) == 0xef && static_cast<uint8_t>(utf8[1]) == 0xbb &&
      static_cast<uint8_t>(utf8[2]) == 0xbf) cursor = 3;

  int lines = 0;
  bool at_line_start = true;
  bool consumed_chapter_marker = false;
  // Whether the page holds anything the reader can see. A line made only of
  // spaces (a blank line between paragraphs) does not count: see the chapter
  // title check below.
  bool has_visible_text = false;
  // 上一行如果是章节标题，记下它在 utf8 里的起点。用来识别"同一章把标题又
  // 抄一遍当正文段落开头"的那一行（见下面的 is_duplicate_title 检查）。
  size_t previous_title_start = std::string_view::npos;
  while (cursor < utf8.size() && lines < max_lines) {
    // EPUB cache markers. They are only recognised at a line start; the cache
    // writer always puts them there, and mid-line control bytes stay text.
    if (config.markers && at_line_start &&
        (utf8[cursor] == epub::kChapterMarker ||
         utf8[cursor] == epub::kImageMarker)) {
      const epub::Marker marker = epub::scan_marker_line(utf8, cursor);
      if (marker.kind == epub::MarkerKind::Incomplete) {
        if (lines == 0) {
          // The marker line straddles the end of the current input block.
          // Nothing can be decided yet; ask the indexer for more input.
          page.needs_more_input = true;
          page.consumed_bytes = 0;
          page.line_count = 0;
          return;
        }
        page.forced_break = true;
        break;
      }
      if (marker.kind == epub::MarkerKind::Chapter) {
        if (lines > 0) {
          // Keep the chapter marker (and everything after it) for the next
          // page, so the chapter starts at the top of a page.
          page.forced_break = true;
          break;
        }
        // Invisible at page start: it only delimits the chapter. Keep laying
        // out so the visible <h1> from the XHTML body is not duplicated.
        cursor = marker.end;
        consumed_chapter_marker = true;
        continue;
      }
      if (marker.kind == epub::MarkerKind::Image) {
        if (lines > 0) {
          page.forced_break = true;
          break;
        }
        page.consumed_bytes = marker.end;
        page.line_count = 0;
        page.forced_break = true;
        return;
      }
      // Malformed marker line: treat it as ordinary text so content is not
      // silently lost.
    }

    // Keep chapter titles at the top of a page: if a title starts after the
    // first line, hand the whole line to the next page instead of splitting it
    // or leaving the current page with a ragged tail. This is what makes
    // chapter pages full.
    // EPUB chapters are explicit markers, so the heuristic stays off there.
    //
    // has_visible_text, not lines > 0: a book that leaves a blank line before
    // the title (most TXT conversions do) put that one blank line on the page
    // and then broke for the title, so the page held nothing but a newline and
    // drew as a blank page -- one before every chapter that followed a blank
    // line. Breaking is only worthwhile when the page would otherwise keep
    // text the reader can see.
    // Whether this line starts a chapter. Computed even on the first line of a
    // page (where no break is needed) because the NEXT line has to know whether
    // it merely repeats this title as body text.
    const bool starts_chapter_title =
        !config.markers && config.break_before_chapter && is_chapter_title_line(utf8, cursor);
    // 有的书在同一章里把标题又抄一遍当作正文段落的开头：
    //   第10章 生命倒计时
    //   　　第10章 生命倒计时　　“都手牵手，跟着我，别走散……”
    // 第二行是正文。把它当成新章节，标题那一页就只剩一行字，读起来是一张几乎
    // 空白的页（实测《神秘复苏》第 10 章）。
    bool repeats_previous_title = false;
    if (starts_chapter_title && has_visible_text) {
      const std::string_view previous_title =
          previous_title_start == std::string_view::npos
              ? std::string_view()
              : utf8.substr(previous_title_start,
                            title_line_end(utf8, previous_title_start) - previous_title_start);
      const std::string_view this_line =
          utf8.substr(cursor, title_line_end(utf8, cursor) - cursor);
      repeats_previous_title = text::is_duplicate_title(previous_title, this_line);
      if (!repeats_previous_title) {
        // This page is finished, not truncated: the caller must advance to the
        // title instead of buffering more input and retrying the same page.
        page.ended_at_chapter_break = true;
        break;
      }
    }

    // Take a line from the previous page instead of constructing a fresh one,
    // so its glyph vector keeps its capacity and is not reallocated here.
    Line line;
    if (collect) {
      if (reused < recycled.size()) {
        line = std::move(recycled[reused++]);
        line.glyphs.clear();
      } else {
        line.glyphs.reserve(static_cast<size_t>(
            std::max(config.width / std::max<int>(font.pixel_size, 1) + 4, 16)));
      }
    }
    const size_t line_start = cursor;
    line.source_begin = config.source_offset + cursor;
    line.source_end = 0;
    line.wrapped = false;
    int width = 0;
    // Tracked separately from line.glyphs so the boundary computation does not
    // depend on whether glyphs are being recorded.
    size_t count = 0;
    size_t last_break_cursor = cursor;
    size_t last_break_count = 0;
    size_t previous_offset = 0;
    bool ended_with_newline = false;
    // Set when this line holds a character the reader can actually see, so a
    // page made of nothing but blank/indented lines is still a blank page.
    bool line_has_visible = false;

    while (cursor < utf8.size()) {
      const Decoded decoded = decode_one(utf8, cursor);
      if (decoded.codepoint == '\r' || decoded.codepoint == '\n') {
        cursor = decoded.end;
        if (decoded.codepoint == '\r' && cursor < utf8.size() && utf8[cursor] == '\n') ++cursor;
        line.source_end = config.source_offset + cursor;
        ended_with_newline = true;
        break;
      }

      if (decoded.codepoint == '\t') {
        const int space = glyph_advance(font, ' ', config);
        const int column = space > 0 ? width / space : 0;
        const int spaces = config.tab_columns - (column % config.tab_columns);
        bool fits = true;
        for (int i = 0; i < spaces; ++i) {
          if (count != 0 && width + space > config.width) { fits = false; break; }
          if (collect) {
            line.glyphs.push_back({' ', config.source_offset + decoded.begin, 0});
          }
          ++count;
          previous_offset = config.source_offset + decoded.begin;
          width += space;
        }
        if (!fits) {
          line.wrapped = true;
          line.source_end = config.source_offset + decoded.begin;
          break;
        }
        cursor = decoded.end;
        last_break_cursor = cursor;
        last_break_count = count;
        continue;
      }

      const int advance = glyph_advance(font, decoded.codepoint, config);
      if (count != 0 && width + advance > config.width) {
        if (ascii_word(decoded.codepoint) && last_break_cursor > line_start) {
          cursor = last_break_cursor;
          if (collect) line.glyphs.resize(last_break_count);
          count = last_break_count;
        } else if (prohibited_line_start(decoded.codepoint) && count > 1) {
          if (collect) line.glyphs.pop_back();
          --count;
          cursor = previous_offset - config.source_offset;
        }
        line.wrapped = true;
        line.source_end = config.source_offset + cursor;
        break;
      }

      if (collect) {
        line.glyphs.push_back({decoded.codepoint, config.source_offset + decoded.begin, 0});
      }
      previous_offset = config.source_offset + decoded.begin;
      ++count;
      width += advance;
      cursor = decoded.end;
      if (decoded.codepoint != ' ') line_has_visible = true;
      if (decoded.codepoint == ' ') {
        last_break_cursor = cursor;
        last_break_count = count;
      }
    }

    if (line.source_end == 0) line.source_end = config.source_offset + cursor;
    if (count == 0 && line.source_end == line.source_begin && cursor < utf8.size()) {
      const Decoded decoded = decode_one(utf8, cursor);
      if (collect) {
        line.glyphs.push_back({decoded.codepoint, config.source_offset + decoded.begin, 0});
      }
      cursor = decoded.end;
      line.source_end = config.source_offset + cursor;
      line.wrapped = true;
    }
    if (collect) {
      if (config.position_glyphs) position_line(line, config.width, font, config);
      page.lines.push_back(std::move(line));
    }
    ++lines;
    at_line_start = ended_with_newline;
    if (line_has_visible) has_visible_text = true;
    previous_title_start =
        starts_chapter_title && !repeats_previous_title ? line_start : std::string_view::npos;
  }

  // A page that held only invisible chapter markers (an empty chapter, or a
  // chapter marker at the very end of a block) still counts as complete. The
  // image case returned above.
  if (lines == 0 && consumed_chapter_marker) page.forced_break = true;

  page.consumed_bytes = cursor;
  page.line_count = lines;
}

}  // namespace reader::layout
