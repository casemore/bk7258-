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
#include "touch/hit_test.h"
#include "ui_gfx.h"
#include "ui_icons.h"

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

// ── UI 文字灰阶叠加层 ────────────────────────────────────────────
//
// 只有文字绘制函数（draw_glyph / draw_glyph_half / draw_dash_1bpp）会写它。
// 圆角框、分隔线、图标、进度点都是纯黑白，留在 1bpp 的 Frame 里不动 ——
// 这样它们不会带上灰阶。

GrayFrame* g_ui_gray_target = nullptr;

// 把一个 2bpp coverage（0=无墨 .. 3=全墨）写进 UI 灰阶层。
// 编码与阅读页一致：gray = 3 - coverage（0=黑 3=白）。
void ui_gray_coverage(int x, int y, uint8_t coverage) {
  if (g_ui_gray_target == nullptr) return;
  gray_pixel(*g_ui_gray_target, x, y, static_cast<uint8_t>(3 - coverage));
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
      // 破折号是实心规则线，没有灰阶：灰阶层标成全黑，和 1bpp 层一致。
      ui_gray_coverage(x + rule.left + col, baseline + rule.top + row, 3);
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
      // coverage 原样写进 2bpp 帧：驱动层 textaa_build_inputs() 会把 1/2 两个
      // 中间灰合并成 TextAA 的那一个灰。这里不再做二次量化 —— 二次量化会
      // 破坏字形（4 级字库的深浅两级压成一级后笔画粗细不均）。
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
  // 只有当前正文字体是 2bpp 时才有灰阶可写。内置 1bpp 字库（或 UI 用别的
  // 字体时）强行量化只会得到 0/3 两级，等于白写一遍。
  const bool gray4_source = font::body_font_is_gray4() &&
                            font.bitmap == font::body_font().bitmap;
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
      // 1bpp 层：阈值化（>= 2 算黑），保持图形层现有行为。
      if (coverage >= 2) pixel(frame, left + col, top + row, !inverted);
      // 2bpp 层：保留完整灰阶。上屏时灰阶层有内容的像素以它为准，
      // 所以这里连 coverage 1 的浅灰也要写 —— 只写 >= 2 等于丢掉抗锯齿。
      if (coverage != 0) ui_gray_coverage(left + col, top + row, coverage);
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

// glyph_width() 曾在这里：单个码点的推进宽度。它只被 draw_utf8_wrapped()
// 用，后者已删除（见下方说明），所以一并移除；需要宽度时用 utf8_width()。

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
      if (coverage >= 2) pixel(frame, left + col / 2, top + row / 2, !inverted);
      if (coverage != 0) ui_gray_coverage(left + col / 2, top + row / 2, coverage);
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

// draw_utf8_wrapped() 曾在这里：按给定像素宽度折行绘制文本，返回最后一行的
// 基线。关于页改造后不再需要折行（版本/编译信息改用 draw_label_value_row()
// 的单行截断），现在无人调用；留在匿名命名空间里会在 -Werror 下触发
// -Wunused-function。

// draw_menu_row() 曾在这里：给"标签 + 右侧值"的一行画标签，并用 text_reserve
// 为右侧值预留宽度。它在设置页改造后被 row() 取代——row() 把标签和值都按
// 可用宽度 fit_utf8() 截断，而 draw_menu_row 只截标签，值超长时两者会重叠
// （SD 字体文件名可以任意长）。现在无人调用；留在匿名命名空间里会在
// -Werror 下触发 -Wunused-function。

// 画一行"左标签 + 右值"。两侧都按可用宽度 fit_utf8() 截断，任何长度组合都
// 不会重叠：标签最多占一半，值拿剩余部分，中间恒留 kLabelValueGap。
//
// 标签优先满足、值拿剩余（而不是固定对半）：设置页和关于页的标签都很短
// （2~4 个汉字），这样值能拿到远多于一半的宽度，长值不至于过早被截断。
constexpr int kLabelValueGap = 12;
void draw_label_value_row(Frame frame, const font::Font& font, int baseline,
                          int text_left, int text_right,
                          std::string_view label, std::string_view value) {
  if (text_right <= text_left) return;
  const int inner = text_right - text_left;
  const int label_w = std::min(utf8_width(font, label), std::max(inner / 2, 0));
  const int value_w = std::max(inner - label_w - kLabelValueGap, 0);

  draw_utf8(frame, text_left, baseline, font, fit_utf8(font, label, label_w));
  // 值贴右边：按截断后的实际宽度右对齐，而不是按分配值，否则短值会飘离右边。
  const std::string value_text = fit_utf8(font, value, value_w);
  draw_utf8(frame, text_right - utf8_width(font, value_text), baseline, font, value_text);
}

void draw_back_label(Frame frame, const font::Font& font) {
  const int left = TOUCH_BACK_BUTTON_X;
  const int top = TOUCH_BACK_BUTTON_Y;
  const int right = left + TOUCH_BACK_BUTTON_W - 1;
  const int bottom = top + TOUCH_BACK_BUTTON_H - 1;
  for (int x = left; x <= right; ++x) {
    pixel(frame, x, top, true);
    pixel(frame, x, bottom, true);
  }
  for (int y = top; y <= bottom; ++y) {
    pixel(frame, left, y, true);
    pixel(frame, right, y, true);
  }
  draw_utf8(frame, left + 16, top + 36, font, "返回");
}

}  // namespace

