// READER 触摸命中测试实现
//
// 这里的数字必须与 ui_renderer.cpp 的布局保持一致（见 hit_test.h 的说明）。

#include "hit_test.h"

#include <algorithm>

#include "config.h"
#include "reader_font.h"

namespace reader::touch {
namespace {

// ---- 主菜单（与 render_main_menu 一致） ----
constexpr int kTitleBaseTop = 40;      // 标题基线 = 40 + ascender
constexpr int kRuleGap = 12;           // 分隔线距标题 descender
constexpr int kMenuTopGap = 36;        // 第一行距分隔线
constexpr int kMenuRowMin = 72;        // row_step 下限
constexpr int kMenuRowExtra = 24;      // row_step = line_height + 24

constexpr int kListHeaderBaseline = 56;
constexpr int kHighlightPadding = 6;
constexpr int kRowGap = 6;
constexpr int kListTopPad = 16;
constexpr int kListBottomPad = 82;
constexpr int kFooterBottomMargin = 22;
constexpr int kReaderTopBar = 56;
constexpr int kReaderBottomBar = 64;

}  // namespace

int submenu_header_height() { return 64; }
int top_bar_height() { return 64; }

int menu_first_row_y() {
  const auto& font = reader::font::body_font();
  const int title_baseline = kTitleBaseTop + font.ascender;
  const int rule_y = title_baseline + static_cast<int>(font.descender) + kRuleGap;
  return rule_y + kMenuTopGap;
}

int menu_row_step() {
  const auto& font = reader::font::body_font();
  return std::max<int>(font.line_height + kMenuRowExtra, kMenuRowMin);
}

int menu_rows() { return 5; }  // 文件浏览器/WiFi/BLE/设置/关于（无休眠）

int menu_row_center_y(int row) {
  return menu_first_row_y() + row * menu_row_step() + menu_row_step() / 2;
}

int menu_row_at_y(int y) {
  const int first = menu_first_row_y();
  if (y < first) return -1;
  const int row = (y - first) / menu_row_step();
  return (row >= 0 && row < menu_rows()) ? row : -1;
}

int list_content_top() {
  const auto& font = reader::font::body_font();
  return kListHeaderBaseline + font.descender + kListTopPad;
}

int list_content_bottom() {
  const auto& font = reader::font::body_font();
  const int footer_baseline = EPD_HEIGHT - kFooterBottomMargin;
  const int footer_top = footer_baseline - font.ascender;
  return std::min(footer_top - 10, TOUCH_BACK_BUTTON_Y - 10);
}

int list_row_pitch() {
  const auto& font = reader::font::body_font();
  const int extent = font.ascender + font.descender + 2 * kHighlightPadding;
  return extent + kRowGap;
}

int list_rows() {
  const auto& font = reader::font::body_font();
  const int extent = font.ascender + font.descender + 2 * kHighlightPadding;
  const int pitch = list_row_pitch();
  int rows = (list_content_bottom() - list_content_top() - extent) / pitch + 1;
  return std::max(rows, 1);
}

int list_row_at_y(int y, int first, int item_count) {
  if (y < list_content_top() || y > list_content_bottom()) return -1;
  const int row = (y - list_content_top()) / list_row_pitch();
  const int index = first + row;
  if (index < 0 || index >= item_count) return -1;
  return index;
}

// Chapter rows start at y=100 and advance by 72px in render_jump_menu.
int chapter_row_at_y(int y, int first, int item_count) {
  constexpr int kVisibleRows = CHAPTER_VISIBLE_ROWS;
  constexpr int kRowTop = 100;
  constexpr int kRowPitch = 72;
  if (y < kRowTop) return -1;
  const int row = (y - kRowTop) / kRowPitch;
  const int index = first + row;
  if (row >= kVisibleRows || index >= item_count) return -1;
  return index;
}

int settings_row_at_y(int y) {
  const auto& font = reader::font::body_font();
  const int title_baseline = 40 + font.ascender;
  const int rule_y = title_baseline + static_cast<int>(font.descender) + 10;
  const int content_top = rule_y + 26;
  const int hint_baseline = EPD_HEIGHT - static_cast<int>(font.descender) / 2 - 14;
  const int hint_top = hint_baseline - static_cast<int>(font.ascender) / 2 - 4;
  const int row_min = std::max<int>(font.line_height + 8, 48);
  const int section_min = static_cast<int>(font.ascender) / 2 +
                          static_cast<int>(font.descender) / 2 + 8;
  int row_step = std::max<int>(font.line_height + 18, 60);
  int section_step = std::max<int>(font.line_height / 2 + 8, 26);
  const auto content_bottom = [&](int rs, int ss) {
    return content_top + 3 * ss + 8 * rs + 8 +
           static_cast<int>(font.ascender) + static_cast<int>(font.descender) + 6;
  };
  for (; row_step > row_min && content_bottom(row_step, section_step) > hint_top; --row_step) {}
  for (; section_step > section_min && content_bottom(row_step, section_step) > hint_top; --section_step) {}

  int row_top = content_top + section_step;
  for (int index = 0; index < 8; ++index) {
    if (y >= row_top && y < row_top + row_step) return index;
    row_top += row_step;
    if (index == 1 || index == 4) row_top += section_step;
  }
  return -1;
}

int reader_top_bar_height() { return kReaderTopBar; }
int reader_bottom_bar_height() { return kReaderBottomBar; }

}  // namespace reader::touch
