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

struct SettingsLayout {
  int title_baseline;
  int rule_y;
  int content_top;
  int row_step;
  int section_step;
  int card_gap;
  int card_h;
  int row_limit;
  int hint_left;
  int hint_baseline;
  int hint_max_width;
};
SettingsLayout settings_layout(const font::Font& f, int frame_width, int frame_height);
int settings_section_top(const SettingsLayout& layout, int section);  // 0..2
int settings_row_top(const SettingsLayout& layout, int index);        // 0..7

struct WifiLayout {
  int card_x;
  int card_w;
  int card_pad;
  int row_step;
  int info_y;
  int info_h;
  int url_y;
  int url_h;
  int text_left;
  int text_right;
  int status_baseline;
  int footer_baseline;         // 没有 status 行时的底部提示基线
  int footer_baseline_status;  // 有 status 行时的底部提示基线
  int footer_max_width;
};
WifiLayout wifi_layout(const font::Font& f, int frame_width);

struct AboutLayout {
  int card_x;
  int card_w;
  int card_pad;
  int row_step;
  int header_baseline[3];
  int build_y;
  int build_h;
  int sd_y;
  int sd_h;
  int text_left;
  int text_right;
  int footer_y0;
  int footer_step;
  int footer_lines;  // 0..4：实际放得下的说明行数
  int footer_max_width;
};
AboutLayout about_layout(const font::Font& f, int frame_width, int frame_height, bool has_sd);

}  // namespace reader::ui_metrics