// app.cpp 通过这两个函数挂上/取下 UI 灰阶层，所以必须在匿名命名空间之外。
// （g_ui_gray_target 本身在匿名命名空间里，这里是同一翻译单元内的访问。）
void set_ui_gray_target(GrayFrame* target) { g_ui_gray_target = target; }
GrayFrame* ui_gray_target() { return g_ui_gray_target; }

void clear(Frame frame, bool white) {
  const bool actual_white = display::inverted() ? !white : white;
  const uint8_t value = actual_white ? 0xff : 0x00;
  std::fill(frame.pixels, frame.pixels + frame.stride * frame.height, value);
  // 灰阶层与 1bpp 层同步清屏：2bpp 下 0xff = 每像素 11（白），0x00 = 黑。
  if (g_ui_gray_target != nullptr &&
      g_ui_gray_target->pixels != nullptr &&
      g_ui_gray_target->width == frame.width &&
      g_ui_gray_target->height == frame.height) {
    std::fill(g_ui_gray_target->pixels,
              g_ui_gray_target->pixels +
                  g_ui_gray_target->stride * g_ui_gray_target->height,
              value);
  }
}

// ── Legacy draw_text (kept for source compatibility, delegates to font) ──

void draw_text(Frame frame, int x, int y, std::string_view text, bool inverted) {
  const auto& font = font::body_font();
  draw_utf8(frame, x, y + font.ascender, font, text, inverted);
}

// ── Main menu ─────────────────────────────────────────────────────

