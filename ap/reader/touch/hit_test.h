#pragma once

#include "pal/pal_err.h"

#include <cstdint>

#include "config.h"
#include "menu.h"
#include "touch/gesture.h"

// READER 触摸命中测试
//
// 把屏幕坐标翻译成"点了哪一个界面元素"。
//
// 关键约束：这里的行几何必须和 ui_renderer.cpp 里画出来的完全一致，
// 否则会出现"点到了但位置差半行"。因此几何常量集中在本文件，
// 渲染侧和命中侧共用同一组函数；改动布局时只改这一处。
//
// 坐标一律是 480x800 逻辑竖屏坐标。

namespace reader::touch {

enum class Target : uint8_t {
  None,
  Back,          // 左上角返回区 / 顶栏
  MenuRow,       // 主菜单第 N 行（index 有效）
  ListRow,       // 文件浏览第 N 行（index 有效）
  ChapterRow,    // 跳转菜单第 N 行
  SettingsRow,   // 设置第 N 行
  ReaderBody,    // 阅读区正文（单击 = 快速刷新）
  ReaderTop,     // 阅读区顶部条（打开跳转菜单）
  ReaderBottom,  // 阅读区底部条（页码）
};

struct Hit {
  Target target = Target::None;
  int index = -1;
};

// ---- 共用几何 ----

// 主菜单标题区几何。渲染侧（ui_renderer.cpp）画标题/分隔线时必须用这组
// 常量，否则 menu_first_row_y() 算出的首行位置会与画出来的标题错位。
constexpr int kMenuTitleBaseTop = 40;  // 标题基线 = 40 + ascender
constexpr int kMenuRuleGap = 12;       // 分隔线距标题 descender

int menu_first_row_y();
int menu_row_step();
int menu_rows();
int menu_row_center_y(int row);
int menu_row_at_y(int y);

int list_content_top();
int list_content_bottom();
int list_row_pitch();
int list_rows();
int list_row_at_y(int y, int first, int item_count);

int submenu_header_height();
int top_bar_height();

// ---- 章节跳转列表 ----
// 行几何曾在本文件和 ui_renderer.cpp 各写死一份（kRowTop=100/kRowPitch=72
// 与 130 + row*72），两边一改就容易对不上。现在统一成函数，两侧都调它。
constexpr int kChapterVisibleRows = CHAPTER_VISIBLE_ROWS;
int chapter_first_row_y();   // 第一行的顶边 y
int chapter_row_pitch();     // 行距（行高 + 行间距）
// 章节列表可以画到的下边界：必须同时避开屏幕底边和左下角"返回"按钮。
// 渲染侧的行几何与这里的 touch 命中判定共用同一组函数，改动只需一处。
int chapter_content_bottom();
int chapter_row_at_y(int y, int first, int item_count);

// category < 0 命中分类列表（阅读/图片/显示）；0..2 命中进入后的选项行。
// 返回的是当前页内的行号，越界/空白区域返回 -1。
int settings_row_at_y(int y, int category);

int reader_top_bar_height();
int reader_bottom_bar_height();

}  // namespace reader::touch
