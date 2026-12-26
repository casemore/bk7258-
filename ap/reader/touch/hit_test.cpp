// READER 触摸命中测试实现
//
// 这里的数字必须与 ui_renderer.cpp 的布局保持一致（见 hit_test.h 的说明）。

#include "hit_test.h"

#include <algorithm>

#include "config.h"
#include "reader_font.h"
#include "ui_metrics.h"

namespace reader::touch {
int submenu_header_height() { return 96; }
int top_bar_height() { return 64; }
int tab_at(int x, int y) {
  if (x < 0 || x >= EPD_WIDTH || y < kTabTop || y >= EPD_HEIGHT) return -1;
  return x / (EPD_WIDTH / 4);
}

int recent_at(int y) {
  if (y >= kHeroTop && y < kHeroBottom) return 0;
  if (y < kRecentTop || y >= kRecentTop + 3 * kRecentPitch) return -1;
  return 1 + (y - kRecentTop) / kRecentPitch;
}

int list_content_top() { return 96; }
int list_content_bottom() { return kTabTop; }
int list_row_pitch() { return 100; }
int list_rows() { return 6; }
int list_row_at_y(int y, int first, int item_count) {
  if (y < list_content_top() || y >= list_content_bottom() || first < 0) return -1;
  const int row = (y - list_content_top()) / list_row_pitch();
  if (row >= list_rows() || row + first >= item_count) return -1;
  return first + row;
}

int chapter_first_row_y() { return 101; }
int chapter_content_bottom() { return 710; }
int chapter_row_pitch() {
  return (chapter_content_bottom() - chapter_first_row_y()) / kChapterVisibleRows;
}

int chapter_row_at_y(int y, int first, int item_count) {
  const int top = chapter_first_row_y();
  if (y < top || y > chapter_content_bottom()) return -1;
  const int row = (y - top) / chapter_row_pitch();
  const int index = first + row;
  if (row >= kChapterVisibleRows || index < 0 || index >= item_count) return -1;
  return index;
}

int settings_row_at_y(int y, int category) {
  const int rows = reader::ui::settings_page_row_count(category);
  const auto layout =
      ui_metrics::settings_layout(reader::font::body_font(), EPD_WIDTH, EPD_HEIGHT);
  for (int index = 0; index < rows; ++index) {
    const int row_top = ui_metrics::settings_row_top(layout, index);
    if (y >= row_top && y < row_top + layout.row_step) return index;
  }
  return -1;
}

int reader_top_bar_height() { return 56; }
int reader_bottom_bar_height() { return 64; }

}  // namespace reader::touch