// 主菜单行：图标 + 文字，外加一条圆角边框。
//
// 行几何完全复用 touch/hit_test.cpp 的 menu_first_row_y()/menu_row_step()：
// 命中测试靠这两个函数把触摸 y 换算成行号，渲染侧用同一组函数才不会出现
// "点到了但差半行"。因此这里不能自己另算一套行距。
//
// 行高由 menu_row_step() 按可用高度反算（铺满屏幕），所以卡片内边距、
// 图标尺寸都跟着 row_step 走，而不是写死——否则行变高后图标会显得很小。
reader_err_t render_main_menu(Frame frame, int selected_item) {
  (void)selected_item;
  if (frame.pixels == nullptr || frame.width != 480 || frame.height != 800 || frame.stride != 60) return READER_ERR_INVALID_ARG;
  const auto& font = font::body_font();
  clear(frame, true);

  // 无休眠：本设备只有物理断电开关，菜单项与 MenuItem 枚举一一对应。
  constexpr std::string_view items[] = {"文件浏览器", "WiFi 文件管理", "蓝牙文件接收", "设置", "关于"};
  const uint8_t* icons[] = {icons::kBook, icons::kWifi, icons::kBluetooth,
                            icons::kSettings, icons::kAbout};
  constexpr int kItems = 5;
  static_assert(sizeof(items) / sizeof(items[0]) == kItems, "menu item count");
  static_assert(sizeof(icons) / sizeof(icons[0]) == kItems, "icon count");

  // 标题 + 分隔线。u8g2 不可用（PSRAM 分配失败）时退回逐像素画线：
  // 菜单必须始终有文字和分隔线，只是少了圆角框与图标。
  constexpr int kSideMargin = 24;  // 与标题左对齐
  const int title_baseline = touch::kMenuTitleBaseTop + font.ascender;
  draw_utf8(frame, kSideMargin, title_baseline, font, "Rikka-READER");
  const int rule_y = title_baseline + static_cast<int>(font.descender) + touch::kMenuRuleGap;

  const bool gfx_ok = gfx_init();
  if (gfx_ok) {
    gfx_clear();
    gfx_hline(kSideMargin, rule_y, frame.width - 2 * kSideMargin);
  } else {
    for (int x = kSideMargin; x < frame.width - kSideMargin; ++x) pixel(frame, x, rule_y, true);
  }

  const int first_row_y = touch::menu_first_row_y();
  const int row_step = touch::menu_row_step();

  // 卡片：左右铺满到边距，行与行之间留一点缝，让 5 张卡片看起来是
  // 独立的可点击块，而不是连成一片的表格。
  const int card_x = kSideMargin;
  const int card_w = frame.width - 2 * kSideMargin;
  const int card_gap = std::max(6, row_step / 14);   // 卡片间距随行高放大
  const int card_h = row_step - card_gap;
  const int card_pad = std::max(6, row_step / 16);   // 圆角半径也随行高走

  // 图标按行高放大：行高 130 时用 48px 图标（1bpp 位图整数倍放大最清晰，
  // 24 -> 48 是 2 倍，不会出现半像素发虚）。
  int icon_scale = 1;
  while (icon_scale < 3 && icons::kIconSize * (icon_scale + 1) <= card_h - 2 * card_pad) {
    ++icon_scale;
  }
  const int icon_px = icons::kIconSize * icon_scale;
  const int content_x = card_x + std::max(14, card_h / 6);
  const int icon_y_offset = (card_h - icon_px) / 2;
  const int text_x = content_x + icon_px + std::max(14, card_h / 6);

  if (gfx_ok) {
    for (int i = 0; i < kItems; ++i) {
      const int row_top = first_row_y + i * row_step;
      gfx_rframe(card_x, row_top, card_w, card_h, card_pad + 4);
      const int icon_y = row_top + icon_y_offset;
      // 1bpp 位图整数倍放大：逐像素重复，保持边缘锐利。
      if (icon_scale == 1) {
        gfx_xbmp(content_x, icon_y, icons::kIconSize, icons::kIconSize, icons[i]);
      } else {
        for (int sy = 0; sy < icons::kIconSize; ++sy) {
          for (int sx = 0; sx < icons::kIconSize; ++sx) {
            const uint8_t* row = icons[i] + sy * icons::kIconStride;
            if ((row[sx / 8] & (1u << (sx % 8))) == 0) continue;  // LSB 在左
            gfx_box(content_x + sx * icon_scale, icon_y + sy * icon_scale,
                    icon_scale, icon_scale);
          }
        }
      }
    }
    // 先把 u8g2 画的框线和图标叠到帧上，再画文字：文字在框线之上，
    // 且 flush 只把"画了的像素"变黑，不会盖掉已有内容。
    gfx_flush_to(frame);
  }

  for (int i = 0; i < kItems; ++i) {
    const int row_top = first_row_y + i * row_step;
    const int baseline =
        row_top + (card_h + font.ascender - static_cast<int>(font.descender)) / 2;
    draw_utf8(frame, text_x, baseline, font, items[i]);
  }

  return READER_OK;
}

// ── BLE receiver screen ───────────────────────────────────────────

