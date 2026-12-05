#pragma once

#include "pal/pal_err.h"

#include <cstdint>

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
int chapter_row_at_y(int y, int first, int item_count);
int settings_row_at_y(int y);

int reader_top_bar_height();
int reader_bottom_bar_height();

}  // namespace reader::touch
