#include "ui_renderer.h"

#include <algorithm>
#include <cstdio>
#include <string>
#include <string_view>

#include "config.h"
#include "display_settings.h"
#include "font_engine.h"
#include "reader_font.h"
#include "text_layout.h"

namespace reader::ui {
namespace {

// ── Pixel-level drawing ───────────────────────────────────────────

void pixel(Frame frame, int x, int y, bool black) {
  if (x < 0 || y < 0 || x >= frame.width || y >= frame.height) return;
  black = black != display::inverted();
  uint8_t& byte = frame.pixels[y * frame.stride + x / 8];
  const uint8_t mask = static_cast<uint8_t>(0x80 >> (x % 8));
  if (black) byte &= static_cast<uint8_t>(~mask);
  else byte |= mask;
}


void gray_pixel(GrayFrame frame, int x, int y, uint8_t gray) {
  if (x < 0 || y < 0 || x >= frame.width || y >= frame.height) return;
  gray &= 0x03; // decoder convention: 0=black, 3=white
  if (display::inverted()) gray = static_cast<uint8_t>(3 - gray);
  uint8_t& byte = frame.pixels[y * frame.stride + x / 4];
  const uint8_t shift = static_cast<uint8_t>(6 - 2 * (x % 4));
  byte = static_cast<uint8_t>((byte & ~(0x03 << shift)) | (gray << shift));
}

// ── Dash fallback for glyphs the font does not contain ────────────
//
// Books routinely use the box-drawing characters (U+2500 ─ etc.) or the
// various dash codepoints as a visual horizontal rule. Fonts generated for
// this reader often cover only U+2014, so those characters would otherwise
// render as nothing at all (a blank advance) and the reader would silently
// eat a visible line of text. When the font has no glyph for a dash-like
// codepoint we draw a solid rule ourselves instead.

bool is_dash_like(uint32_t cp) {
  switch (cp) {
    case 0x2500:  // ─ BOX DRAWINGS LIGHT HORIZONTAL
    case 0x2501:  // ━ BOX DRAWINGS HEAVY HORIZONTAL
    case 0x2504:  // ┄ BOX DRAWINGS LIGHT TRIPLE DASH HORIZONTAL
    case 0x2505:  // ┅ BOX DRAWINGS HEAVY TRIPLE DASH HORIZONTAL
    case 0x2508:  // ┈ BOX DRAWINGS LIGHT QUADRUPLE DASH HORIZONTAL
    case 0x2509:  // ┉ BOX DRAWINGS HEAVY QUADRUPLE DASH HORIZONTAL
    case 0x254C:  // ╌ BOX DRAWINGS LIGHT DOUBLE DASH HORIZONTAL
    case 0x254D:  // ╍ BOX DRAWINGS HEAVY DOUBLE DASH HORIZONTAL
    case 0x2014:  // — EM DASH
    case 0x2015:  // ― HORIZONTAL BAR
    case 0x2012:  // ‒ FIGURE DASH
    case 0x2013:  // – EN DASH
    case 0x2010:  // ‐ HYPHEN
    case 0x2011:  // ‑ NON-BREAKING HYPHEN
    case 0xFE58:  // ﹘ SMALL EM DASH
    case 0xFF0D:  // － FULLWIDTH HYPHEN-MINUS
    case 0x2E3A:  // ⸺ TWO-EM DASH
    case 0x2E3B:  // ⸻ THREE-EM DASH
      return true;
    default:
      return false;
  }
}

// Rule geometry, in pixels of the glyph's own coordinate space. The dash sits
// on the text baseline like the real glyph would, occupying most of the
// advance width and roughly one stroke of the pixel size.
struct DashRule {
  int left;
  int top;
  int width;
  int thickness;
};

// The solid box-drawing rules (U+2500/2501) are designed to join edge to edge
// into a continuous line when repeated. Everything else (text dashes, and the
// intentionally dashed box-drawing variants) keeps a small side bearing so it
// reads as a dash rather than a rule.
bool is_solid_box_rule(uint32_t cp) { return cp == 0x2500 || cp == 0x2501; }

DashRule dash_rule(const font::Font& font, int advance, bool join) {
  const int px = std::max<int>(font.pixel_size, 1);
  const int thickness = std::max(px / 12, 2);
  // Centre the rule vertically a little above the baseline, matching where
  // fonts place a dash.
  const int top = -(px * 3) / 10 - thickness / 2;
  if (join) return DashRule{0, top, std::max(advance, 1), thickness};
  const int inset = px / 16;
  const int width = std::max(advance - 2 * inset, 1);
  return DashRule{inset, top, width, thickness};
}

void draw_dash_1bpp(Frame frame, int x, int baseline, const font::Font& font,
                    int advance, bool inverted, bool join) {
  const DashRule rule = dash_rule(font, advance, join);
  for (int row = 0; row < rule.thickness; ++row) {
    for (int col = 0; col < rule.width; ++col) {
      pixel(frame, x + rule.left + col, baseline + rule.top + row, !inverted);
    }
  }
}

void draw_dash_gray4(GrayFrame frame, int x, int baseline, const font::Font& font,
                     int advance, bool join) {
  const DashRule rule = dash_rule(font, advance, join);
  for (int row = 0; row < rule.thickness; ++row) {
    for (int col = 0; col < rule.width; ++col) {
      gray_pixel(frame, x + rule.left + col, baseline + rule.top + row, 0);
    }
  }
}

int draw_glyph_gray4(GrayFrame frame, int x, int baseline, const font::Font& font,
                     uint32_t codepoint) {
  const font::Glyph* glyph = font::find(font, codepoint);
  if (glyph == nullptr) glyph = font::find(font, 0xfffd);
  if (glyph == nullptr) {
    if (is_dash_like(codepoint)) {
      draw_dash_gray4(frame, x, baseline, font, font.pixel_size, is_solid_box_rule(codepoint));
      return font.pixel_size;
    }
    return font.pixel_size;
  }
  const uint8_t* bitmap = font.bitmap + glyph->offset;
  const bool gray4_source = font::body_font_is_gray4();
  const int row_bytes = gray4_source ? (glyph->width + 3) / 4
                                     : (glyph->width + 7) / 8;
  const int top = baseline - glyph->bearing_y;
  const int left = x + glyph->bearing_x;
  for (int row = 0; row < glyph->height; ++row) {
    for (int col = 0; col < glyph->width; ++col) {
      const uint8_t coverage = gray4_source
          ? static_cast<uint8_t>((bitmap[row * row_bytes + col / 4] >>
                                  (6 - 2 * (col % 4))) & 0x03)
          : static_cast<uint8_t>((bitmap[row * row_bytes + col / 8] &
                                  (0x80 >> (col % 8))) != 0 ? 3 : 0);
      if (coverage != 0) gray_pixel(frame, left + col, top + row,
                                    static_cast<uint8_t>(3 - coverage));
    }
  }
  return std::max<int>(glyph->advance, 1);
}

void draw_solid_gray(GrayFrame frame, int x, int y, int width, int height,
                     uint8_t gray) {
  for (int yy = y; yy < y + height; ++yy)
    for (int xx = x; xx < x + width; ++xx) gray_pixel(frame, xx, yy, gray);
}

// ── UTF-8 decoder ─────────────────────────────────────────────────

bool next_utf8(std::string_view text, size_t& offset, uint32_t& codepoint) {
  if (offset >= text.size()) return false;
  const uint8_t first = static_cast<uint8_t>(text[offset++]);
  if (first < 0x80) { codepoint = first; return true; }
  int continuation = 0;
  if ((first & 0xe0) == 0xc0) { codepoint = first & 0x1f; continuation = 1; }
  else if ((first & 0xf0) == 0xe0) { codepoint = first & 0x0f; continuation = 2; }
  else if ((first & 0xf8) == 0xf0) { codepoint = first & 0x07; continuation = 3; }
  else { codepoint = 0xfffd; return true; }
  for (int i = 0; i < continuation; ++i) {
    if (offset >= text.size()) { codepoint = 0xfffd; return true; }
    const uint8_t byte = static_cast<uint8_t>(text[offset]);
    if ((byte & 0xc0) != 0x80) { codepoint = 0xfffd; return true; }
    ++offset;
    codepoint = (codepoint << 6) | (byte & 0x3f);
  }
  return true;
}


int draw_glyph_gray4_half(GrayFrame frame, int x, int baseline, const font::Font& font,
                          uint32_t codepoint) {
  const font::Glyph* glyph = font::find(font, codepoint);
  if (glyph == nullptr) glyph = font::find(font, 0xfffd);
  if (glyph == nullptr) {
    const int advance = std::max<int>(font.pixel_size / 2, 1);
    if (is_dash_like(codepoint)) draw_dash_gray4(frame, x, baseline, font, advance, is_solid_box_rule(codepoint));
    return advance;
  }
  const uint8_t* bitmap = font.bitmap + glyph->offset;
  const bool gray4_source = font::body_font_is_gray4();
  const int row_bytes = gray4_source ? (glyph->width + 3) / 4
                                     : (glyph->width + 7) / 8;
  const int top = baseline - glyph->bearing_y / 2;
  const int left = x + glyph->bearing_x / 2;
  for (int row = 0; row < glyph->height; row += 2) {
    for (int col = 0; col < glyph->width; col += 2) {
      uint8_t coverage = 0;
      for (int dy = 0; dy < 2; ++dy) for (int dx = 0; dx < 2; ++dx) {
        const int sy = row + dy, sx = col + dx;
        if (sy < glyph->height && sx < glyph->width) {
          const uint8_t sample = gray4_source
              ? static_cast<uint8_t>((bitmap[sy * row_bytes + sx / 4] >>
                                      (6 - 2 * (sx % 4))) & 0x03)
              : static_cast<uint8_t>((bitmap[sy * row_bytes + sx / 8] &
                                      (0x80 >> (sx % 8))) != 0 ? 3 : 0);
          coverage = std::max<uint8_t>(coverage, sample);
        }
      }
      if (coverage != 0) gray_pixel(frame, left + col / 2, top + row / 2,
                                    static_cast<uint8_t>(3 - coverage));
    }
  }
  return std::max<int>(glyph->advance / 2, 1);
}

void draw_utf8_gray4_half(GrayFrame frame, int x, int baseline, const font::Font& font,
                          std::string_view text) {
  size_t offset = 0; uint32_t codepoint = 0;
  while (next_utf8(text, offset, codepoint))
    x += draw_glyph_gray4_half(frame, x, baseline, font, codepoint);
}

// ── Glyph rendering (uses current font) ───────────────────────────

int draw_glyph(Frame frame, int x, int baseline, const font::Font& font, uint32_t codepoint, bool inverted) {
  const font::Glyph* glyph = font::find(font, codepoint);
  if (glyph == nullptr) glyph = font::find(font, 0xfffd);
  if (glyph == nullptr) {
    if (is_dash_like(codepoint)) draw_dash_1bpp(frame, x, baseline, font, font.pixel_size, inverted, is_solid_box_rule(codepoint));
    return font.pixel_size;
  }
  const uint8_t* bitmap = font.bitmap + glyph->offset;
  const bool gray4_source = font::body_font_is_gray4() &&
                            font.bitmap == font::body_font().bitmap;
  const int row_bytes = gray4_source ? (glyph->width + 3) / 4
                                     : (glyph->width + 7) / 8;
  const int top = baseline - glyph->bearing_y;
  const int left = x + glyph->bearing_x;
  for (int row = 0; row < glyph->height; ++row) {
    for (int col = 0; col < glyph->width; ++col) {
      const bool on = gray4_source
          ? (((bitmap[row * row_bytes + col / 4] >> (6 - 2 * (col % 4))) & 3) >= 2)
          : ((bitmap[row * row_bytes + col / 8] & (0x80 >> (col % 8))) != 0);
      if (on) pixel(frame, left + col, top + row, !inverted);
    }
  }
  return std::max<int>(glyph->advance, 1);
}

void draw_utf8(Frame frame, int x, int baseline, const font::Font& font, std::string_view text, bool inverted = false) {
  size_t offset = 0;
  uint32_t codepoint = 0;
  while (next_utf8(text, offset, codepoint)) x += draw_glyph(frame, x, baseline, font, codepoint, inverted);
}

int utf8_width(const font::Font& font, std::string_view text) {
  size_t offset = 0;
  uint32_t codepoint = 0;
  int width = 0;
  while (next_utf8(text, offset, codepoint)) {
    const font::Glyph* glyph = font::find(font, codepoint);
    if (glyph == nullptr) glyph = font::find(font, 0xfffd);
    width += glyph != nullptr ? std::max<int>(glyph->advance, 1) : font.pixel_size;
  }
  return width;
}

std::string fit_utf8(const font::Font& font, std::string_view text, int max_width) {
  if (utf8_width(font, text) <= max_width) return std::string(text);
  constexpr std::string_view suffix = "...";
  const int suffix_width = utf8_width(font, suffix);
  if (suffix_width >= max_width) return std::string(suffix);

  std::string result;
  size_t offset = 0;
  uint32_t codepoint = 0;
  while (offset < text.size()) {
    const size_t begin = offset;
    if (!next_utf8(text, offset, codepoint)) break;
    const std::string_view candidate(text.data(), offset);
    if (utf8_width(font, candidate) + suffix_width > max_width) break;
    result.assign(text.data(), offset);
    (void)begin;
  }
  result += suffix;
  return result;
}

void draw_utf8_centered(Frame frame, int baseline, const font::Font& font, std::string_view text) {
  draw_utf8(frame, std::max((frame.width - utf8_width(font, text)) / 2, 0), baseline, font, text);
}

int glyph_width(const font::Font& font, uint32_t codepoint) {
  const font::Glyph* glyph = font::find(font, codepoint);
  if (glyph == nullptr) glyph = font::find(font, 0xfffd);
  if (glyph == nullptr) return font.pixel_size;
  return std::max<int>(glyph->advance, 1);
}

// ── Half-scale glyph rendering (compact status text) ─────────────
// Downsample by 2x2 blocks: an output pixel is set if any source pixel
// in its block is set, so thin strokes survive at small sizes. Uses the
// body font data directly, so no extra font is embedded in flash.

int draw_glyph_half(Frame frame, int x, int baseline, const font::Font& font, uint32_t codepoint, bool inverted) {
  const font::Glyph* glyph = font::find(font, codepoint);
  if (glyph == nullptr) glyph = font::find(font, 0xfffd);
  if (glyph == nullptr) {
    const int advance = std::max<int>(font.pixel_size / 2, 1);
    if (is_dash_like(codepoint)) draw_dash_1bpp(frame, x, baseline, font, advance, inverted, is_solid_box_rule(codepoint));
    return advance;
  }
  const uint8_t* bitmap = font.bitmap + glyph->offset;
  const bool gray4_source = font::body_font_is_gray4() &&
                            font.bitmap == font::body_font().bitmap;
  const int row_bytes = gray4_source ? (glyph->width + 3) / 4
                                     : (glyph->width + 7) / 8;
  const int top = baseline - glyph->bearing_y / 2;
  const int left = x + glyph->bearing_x / 2;
  for (int row = 0; row < glyph->height; row += 2) {
    for (int col = 0; col < glyph->width; col += 2) {
      bool on = false;
      for (int dy = 0; dy < 2 && !on; ++dy) {
        const int sy = row + dy;
        if (sy >= glyph->height) break;
        for (int dx = 0; dx < 2; ++dx) {
          const int sx = col + dx;
          if (sx >= glyph->width) break;
          const bool source_on = gray4_source
              ? (((bitmap[sy * row_bytes + sx / 4] >> (6 - 2 * (sx % 4))) & 3) >= 2)
              : ((bitmap[sy * row_bytes + sx / 8] & (0x80 >> (sx % 8))) != 0);
          if (source_on) { on = true; break; }
        }
      }
      if (on) pixel(frame, left + col / 2, top + row / 2, !inverted);
    }
  }
  return std::max<int>(glyph->advance / 2, 1);
}

void draw_utf8_half(Frame frame, int x, int baseline, const font::Font& font, std::string_view text, bool inverted = false) {
  size_t offset = 0;
  uint32_t codepoint = 0;
  while (next_utf8(text, offset, codepoint)) x += draw_glyph_half(frame, x, baseline, font, codepoint, inverted);
}

int utf8_width_half(const font::Font& font, std::string_view text) {
  size_t offset = 0;
  uint32_t codepoint = 0;
  int width = 0;
  while (next_utf8(text, offset, codepoint)) {
    const font::Glyph* glyph = font::find(font, codepoint);
    if (glyph == nullptr) glyph = font::find(font, 0xfffd);
    width += glyph != nullptr ? std::max<int>(glyph->advance / 2, 1) : font.pixel_size / 2;
  }
  return width;
}

std::string format_bytes(uint64_t bytes) {
  char buf[32];
  if (bytes >= 1024ULL * 1024 * 1024) {
    snprintf(buf, sizeof(buf), "%.1f GB", bytes / (1024.0 * 1024 * 1024));
  } else if (bytes >= 1024ULL * 1024) {
    snprintf(buf, sizeof(buf), "%.1f MB", bytes / (1024.0 * 1024));
  } else if (bytes >= 1024ULL) {
    snprintf(buf, sizeof(buf), "%.1f KB", bytes / 1024.0);
  } else {
    snprintf(buf, sizeof(buf), "%llu B", static_cast<unsigned long long>(bytes));
  }
  return buf;
}

// Draw text, wrapping at the given pixel width. Returns the baseline after the
// last rendered line. Line height is the font's line_height.
int draw_utf8_wrapped(Frame frame, int x, int baseline, const font::Font& font, std::string_view text, int max_width) {
  const int line_step = font.line_height;
  int line_width = 0;
  size_t line_begin = 0;
  size_t offset = 0;
  while (offset < text.size()) {
    const size_t char_start = offset;
    uint32_t codepoint = 0;
    next_utf8(text, offset, codepoint);
    if (codepoint == '\n') {
      draw_utf8(frame, x, baseline, font, text.substr(line_begin, char_start - line_begin));
      baseline += line_step;
      line_begin = offset;
      line_width = 0;
      continue;
    }
    line_width += glyph_width(font, codepoint);
    if (line_width > max_width && line_begin < char_start) {
      draw_utf8(frame, x, baseline, font, text.substr(line_begin, char_start - line_begin));
      baseline += line_step;
      line_begin = char_start;
      line_width = glyph_width(font, codepoint);
    }
  }
  draw_utf8(frame, x, baseline, font, text.substr(line_begin));
  return baseline;
}

// Draw a full-width selectable list row. When selected, fills a black
// highlight band and renders the label inverted. Shared by the main menu and
// the settings screen so every list uses one visual language. text_reserve
// leaves room on the right for an inline value/preview drawn by the caller.
void draw_menu_row(Frame frame, const font::Font& font, int baseline,
                   std::string_view text, bool selected, int text_reserve = 0) {
  constexpr int kLeft = 12;
  constexpr int kRight = 468;
  constexpr int kTextX = 28;
  constexpr int kPadTop = 6;
  constexpr int kPadBottom = 6;
  if (selected) {
    const int top = baseline - static_cast<int>(font.ascender) - kPadTop;
    const int bottom = baseline + static_cast<int>(font.descender) + kPadBottom;
    for (int yy = top; yy < bottom; ++yy)
      for (int xx = kLeft; xx < kRight; ++xx) pixel(frame, xx, yy, true);
  }
  const int max_width = kRight - kTextX - 8 - text_reserve;
  draw_utf8(frame, kTextX, baseline, font, fit_utf8(font, text, max_width), selected);
}

}  // namespace

void clear(Frame frame, bool white) {
  const bool actual_white = display::inverted() ? !white : white;
  const uint8_t value = actual_white ? 0xff : 0x00;
  std::fill(frame.pixels, frame.pixels + frame.stride * frame.height, value);
}

// ── Legacy draw_text (kept for source compatibility, delegates to font) ──

void draw_text(Frame frame, int x, int y, std::string_view text, bool inverted) {
  const auto& font = font::body_font();
  draw_utf8(frame, x, y + font.ascender, font, text, inverted);
}

// ── Main menu ─────────────────────────────────────────────────────

reader_err_t render_main_menu(Frame frame, int selected_item) {
  if (frame.pixels == nullptr || frame.width != 480 || frame.height != 800 || frame.stride != 60) return READER_ERR_INVALID_ARG;
  const auto& font = font::body_font();
  clear(frame, true);

  // Title with an underline rule, matching the settings/browser headers.
  const int title_baseline = 40 + font.ascender;
  draw_utf8(frame, 24, title_baseline, font, "Rikka-READER");
  const int rule_y = title_baseline + static_cast<int>(font.descender) + 12;
  for (int x = 24; x < frame.width - 24; ++x) pixel(frame, x, rule_y, true);

  // 无休眠：本设备只有物理断电开关，菜单项与 MenuItem 枚举一一对应。
  constexpr std::string_view items[] = {"文件浏览器", "WiFi 文件管理", "蓝牙文件接收", "设置", "关于"};
  constexpr int kItems = 5;
  // Unified row metrics; large SD fonts get extra clearance.
  const int row_step = std::max<int>(font.line_height + 24, 72);
  const int first_row_y = rule_y + 36;
  for (int i = 0; i < kItems; ++i) {
    const int baseline = first_row_y + i * row_step + font.ascender;
    draw_menu_row(frame, font, baseline, items[i], i == selected_item);
  }

  return READER_OK;
}

// ── BLE receiver screen ───────────────────────────────────────────

reader_err_t render_ble_receiver(Frame frame, std::string_view device_name, bool client_connected) {
  if (frame.pixels == nullptr || frame.width != 480 || frame.height != 800 || frame.stride != 60) return READER_ERR_INVALID_ARG;
  const auto& font = font::body_font();
  clear(frame, true);
  draw_utf8(frame, 24, 56, font, "蓝牙文件接收");
  draw_utf8(frame, 24, 120, font, "设备: " + std::string(device_name));
  draw_utf8(frame, 24, 170, font, "传输: 图片 / 任意文件");
  draw_utf8(frame, 24, 220, font, "协议: RIKKA-INK BLE");
  draw_utf8(frame, 24, 320, font, client_connected ? "状态: 已连接" : "状态: 等待连接...");
  draw_utf8(frame, 24, 420, font, "长按确认返回主菜单");
  return READER_OK;
}

reader_err_t render_indexing_dialog(Frame frame) {
  if (frame.pixels == nullptr || frame.width != 480 || frame.height != 800 || frame.stride != 60) return READER_ERR_INVALID_ARG;
  const auto& font = font::body_font();
  clear(frame, true);
  constexpr std::string_view message = "索引建立中";
  const int text_width = utf8_width(font, message);
  const int text_height = font.pixel_size;
  constexpr int kPadX = 40;
  constexpr int kPadY = 28;
  const int box_x = std::max((frame.width - text_width) / 2 - kPadX, 0);
  const int box_y = std::max(frame.height / 2 - text_height / 2 - kPadY, 0);
  const int box_w = text_width + 2 * kPadX;
  const int box_h = text_height + 2 * kPadY;

  // Border (black)
  for (int x = box_x; x < box_x + box_w; ++x) {
    pixel(frame, x, box_y, true);
    pixel(frame, x, box_y + box_h - 1, true);
  }
  for (int y = box_y; y < box_y + box_h; ++y) {
    pixel(frame, box_x, y, true);
    pixel(frame, box_x + box_w - 1, y, true);
  }

  // Centered text
  const int baseline = box_y + kPadY + static_cast<int>(font.ascender);
  draw_utf8(frame, box_x + kPadX, baseline, font, message);
  return READER_OK;
}

// ── WiFi file manager ─────────────────────────────────────────────

reader_err_t render_wifi_file_mgr(Frame frame, std::string_view ssid, std::string_view password, std::string_view ip, bool client_connected, std::string_view status) {
  if (frame.pixels == nullptr || frame.width != 480 || frame.height != 800 || frame.stride != 60) return READER_ERR_INVALID_ARG;
  const auto& font = font::body_font();
  clear(frame, true);
  draw_utf8(frame, 24, 56, font, "WiFi 文件管理");
  draw_utf8(frame, 24, 120, font, "WiFi: " + std::string(ssid));
  draw_utf8(frame, 24, 170, font, "密码: " + std::string(password));
  draw_utf8(frame, 24, 220, font, "地址: http://" + std::string(ip));
  draw_utf8(frame, 24, 300, font, client_connected ? "状态: 已连接" : "状态: 等待连接...");
  if (!status.empty()) {
    /* 传输状态里有文件名，可能很长：用当前字体宽度裁成省略号。 */
    draw_utf8(frame, 24, 360, font,
              fit_utf8(font, status, frame.width - 48));
  }
  draw_utf8(frame, 24, 430, font, "手机浏览器打开上面的地址");
  draw_utf8(frame, 24, 480, font, "支持 .txt / .epub / .bmp");
  draw_utf8(frame, 24, 520, font, ".jpg / .jpeg 图片");
  draw_utf8(frame, 24, 560, font, "长按确认返回主菜单");
  return READER_OK;
}

// ── File browser ──────────────────────────────────────────────────

reader_err_t render_file_browser(Frame frame, const std::vector<std::string_view>& names, int selected_item) {
  if (frame.pixels == nullptr || frame.width != 480 || frame.height != 800 || frame.stride != 60) return READER_ERR_INVALID_ARG;
  const auto& font = font::body_font();
  clear(frame, true);

  constexpr int kHeaderBaseline = 56;
  // Rows start at x=28 and the highlight ends at x=468; keep an 8px gap so
  // the ellipsis never touches the band edge.
  constexpr int kTextX = 28;
  constexpr int kHighlightRight = 468;
  constexpr int kTextMaxWidth = kHighlightRight - kTextX - 8;
  constexpr int kHighlightPadding = 6;

  const int item_count = static_cast<int>(names.size());
  draw_utf8(frame, 24, kHeaderBaseline, font, "FILES");

  // A footer line at the very bottom shows how many entries the current folder
  // has, right-aligned so it reads as a counter rather than another row.
  constexpr int kFooterBottomMargin = 22;
  const int footer_baseline = frame.height - kFooterBottomMargin;
  const int footer_top = footer_baseline - font.ascender;
  const std::string count_text = "共 " + std::to_string(item_count) + " 项";
  const int count_x = std::max(24, frame.width - 24 - utf8_width(font, count_text));
  draw_utf8(frame, count_x, footer_baseline, font, count_text);

  // Lay the list out from the real font metrics and the panel height instead of
  // a fixed 8-row / 72px grid. The old constants left ~150px unused below the
  // last row, so only 8 entries were shown. One highlight band is
  // ascender+descender+2*padding tall; place bands a small gap apart and use
  // every row that fits between the header and the footer. This also adapts
  // when an SD font changes the metrics.
  const int row_extent = font.ascender + font.descender + 2 * kHighlightPadding;
  constexpr int kRowGap = 6;
  const int row_pitch = row_extent + kRowGap;
  const int content_top = kHeaderBaseline + font.descender + 16;  // top of first band
  const int content_bottom = footer_top - 10;                     // keep clear of the footer
  int rows = (content_bottom - content_top - row_extent) / row_pitch + 1;
  rows = std::max(rows, 1);

  const int selected = item_count == 0 ? 0 : std::clamp(selected_item, 0, item_count - 1);
  const int max_first = std::max(0, item_count - rows);
  const int first = std::clamp(selected - rows + 1, 0, max_first);
  const int visible = std::min(rows, item_count - first);
  for (int row = 0; row < visible; ++row) {
    const int item = first + row;
    const int baseline = content_top + font.ascender + kHighlightPadding + row * row_pitch;
    // Long names are measured with the current (possibly SD-loaded) font and
    // shortened with an ellipsis instead of running off the screen.
    const std::string label = fit_utf8(font, names[item], kTextMaxWidth);
    if (item == selected) {
      const int highlight_top = baseline - static_cast<int>(font.ascender) - kHighlightPadding;
      const int highlight_bottom = baseline + static_cast<int>(font.descender) + kHighlightPadding;
      for (int yy = highlight_top; yy < highlight_bottom; ++yy) {
        for (int xx = 12; xx < kHighlightRight; ++xx) pixel(frame, xx, yy, true);
      }
      draw_utf8(frame, kTextX, baseline, font, label, true);
    } else {
      draw_utf8(frame, kTextX, baseline, font, label);
    }
  }

  // When some entries do not fit, they are "folded" out of view. Draw a tiny
  // triangle to hint that more exist above / below: an up arrow above the first
  // row when the list is scrolled down, and a down arrow below the last row when
  // there is more after it.
  const auto draw_small_arrow = [&](int cx, int top_y, bool up) {
    constexpr int kArrowW = 9;
    constexpr int kArrowH = 5;
    for (int yy = 0; yy < kArrowH; ++yy) {
      const int half = std::max(1, up ? (kArrowW / 2) * (yy + 1) / kArrowH
                                      : (kArrowW / 2) * (kArrowH - yy) / kArrowH);
      for (int xx = cx - half; xx <= cx + half; ++xx) pixel(frame, xx, top_y + yy, true);
    }
  };
  const int list_center_x = frame.width / 2;
  if (first > 0) draw_small_arrow(list_center_x, content_top - 13, true);
  if (visible > 0 && first + visible < item_count) {
    const int last_band_bottom = content_top + (visible - 1) * row_pitch + row_extent;
    draw_small_arrow(list_center_x, last_band_bottom + 6, false);
  }
  return READER_OK;
}

// ── Reader page ───────────────────────────────────────────────────

reader_err_t render_reader_page(Frame frame, std::string_view path, std::string_view text, int page, int pages) {
  (void)path;
  if (frame.pixels == nullptr || frame.width != 480 || frame.height != 800 || frame.stride != 60) return READER_ERR_INVALID_ARG;
  const auto& body_font = font::body_font();
  clear(frame, true);

  layout::Config config;
  config.width = frame.width - LAYOUT_MARGIN_LEFT - LAYOUT_MARGIN_RIGHT;
  config.height = display::text_layout_height();
  config.line_height = body_font.line_height;
  config.tab_columns = 4;
  config.source_offset = 0;
  config.beginning_of_file = page == 0;
  const layout::Page laid_out = layout::layout_page(text, body_font, config);
  int baseline = LAYOUT_MARGIN_TOP + std::max<int>(body_font.ascender, 1);
  for (const auto& line : laid_out.lines) {
    for (const auto& glyph : line.glyphs) {
      draw_glyph(frame, LAYOUT_MARGIN_LEFT + glyph.x, baseline, body_font, glyph.codepoint, false);
    }
    baseline += body_font.line_height;
  }

  // ── Status bar (configurable): separator, page number, progress ─
  if (display::show_progress_bar()) {
    // Optional separator line above the page number.
    if (display::show_separator()) {
      const int separator_y = frame.height - LAYOUT_MARGIN_BOTTOM + 10;
      for (int x = 0; x < frame.width; ++x) pixel(frame, x, separator_y, true);
    }

    const int display_page = page + 1;  // 1-based
    char page_buf[32];
    snprintf(page_buf, sizeof(page_buf), "%d / %d", display_page, pages);
    // Page number at half scale (≈16 px).
    const int page_baseline = frame.height - LAYOUT_MARGIN_BOTTOM + 26;
    const int page_text_width = utf8_width_half(body_font, page_buf);
    draw_utf8_half(frame, std::max((frame.width - page_text_width) / 2, 0), page_baseline, body_font, page_buf);

    // Two rows of 8×8 dots showing the same progress (both rows are
    // identical). Together they form a visually prominent indicator.
    constexpr int kDotSize = 8;
    constexpr int kDotGap = 4;
    constexpr int kDotRows = 2;
    constexpr int kBottomPad = 2;
    // Fill the width: 40 dots × 12 px = 476 px, 2 px margin each side.
    const int kDotsPerRow = (frame.width + kDotGap) / (kDotSize + kDotGap);
    const int filled_count = pages > 0 ? (kDotsPerRow * display_page) / pages : 0;
    const int row_width = kDotsPerRow * (kDotSize + kDotGap) - kDotGap;
    const int start_x = (frame.width - row_width) / 2;
    const int rows_height = kDotRows * kDotSize + (kDotRows - 1) * kDotGap;
    const int first_row_y = frame.height - rows_height - kBottomPad;
    for (int row = 0; row < kDotRows; ++row) {
      const int row_y = first_row_y + row * (kDotSize + kDotGap);
      for (int col = 0; col < kDotsPerRow; ++col) {
        const bool filled = col < filled_count;
        const int dx = start_x + col * (kDotSize + kDotGap);
        for (int py = 0; py < kDotSize; ++py) {
          for (int px = 0; px < kDotSize; ++px) {
            pixel(frame, dx + px, row_y + py, filled);
          }
        }
      }
    }
  }

  return READER_OK;
}

reader_err_t render_reader_page_gray4(GrayFrame frame, std::string_view path,
                                    std::string_view text, int page, int pages) {
  (void)path;
  if (frame.pixels == nullptr || frame.width != 480 || frame.height != 800 ||
      frame.stride != 120) return READER_ERR_INVALID_ARG;
  const auto& layout_font = font::body_font();
  const auto& gray_font = font::gray4_body_font();
  std::fill(frame.pixels, frame.pixels + frame.stride * frame.height,
            display::inverted() ? 0x00 : 0xff);

  layout::Config config;
  config.width = frame.width - LAYOUT_MARGIN_LEFT - LAYOUT_MARGIN_RIGHT;
  config.height = display::text_layout_height();
  config.line_height = layout_font.line_height;
  config.tab_columns = 4;
  config.source_offset = 0;
  config.beginning_of_file = page == 0;
  const layout::Page laid_out = layout::layout_page(text, layout_font, config);
  int baseline = LAYOUT_MARGIN_TOP + std::max<int>(layout_font.ascender, 1);
  for (const auto& line : laid_out.lines) {
    for (const auto& glyph : line.glyphs) {
      draw_glyph_gray4(frame, LAYOUT_MARGIN_LEFT + glyph.x, baseline, gray_font,
                       glyph.codepoint);
    }
    baseline += layout_font.line_height;
  }

  // Keep status elements solid for maximum readability.
  if (display::show_progress_bar()) {
    if (display::show_separator()) {
      draw_solid_gray(frame, 0, frame.height - LAYOUT_MARGIN_BOTTOM + 10,
                      frame.width, 1, 0);
    }
    const int display_page = page + 1;
    char page_buf[32];
    snprintf(page_buf, sizeof(page_buf), "%d / %d", display_page, pages);
    int page_width = 0;
    for (size_t offset = 0; offset < std::string_view(page_buf).size();) {
      uint32_t cp = 0; next_utf8(page_buf, offset, cp);
      const font::Glyph* glyph = font::find(gray_font, cp);
      page_width += glyph != nullptr ? std::max<int>(glyph->advance / 2, 1)
                                     : gray_font.pixel_size / 2;
    }
    draw_utf8_gray4_half(frame, std::max((frame.width - page_width) / 2, 0),
                         frame.height - LAYOUT_MARGIN_BOTTOM + 26, gray_font, page_buf);

    constexpr int kDotSize = 8, kDotGap = 4, kDotRows = 2, kBottomPad = 2;
    const int dots = (frame.width + kDotGap) / (kDotSize + kDotGap);
    const int filled = pages > 0 ? (dots * display_page) / pages : 0;
    const int row_width = dots * (kDotSize + kDotGap) - kDotGap;
    const int start_x = (frame.width - row_width) / 2;
    const int first_y = frame.height - (kDotRows * kDotSize + (kDotRows - 1) * kDotGap) - kBottomPad;
    for (int row = 0; row < kDotRows; ++row)
      for (int col = 0; col < dots; ++col)
        if (col < filled) draw_solid_gray(frame, start_x + col * (kDotSize + kDotGap),
                                         first_y + row * (kDotSize + kDotGap),
                                         kDotSize, kDotSize, 0);
  }
  return READER_OK;
}

// ── About screen ──────────────────────────────────────────────────

reader_err_t render_about_screen(Frame frame, std::string_view version, uint64_t sd_total, uint64_t sd_free) {
  if (frame.pixels == nullptr || frame.width != 480 || frame.height != 800 || frame.stride != 60) return READER_ERR_INVALID_ARG;
  const auto& font = font::body_font();
  clear(frame, true);

  constexpr int kLeft = 24;
  const int max_width = frame.width - kLeft * 2;
  int baseline = 56;

  draw_utf8(frame, kLeft, baseline, font, "ABOUT");

  baseline += 80;
  draw_utf8(frame, kLeft, baseline, font, "READER");

  baseline += 44;
  baseline = draw_utf8_wrapped(frame, kLeft, baseline, font, "ESP32-S3 E-Ink 电子书阅读器", max_width);

  baseline += 48;
  baseline = draw_utf8_wrapped(frame, kLeft, baseline, font, "版本: " + std::string(version), max_width);

  baseline += 44;
  baseline = draw_utf8_wrapped(frame, kLeft, baseline, font, "编译: " __DATE__ " " __TIME__, max_width);

  baseline += 48;
  draw_utf8(frame, kLeft, baseline, font, "屏幕: 480x800 EPD");

  baseline += 44;
  if (sd_total > 0) {
    const uint64_t sd_used = sd_total - sd_free;
    draw_utf8(frame, kLeft, baseline, font, "存储: microSD");
    baseline += 44;
    draw_utf8(frame, kLeft, baseline, font, "  容量: " + format_bytes(sd_total));
    baseline += 44;
    draw_utf8(frame, kLeft, baseline, font, "  已用: " + format_bytes(sd_used));
  } else {
    draw_utf8(frame, kLeft, baseline, font, "存储: microSD (未插入)");
  }

  baseline += 48;
  draw_utf8(frame, kLeft, baseline, font, "支持格式: TXT (UTF-8/16), BMP (1/2/24-bit)");

  baseline += 44;
  draw_utf8(frame, kLeft, baseline, font, "WiFi 文件管理: 网页上传");

  baseline += 80;
  draw_utf8(frame, kLeft, baseline, font, "长按确认返回");
  return READER_OK;
}

// ── Jump menu ─────────────────────────────────────────────────────

reader_err_t render_jump_menu(Frame frame, const std::vector<std::string_view>& chapter_titles, int selected_item, int first_visible) {
  if (frame.pixels == nullptr || frame.width != 480 || frame.height != 800 || frame.stride != 60) return READER_ERR_INVALID_ARG;
  const auto& font = font::body_font();
  clear(frame, true);

  draw_utf8(frame, 24, 56, font, "章节跳转");

  if (chapter_titles.empty()) {
    draw_utf8(frame, 24, 180, font, "无章节信息");
    return READER_OK;
  }

  constexpr int kVisibleRows = 8;
  constexpr int kTitleMaxWidth = 440;  // x=28 through the 468px highlight edge.
  constexpr int kHighlightPaddingTop = 6;
  constexpr int kHighlightPaddingBottom = 6;
  const int item_count = static_cast<int>(chapter_titles.size());
  const int selected = std::clamp(selected_item, 0, item_count - 1);
  const int max_first = std::max(0, item_count - kVisibleRows);
  const int first = std::clamp(first_visible, 0, max_first);
  const int visible = std::min(kVisibleRows, item_count - first);

  for (int row = 0; row < visible; ++row) {
    const int item = first + row;
    const int y = 100 + row * 72;
    const int baseline = y + 30;
    const std::string title = fit_utf8(font, chapter_titles[item], kTitleMaxWidth);
    if (item == selected) {
      const int highlight_top = baseline - static_cast<int>(font.ascender) - kHighlightPaddingTop;
      const int highlight_bottom = baseline + static_cast<int>(font.descender) + kHighlightPaddingBottom;
      for (int yy = highlight_top; yy < highlight_bottom; ++yy) {
        for (int xx = 12; xx < 468; ++xx) pixel(frame, xx, yy, true);
      }
      draw_utf8(frame, 28, baseline, font, title, true);
    } else {
      draw_utf8(frame, 28, baseline, font, title);
    }
  }

  draw_utf8(frame, 24, 760, font, "确认跳转  长按返回");
  return READER_OK;
}

// ── Settings menu ─────────────────────────────────────────────────

reader_err_t render_settings_menu(Frame frame, int selected_item, font::Face current_face, uint8_t current_size,
                               bool inverted, bool show_progress_bar, bool show_separator,
                               bool reader_gray_antialias, bool image_gray16,
                               bool image_floyd_dither, float image_gamma) {
  if (frame.pixels == nullptr || frame.width != 480 || frame.height != 800 || frame.stride != 60) return READER_ERR_INVALID_ARG;
  const auto& font = font::body_font();
  (void)current_face;
  (void)current_size;
  clear(frame, true);

  // Title with underline rule.
  const int title_baseline = 40 + font.ascender;
  draw_utf8(frame, 24, title_baseline, font, "阅读设置");
  const int rule_y = title_baseline + static_cast<int>(font.descender) + 10;
  for (int x = 24; x < frame.width - 24; ++x) pixel(frame, x, rule_y, true);

  // Vertical budget: with a tall font (ascender 37) the back row's text ran
  // into the bottom hint line. Compress row and section spacing until the
  // content, including the selection band, clears the hint.
  const int hint_baseline = frame.height - static_cast<int>(font.descender) / 2 - 14;
  const int hint_top = hint_baseline - static_cast<int>(font.ascender) / 2 - 4;
  const int content_top = rule_y + 26;
  constexpr int kRows = 8;       // selectable rows before the back entry
  constexpr int kSections = 3;
  constexpr int kBackGap = 8;
  constexpr int kBandPad = 6;    // selection band padding past the baseline
  const int row_min = std::max<int>(font.line_height + 8, 48);
  const int section_min = static_cast<int>(font.ascender) / 2 +
                          static_cast<int>(font.descender) / 2 + 8;
  int row_step = std::max<int>(font.line_height + 18, 60);
  int section_step = std::max<int>(font.line_height / 2 + 8, 26);
  const auto content_bottom = [&](int rs, int ss) {
    return content_top + kSections * ss + kRows * rs + kBackGap +
           static_cast<int>(font.ascender) + static_cast<int>(font.descender) +
           kBandPad;
  };
  for (; row_step > row_min && content_bottom(row_step, section_step) > hint_top; --row_step) {}
  for (; section_step > section_min && content_bottom(row_step, section_step) > hint_top; --section_step) {}

  int y = content_top;

  // Small half-scale group heading; advances y past the heading.
  auto section = [&](std::string_view label) {
    const int base = y + font.ascender / 2;
    draw_utf8_half(frame, 24, base, font, label);
    y += section_step;
  };

  // One selectable row with an inline right-aligned value. Selection inverts
  // the whole band including the value.
  auto row = [&](int index, std::string_view label, std::string_view value) {
    const int baseline = y + font.ascender;
    const bool selected = (selected_item == index);
    const int value_w = utf8_width(font, value);
    draw_menu_row(frame, font, baseline, label, selected, value_w + 16);
    draw_utf8(frame, frame.width - 28 - value_w, baseline, font, value, selected);
    y += row_step;
  };

  section("阅读");
  row(0, "阅读字体", font::current_font_name());
  row(1, "灰度抗锯齿", reader_gray_antialias ? "开启" : "关闭");

  section("图片");
  row(2, "图片灰度", image_gray16 ? "16级" : "4级");
  row(3, "图片抖动", image_floyd_dither ? "弗洛伊德" : "阿特金森");
  char gamma_text[8];
  std::snprintf(gamma_text, sizeof(gamma_text), "%.1f", static_cast<double>(image_gamma));
  row(4, "伽马校正", gamma_text);

  section("显示");
  row(5, "黑白反色", inverted ? "开启" : "关闭");
  row(6, "进度条", show_progress_bar ? "开启" : "关闭");
  row(7, "分割线", show_separator ? "开启" : "关闭");

  // Back sits in its own band, no section heading.
  y += kBackGap;
  draw_menu_row(frame, font, y + font.ascender, "返回", selected_item == 8);

  // Bottom hint, half scale.
  draw_utf8_half(frame, 24, hint_baseline, font,
                 "上下键选择  确认键切换  长按确认返回");
  return READER_OK;
}

}  // namespace reader::ui