reader_err_t render_ble_receiver(Frame frame, std::string_view device_name, bool client_connected) {
  if (frame.pixels == nullptr || frame.width != 480 || frame.height != 800 || frame.stride != 60) return READER_ERR_INVALID_ARG;
  const auto& font = font::body_font();
  clear(frame, true);

  constexpr int kSideMargin = 24;
  draw_back_label(frame, font);
  draw_utf8(frame, kSideMargin, 56, font, "蓝牙文件接收");

  const bool gfx_ok = gfx_init();
  if (gfx_ok) gfx_clear();

  // 状态卡：把"设备/协议/状态"三行放进一张圆角卡里，读作一组而不是散行。
  // 与设置页一致的行高规则，卡片高度随行数算。
  constexpr int kRowStep = 60;
  constexpr int kCardPad = 18;
  const int card_x = kSideMargin;
  const int card_w = frame.width - 2 * kSideMargin;
  const int rows = 3;
  const int card_y = 96;
  const int card_h = rows * kRowStep + 2 * kCardPad;
  const int radius = 12;

  if (gfx_ok) {
    gfx_rframe(card_x, card_y, card_w, card_h, radius);
    gfx_flush_to(frame);
  }

  const int text_left = card_x + kCardPad;
  const int text_right = card_x + card_w - kCardPad;
  for (int i = 0; i < rows; ++i) {
    const int baseline =
        card_y + kCardPad + i * kRowStep + (kRowStep + font.ascender - static_cast<int>(font.descender)) / 2;
    switch (i) {
      case 0: draw_label_value_row(frame, font, baseline, text_left, text_right, "设备", device_name); break;
      case 1: draw_label_value_row(frame, font, baseline, text_left, text_right, "协议", "RIKKA-INK BLE"); break;
      default: draw_label_value_row(frame, font, baseline, text_left, text_right, "状态", client_connected ? "已连接" : "等待连接..."); break;
    }
  }

  draw_utf8_half(frame, kSideMargin, card_y + card_h + 40, font, "传输: 图片 / 任意文件");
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

  constexpr int kSideMargin = 24;
  draw_back_label(frame, font);
  draw_utf8(frame, kSideMargin, 56, font, "WiFi 文件管理");

  const bool gfx_ok = gfx_init();
  if (gfx_ok) gfx_clear();

  const int card_x = kSideMargin;
  const int card_w = frame.width - 2 * kSideMargin;
  constexpr int kRowStep = 60;
  constexpr int kCardPad = 18;
  constexpr int kRadius = 12;

  // 卡片一：连接信息（SSID / 密码 / 状态）。
  const int info_y = 96;
  const int info_rows = 3;
  const int info_h = info_rows * kRowStep + 2 * kCardPad;

  // 卡片二：上传地址。它是用户要抄进手机浏览器的，单独成卡并加粗框，
  // 比混在连接信息里更容易找到。
  const int url_y = info_y + info_h + 20;
  const int url_h = 2 * kRowStep + 2 * kCardPad;

  if (gfx_ok) {
    gfx_rframe(card_x, info_y, card_w, info_h, kRadius);
    gfx_rframe(card_x, url_y, card_w, url_h, kRadius);
    // 状态分隔线：连接卡与地址卡之间画一条细线，视觉上分组。
    gfx_flush_to(frame);
  }

  const int text_left = card_x + kCardPad;
  const int text_right = card_x + card_w - kCardPad;
  for (int i = 0; i < info_rows; ++i) {
    const int baseline =
        info_y + kCardPad + i * kRowStep + (kRowStep + font.ascender - static_cast<int>(font.descender)) / 2;
    switch (i) {
      case 0: draw_label_value_row(frame, font, baseline, text_left, text_right, "WiFi", ssid); break;
      case 1: draw_label_value_row(frame, font, baseline, text_left, text_right, "密码", password); break;
      default: draw_label_value_row(frame, font, baseline, text_left, text_right, "状态", client_connected ? "已连接" : "等待连接..."); break;
    }
  }

  // 地址卡：标签一行，地址单独一行（地址可能很长，整行给足宽度）。
  draw_utf8_half(frame, text_left,
                 url_y + kCardPad + font.ascender / 2, font, "手机浏览器打开");
  draw_utf8(frame, text_left,
            url_y + kCardPad + kRowStep + (kRowStep + font.ascender - static_cast<int>(font.descender)) / 2,
            font, fit_utf8(font, "http://" + std::string(ip), text_right - text_left));

  // 传输状态里有文件名，可能很长：用当前字体宽度裁成省略号。
  int y = url_y + url_h + 36;
  if (!status.empty()) {
    draw_utf8(frame, kSideMargin, y, font, fit_utf8(font, status, frame.width - 2 * kSideMargin));
    y += 44;
  }
  draw_utf8_half(frame, kSideMargin, y, font, "支持 .txt / .epub / .bmp");
  return READER_OK;
}

