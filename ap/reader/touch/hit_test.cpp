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
// kMenuTitleBaseTop / kMenuRuleGap 在 hit_test.h 里：渲染侧也要用它们画
// 标题和分隔线，所以不能藏在本文件的匿名命名空间里。
constexpr int kMenuTopGap = 28;        // 第一行距分隔线
// 行高不再写死：5 行要把分隔线以下、屏幕底部以上的空间铺满，
// 所以按可用高度反算。kMenuRowMin/kMenuRowMax 是大字体与小字体的保护区间。
constexpr int kMenuRowMin = 72;        // 行高下限：保证点得准（手指接触面约 48px）
constexpr int kMenuRowMax = 132;       // 行高上限：避免 5 行被拉成稀疏的几个大块
constexpr int kMenuBottomPad = 20;     // 最后一行距屏幕底边

// 章节跳转列表（与 render_jump_menu 一致）。标题基线 56，规则线在其下。
constexpr int kChapterHeaderRuleY = 76;
constexpr int kChapterTopGap = 16;     // 首行距规则线
constexpr int kChapterRowMin = 60;     // 行高下限
constexpr int kChapterRowMax = 88;     // 行高上限：8 行，行高太大会挤掉长标题
constexpr int kChapterBottomPad = 16;  // 末行距屏幕底边

constexpr int kListHeaderBaseline = 56;
constexpr int kHighlightPadding = 6;
constexpr int kRowGap = 6;
constexpr int kListTopPad = 16;
constexpr int kListBottomPad = 82;
constexpr int kFooterBottomMargin = 22;
constexpr int kReaderTopBar = 56;
constexpr int kReaderBottomBar = 64;

// ── 章节列表几何的编译期自检 ───────────────────────────────────────
//
// 曾经这里按"整个屏幕高度"反算行距，忘了左下角的返回键（y=728 起，高 56），
// 8 行铺到 y=773，最后一行正好压在返回按钮上 —— 章节一多就"返回键和章节
// 标题重影"。这类错位在宿主测试里很难覆盖（要真点屏），所以把边界关系写成
// 编译期断言：谁再改行数/行高/返回键位置而没重算，直接编不过。
constexpr int kChapterBottomLimit =
    (TOUCH_BACK_BUTTON_Y - kChapterBottomPad < EPD_HEIGHT - kChapterBottomPad)
        ? TOUCH_BACK_BUTTON_Y - kChapterBottomPad
        : EPD_HEIGHT - kChapterBottomPad;
constexpr int kChapterAvailablePx = kChapterBottomLimit - (kChapterHeaderRuleY + kChapterTopGap);
constexpr int kChapterFittedPx = kChapterAvailablePx / CHAPTER_VISIBLE_ROWS;
constexpr int kChapterPitchPx =
    kChapterFittedPx < kChapterRowMin
        ? kChapterRowMin
        : (kChapterFittedPx > kChapterRowMax ? kChapterRowMax : kChapterFittedPx);
constexpr int kChapterGapPx = kChapterPitchPx / 12 > 4 ? kChapterPitchPx / 12 : 4;
constexpr int kChapterLastBottomPx =
    kChapterHeaderRuleY + kChapterTopGap + (CHAPTER_VISIBLE_ROWS - 1) * kChapterPitchPx +
    (kChapterPitchPx - kChapterGapPx);
static_assert(kChapterLastBottomPx <= TOUCH_BACK_BUTTON_Y,
              "chapter rows extend past the back button; shrink CHAPTER_VISIBLE_ROWS "
              "or kChapterRowMax, or move the button");

}  // namespace

int submenu_header_height() { return 64; }
int top_bar_height() { return 64; }

int menu_first_row_y() {
  const auto& font = reader::font::body_font();
  const int title_baseline = kMenuTitleBaseTop + font.ascender;
  const int rule_y = title_baseline + static_cast<int>(font.descender) + kMenuRuleGap;
  return rule_y + kMenuTopGap;
}

// 行高按可用高度反算，让 5 行铺满分隔线以下的屏幕，而不是固定 72px 后
// 在底部留一大块空白（实测旧布局底部空 305px，占屏幕 38%）。
//
// 可用高度 = 屏幕高 - 首行 y - 底部留白，再除以行数。
// 夹在 [kMenuRowMin, kMenuRowMax] 之间：下限保证触摸命中区够大，
// 上限避免小字体时行被拉得过分离谱。
int menu_row_step() {
  const int available = EPD_HEIGHT - menu_first_row_y() - kMenuBottomPad;
  const int fitted = available / menu_rows();
  return std::max(kMenuRowMin, std::min(fitted, kMenuRowMax));
}

int menu_rows() { return 4; }  // 文件浏览器/WiFi/设置/关于（无休眠）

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

// ---- 章节跳转列表 ----
// 行几何与主菜单同理：按可用高度反算行距，让 8 行铺满标题以下的空间。
// 之前写死 kRowTop=100 / kRowPitch=72，8 行只占到 y=676，底部空 124px。
int chapter_first_row_y() {
  // 标题基线 56 与 render_jump_menu 的 draw_utf8(24, 56, "章节跳转") 对应；
  // 分隔线在其下，之后是首行。
  return kChapterHeaderRuleY + kChapterTopGap;
}

// 章节列表的可画区下边界。
//
// ★ 以前这里只留了距屏幕底边 16px，完全没管左下角的"返回"按钮
// （TOUCH_BACK_BUTTON_Y = 800-72 = 728，高 56）。行距按整个屏幕高度反算，
// 8 行铺到 y=773，最后一行卡片和标题正好压在返回键上 —— 章节数一多就
// 出现"返回键和章节标题重影"。
//
// 现在和文件列表一样把返回键让出来（见 list_content_bottom()）。
int chapter_content_bottom() {
  return std::min(EPD_HEIGHT - kChapterBottomPad, TOUCH_BACK_BUTTON_Y - kChapterBottomPad);
}

int chapter_row_pitch() {
  const int available = chapter_content_bottom() - chapter_first_row_y();
  const int fitted = available / kChapterVisibleRows;
  return std::max(kChapterRowMin, std::min(fitted, kChapterRowMax));
}

int chapter_row_at_y(int y, int first, int item_count) {
  const int top = chapter_first_row_y();
  if (y < top || y > chapter_content_bottom()) return -1;
  const int row = (y - top) / chapter_row_pitch();
  const int index = first + row;
  if (row >= kChapterVisibleRows || index < 0 || index >= item_count) return -1;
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
