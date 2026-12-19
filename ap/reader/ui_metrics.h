#pragma once

#include "config.h"
#include "reader_font.h"

namespace reader::ui_metrics {

int text_height(const font::Font& f);
int centered_baseline(int top, int height, const font::Font& f);

int back_text_baseline(const font::Font& f);
struct BackHint {
  int left;
  int baseline;
  int max_width;
};
BackHint back_hint(const font::Font& f, int frame_width);

struct ReaderStatusBar {
  int height;         // 正文区域底部预留高度
  int separator_y;
  int page_baseline;
  int dots_top;
};
ReaderStatusBar reader_status_bar(const font::Font& f, int frame_height);

}  // namespace reader::ui_metrics