// ── File browser ──────────────────────────────────────────────────

// 文件列表：每个条目一张圆角卡片。
//
// 行几何复用 touch::list_*()（list_content_top/list_row_pitch/list_rows）：
// 命中测试靠它们把触摸 y 换算成条目下标，渲染侧用同一组函数才不会出现
// "点到了但差半行"。所以这里不能自己另算一套行距。
reader_err_t render_file_browser(Frame frame, const std::vector<std::string_view>& names, int first_item) {
  if (frame.pixels == nullptr || frame.width != 480 || frame.height != 800 || frame.stride != 60) return READER_ERR_INVALID_ARG;
  const auto& font = font::body_font();
  clear(frame, true);

  constexpr int kSideMargin = 24;
  constexpr int kHeaderBaseline = 56;
  draw_utf8(frame, kSideMargin, kHeaderBaseline, font, "FILES");
  draw_back_label(frame, font);

  // 页脚：当前目录的条目数，右对齐，读作计数器而不是另一行。
  constexpr int kFooterBottomMargin = 22;
  const int footer_baseline = frame.height - kFooterBottomMargin;
  const int item_count = static_cast<int>(names.size());
  const std::string count_text = "共 " + std::to_string(item_count) + " 项";
  const int count_x = std::max(kSideMargin, frame.width - kSideMargin - utf8_width(font, count_text));

  // 行几何全部来自 hit_test，渲染与命中共用同一套数字。
  const int content_top = touch::list_content_top();
  const int pitch = touch::list_row_pitch();
  const int rows = touch::list_rows();
  const int max_first = std::max(0, item_count - rows);
  const int first = item_count == 0 ? 0 : std::clamp(first_item, 0, max_first);
  const int visible = std::min(rows, item_count - first);

  constexpr int kTextX = 40;   // 卡片内文字左边距（含圆角余量）
  const int card_x = kSideMargin;
  const int card_w = frame.width - 2 * kSideMargin;
  const int gap = std::max(4, pitch / 12);
  const int card_h = pitch - gap;
  const int radius = std::max(6, pitch / 10);
  const int text_max_width = card_x + card_w - kTextX - 12;

  const bool gfx_ok = gfx_init();
  if (gfx_ok) {
    gfx_clear();
    for (int row = 0; row < visible; ++row) {
      const int row_top = content_top + row * pitch;
      gfx_rframe(card_x, row_top, card_w, card_h, radius);
    }
    // 列表滚动提示：上方还有条目时画上箭头，下方还有时画下箭头。
    // 用 u8g2 画实心三角，比逐像素 pixel() 更快。
    constexpr int kArrowW = 9;
    constexpr int kArrowH = 5;
    const int center_x = frame.width / 2;
    if (first > 0) {
      for (int yy = 0; yy < kArrowH; ++yy) {
        const int half = std::max(1, (kArrowW / 2) * (yy + 1) / kArrowH);
        gfx_hline(center_x - half, content_top - 13 + yy, half * 2 + 1);
      }
    }
    if (visible > 0 && first + visible < item_count) {
      const int last_bottom = content_top + (visible - 1) * pitch + card_h;
      for (int yy = 0; yy < kArrowH; ++yy) {
        const int half = std::max(1, (kArrowW / 2) * (kArrowH - yy) / kArrowH);
        gfx_hline(center_x - half, last_bottom + 6 + yy, half * 2 + 1);
      }
    }
    gfx_flush_to(frame);
  }

  for (int row = 0; row < visible; ++row) {
    const int item = first + row;
    const int row_top = content_top + row * pitch;
    const int baseline =
        row_top + (card_h + font.ascender - static_cast<int>(font.descender)) / 2;
    const std::string label = fit_utf8(font, names[item], text_max_width);
    draw_utf8(frame, kTextX, baseline, font, label);
  }

  draw_utf8(frame, count_x, footer_baseline, font, count_text);
  return READER_OK;
}

// ── Reader page ───────────────────────────────────────────────────

