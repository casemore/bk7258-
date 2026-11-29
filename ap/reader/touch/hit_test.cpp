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

// ---- 文件浏览（与 render_file_browser 一致） ----
constexpr int kListHeaderBaseline = 56;
constexpr int kListTextX = 28;
constexpr int kHighlightPadding = 6;
constexpr int kRowGap = 6;
constexpr int kListTopPad = 16;        // content_top = header + descender + 16
constexpr int kListBottomPad = 10;
constexpr int kFooterBottomMargin = 22;

// ---- 阅读区 ----
// 顶部/底部各留一条窄的触摸带，正文其余部分算 ReaderBody。
constexpr int kReaderTopBar = 72;
constexpr int kReaderBottomBar = 64;

constexpr int kTopBar = 64;

const int& safe_ascender() {
  static int cached = -1;
  if (cached < 0) cached = reader::font::body_font().ascender;
  return cached;
}

}  // namespace

int top_bar_height() { return kTopBar; }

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
  return footer_baseline - font.ascender - kListBottomPad;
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

// 跳转菜单是固定 8 行窗口（与 handle_jump_menu 的 kVisibleRows 一致）
int chapter_row_at_y(int y, int first, int item_count) {
  constexpr int kHeader = 56;
  constexpr int kChapterRow = 64;
  constexpr int kVisibleRows = 8;
  (void)item_count;
  const int top = kHeader + 24;
  if (y < top) return -1;
  const int row = (y - top) / kChapterRow;
  if (row < 0 || row >= kVisibleRows) return -1;
  return first + row;
}

// 设置菜单 9 行
int settings_row_at_y(int y, int item_count) {
  const int first = menu_first_row_y();
  if (y < first) return -1;
  const int row = (y - first) / std::max<int>(reader::font::body_font().line_height + 24, 72);
  if (row < 0 || row >= item_count) return -1;
  return row;
}

int reader_top_bar_height() { return kReaderTopBar; }
int reader_bottom_bar_height() { return kReaderBottomBar; }

}  // namespace reader::touch