reader_err_t render_reader_page(Frame frame, std::string_view path, std::string_view text, int page, int pages,
                                bool epub_markers) {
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
  // Must match the paginator that produced the page index. See the header.
  config.markers = epub_markers;
  const layout::Page laid_out = layout::layout_page(text, body_font, config);
  int baseline = LAYOUT_MARGIN_TOP + std::max<int>(body_font.ascender, 1);
  for (const auto& line : laid_out.lines) {
    for (const auto& glyph : line.glyphs) {
      draw_glyph(frame, LAYOUT_MARGIN_LEFT + glyph.x, baseline, body_font, glyph.codepoint, false);
    }
    baseline += body_font.line_height;
  }
  // Reader navigation is touch-only; no button labels on the page.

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
                                    std::string_view text, int page, int pages,
                                    bool epub_markers) {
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
  // Must match the paginator that produced the page index. See the header.
  config.markers = epub_markers;
  const layout::Page laid_out = layout::layout_page(text, layout_font, config);
  int baseline = LAYOUT_MARGIN_TOP + std::max<int>(layout_font.ascender, 1);
  for (const auto& line : laid_out.lines) {
    for (const auto& glyph : line.glyphs) {
      draw_glyph_gray4(frame, LAYOUT_MARGIN_LEFT + glyph.x, baseline, gray_font,
                       glyph.codepoint);
    }
    baseline += layout_font.line_height;
  }
  // Reader navigation is touch-only; no button labels on the page.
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

  constexpr int kSideMargin = 24;
  constexpr int kCardPad = 18;
  constexpr int kRowStep = 56;
  constexpr int kRadius = 12;
  const int card_x = kSideMargin;
  const int card_w = frame.width - 2 * kSideMargin;
  const int text_left = card_x + kCardPad;
  const int text_right = card_x + card_w - kCardPad;

  draw_back_label(frame, font);
  draw_utf8(frame, kSideMargin, 56, font, "ABOUT");
  draw_utf8(frame, kSideMargin, 110, font, "READER");
  draw_utf8(frame, kSideMargin, 154, font, "BK7258 E-Ink 电子书阅读器");

  const bool gfx_ok = gfx_init();
  if (gfx_ok) gfx_clear();

  // 卡片一：版本与构建信息。
  const int build_y = 190;
  const int build_h = 2 * kRowStep + 2 * kCardPad;
  // 卡片二：存储。SD 卡未插入时不画这张卡。
  const int sd_y = build_y + build_h + 20;
  const bool has_sd = sd_total > 0;
  // 有容量条时多留一行高度。
  const int sd_rows = has_sd ? 3 : 1;
  const int sd_h = sd_rows * kRowStep + 2 * kCardPad;

  if (gfx_ok) {
    gfx_rframe(card_x, build_y, card_w, build_h, kRadius);
    if (has_sd) gfx_rframe(card_x, sd_y, card_w, sd_h, kRadius);
    gfx_flush_to(frame);
  }

  for (int i = 0; i < 2; ++i) {
    const int baseline =
        build_y + kCardPad + i * kRowStep + (kRowStep + font.ascender - static_cast<int>(font.descender)) / 2;
    if (i == 0) {
      draw_label_value_row(frame, font, baseline, text_left, text_right, "版本", version);
    } else {
      draw_label_value_row(frame, font, baseline, text_left, text_right, "编译", __DATE__ " " __TIME__);
    }
  }

  if (has_sd) {
    /* sd_total 是卡的原始扇区数，sd_free 是 FatFs 的空闲簇 x 簇大小，两者不同源。
     * 正常情况下 free 不可能超过 total，但真出现时不能让无符号减法回绕成天文数字。 */
    const uint64_t sd_used = sd_free < sd_total ? sd_total - sd_free : 0;
    const int base_row = sd_y + kCardPad;
    draw_label_value_row(frame, font,
                         base_row + (kRowStep + font.ascender - static_cast<int>(font.descender)) / 2,
                         text_left, text_right, "容量", format_bytes(sd_total));
    draw_label_value_row(frame, font,
                         base_row + kRowStep + (kRowStep + font.ascender - static_cast<int>(font.descender)) / 2,
                         text_left, text_right, "已用", format_bytes(sd_used));

    // 容量条：一条 1bpp 进度条，已用部分实心、剩余部分空心框。
    // 1bpp 下实心/空心是唯一可靠的"填充感"表达，不依赖灰度。
    const int bar_y = base_row + 2 * kRowStep + (kRowStep - 14) / 2;
    const int bar_w = text_right - text_left;
    constexpr int kBarH = 14;
    const int used_w = sd_total > 0
        ? static_cast<int>(static_cast<long double>(sd_used) / static_cast<long double>(sd_total) * bar_w)
        : 0;
    if (gfx_ok) {
      // gfx_frame 固定 1px 线宽；空心框 + 内部实心块 = 进度条。
      gfx_frame(text_left, bar_y, bar_w, kBarH);
      if (used_w > 2) gfx_box(text_left + 2, bar_y + 2, used_w - 2, kBarH - 4);
      gfx_flush_to(frame);
    } else {
      for (int x = text_left; x < text_left + bar_w; ++x) {
        pixel(frame, x, bar_y, true);
        pixel(frame, x, bar_y + kBarH - 1, true);
      }
      for (int yy = bar_y; yy < bar_y + kBarH; ++yy) {
        pixel(frame, text_left, yy, true);
        pixel(frame, text_left + bar_w - 1, yy, true);
      }
    }
  } else {
    draw_utf8(frame, text_left, sd_y + kCardPad + font.ascender, font, "存储: microSD (未插入)");
  }

  // 底部说明：支持格式与功能。
  int y = sd_y + sd_h + 40;
  draw_utf8_half(frame, kSideMargin, y, font, "屏幕: 480x800 EPD");
  y += 34;
  draw_utf8_half(frame, kSideMargin, y, font, "支持格式: TXT (UTF-8/16), BMP (1/2/24-bit)");
  y += 34;
  draw_utf8_half(frame, kSideMargin, y, font, "WiFi 文件管理: 网页上传");
  return READER_OK;
}

// ── Jump menu ─────────────────────────────────────────────────────

// 章节列表：每章一张圆角卡片，行几何复用 touch::chapter_*()。
//
// 行距由 chapter_row_pitch() 按可用高度反算（8 行铺满），所以卡片高度、
// 间距都跟着 pitch 走，不能写死——否则行变高后卡片会贴在行顶。
reader_err_t render_jump_menu(Frame frame, const std::vector<std::string_view>& chapter_titles, int selected_item, int first_visible) {
  if (frame.pixels == nullptr || frame.width != 480 || frame.height != 800 || frame.stride != 60) return READER_ERR_INVALID_ARG;
  const auto& font = font::body_font();
  (void)selected_item;
  clear(frame, true);

  constexpr int kSideMargin = 24;
  draw_utf8(frame, kSideMargin, 56, font, "章节跳转");
  draw_back_label(frame, font);

  const bool gfx_ok = gfx_init();
  if (gfx_ok) gfx_clear();

  // 标题下的规则线：与 chapter_first_row_y() 的 kChapterHeaderRuleY 对应。
  constexpr int kRuleY = 76;
  if (gfx_ok) {
    gfx_hline(kSideMargin, kRuleY, frame.width - 2 * kSideMargin);
  } else {
    for (int x = kSideMargin; x < frame.width - kSideMargin; ++x) pixel(frame, x, kRuleY, true);
  }

  if (chapter_titles.empty()) {
    if (gfx_ok) gfx_flush_to(frame);
    draw_utf8(frame, kSideMargin, 180, font, "无章节信息");
    return READER_OK;
  }

  const int visible_rows = touch::kChapterVisibleRows;
  const int item_count = static_cast<int>(chapter_titles.size());
  const int max_first = std::max(0, item_count - visible_rows);
  const int first = std::clamp(first_visible, 0, max_first);
  const int visible = std::min(visible_rows, item_count - first);

  const int top = touch::chapter_first_row_y();
  const int pitch = touch::chapter_row_pitch();
  const int gap = std::max(4, pitch / 12);   // 卡片间距
  const int card_h = pitch - gap;
  const int card_x = kSideMargin;
  const int card_w = frame.width - 2 * kSideMargin;
  const int radius = std::max(6, pitch / 10);
  // 序号列宽：给"第 N 章"这类前缀留出对齐空间，标题从它右侧起。
  constexpr int kTextX = 40;
  const int title_max_width = card_x + card_w - kTextX - 12;

  if (gfx_ok) {
    for (int row = 0; row < visible; ++row) {
      const int row_top = top + row * pitch;
      gfx_rframe(card_x, row_top, card_w, card_h, radius);
    }
    gfx_flush_to(frame);
  }

  for (int row = 0; row < visible; ++row) {
    const int item = first + row;
    const int row_top = top + row * pitch;
    const int baseline =
        row_top + (card_h + font.ascender - static_cast<int>(font.descender)) / 2;
    const std::string title = fit_utf8(font, chapter_titles[item], title_max_width);
    draw_utf8(frame, kTextX, baseline, font, title);
  }

  // 底部提示：只在列表没铺满时画，否则会压住最后一张卡片。
  if (visible < visible_rows) {
    draw_utf8_half(frame, 170, frame.height - 14, font, "点击章节跳转");
  }
  return READER_OK;
}

// ── Settings menu ─────────────────────────────────────────────────

// 设置页：分组标题 + 带圆角卡片的选项行。
//
// 行几何必须与 touch::settings_row_at_y() 完全一致：后者用同样的
// content_top / row_step / section_step 算法把触摸 y 换算成行号
// （见 hit_test.cpp），两边一改就容易对不上，所以这里镜像同一套计算。
reader_err_t render_settings_menu(Frame frame, int selected_item, font::Face current_face, uint8_t current_size,
                               bool inverted, bool show_progress_bar, bool show_separator,
                               bool reader_gray_antialias, bool image_gray16,
                               bool image_floyd_dither, float image_gamma) {
  if (frame.pixels == nullptr || frame.width != 480 || frame.height != 800 || frame.stride != 60) return READER_ERR_INVALID_ARG;
  const auto& font = font::body_font();
  (void)current_face;
  (void)current_size;
  (void)selected_item;
  clear(frame, true);

  constexpr int kSideMargin = 24;
  // Title with underline rule.
  const int title_baseline = 40 + font.ascender;
  draw_back_label(frame, font);
  draw_utf8(frame, kSideMargin, title_baseline, font, "阅读设置");
  const int rule_y = title_baseline + static_cast<int>(font.descender) + 10;

  const bool gfx_ok = gfx_init();
  if (gfx_ok) {
    gfx_clear();
    gfx_hline(kSideMargin, rule_y, frame.width - 2 * kSideMargin);
  } else {
    for (int x = kSideMargin; x < frame.width - kSideMargin; ++x) pixel(frame, x, rule_y, true);
  }

  // 底部提示占位：行区不能压到它。几何与 settings_row_at_y() 一致。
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
  const int card_x = kSideMargin;
  const int card_w = frame.width - 2 * kSideMargin;
  const int card_gap = std::max(4, row_step / 12);
  const int card_h = row_step - card_gap;
  const int radius = std::max(6, row_step / 8);

  // Small half-scale group heading; advances y past the heading.
  auto section = [&](std::string_view label) {
    const int base = y + font.ascender / 2;
    draw_utf8_half(frame, kSideMargin, base, font, label);
    y += section_step;
  };

  // One settings row inside a rounded card, with an inline right-aligned value.
  // 标签与值共用一行，共用 draw_label_value_row() 的截断规则：值超长（SD 字体
  // 文件名可以任意长）时两侧都按可用宽度截断，绝不相碰。
  auto row = [&](int index, std::string_view label, std::string_view value) {
    (void)index;
    if (gfx_ok) gfx_rframe(card_x, y, card_w, card_h, radius);
    const int baseline = y + (card_h + font.ascender - static_cast<int>(font.descender)) / 2;
    constexpr int kTextPad = 16;   // 文字距卡片左右边的内边距
    draw_label_value_row(frame, font, baseline, card_x + kTextPad,
                         card_x + card_w - kTextPad, label, value);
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

  if (gfx_ok) gfx_flush_to(frame);
  draw_utf8_half(frame, 170, hint_baseline, font, "点击选项切换");
  return READER_OK;
}

}  // namespace reader::ui