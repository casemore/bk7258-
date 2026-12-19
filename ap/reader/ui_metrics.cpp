#include "ui_metrics.h"

#include <algorithm>

namespace reader::ui_metrics {
namespace {
constexpr int kDotSize = 8;
constexpr int kDotGap = 4;
constexpr int kDotRows = 2;
constexpr int kBottomPad = 2;
constexpr int kPageDotsGap = 6;
constexpr int kSeparatorGap = 8;
constexpr int kBodySeparatorGap = 8;
constexpr int kSettingsRows = 8;
constexpr int kSettingsSections = 3;
}  // namespace

int text_height(const font::Font& f) {
  return static_cast<int>(f.ascender) + std::max<int>(f.descender, 0);
}

int centered_baseline(int top, int height, const font::Font& f) {
  return top + (height + static_cast<int>(f.ascender) -
                static_cast<int>(f.descender)) / 2;
}

int back_text_baseline(const font::Font& f) {
  return TOUCH_BACK_BUTTON_Y +
         (TOUCH_BACK_BUTTON_H + static_cast<int>(f.ascender) -
          static_cast<int>(f.descender)) / 2;
}

BackHint back_hint(const font::Font& f, int frame_width) {
  const int left = TOUCH_BACK_BUTTON_X + TOUCH_BACK_BUTTON_W + 12;
  return BackHint{left, back_text_baseline(f), std::max(frame_width - 12 - left, 0)};
}

ReaderStatusBar reader_status_bar(const font::Font& f, int frame_height) {
  const int dots_height = kDotRows * kDotSize + (kDotRows - 1) * kDotGap;
  const int dots_top = frame_height - kBottomPad - dots_height;
  const int desc = std::max<int>(f.descender, 0);
  const int page_baseline = dots_top - kPageDotsGap - desc;
  const int page_top = page_baseline - static_cast<int>(f.ascender);
  const int separator_y = page_top - kSeparatorGap;
  const int body_bottom = separator_y - kBodySeparatorGap;
  return ReaderStatusBar{frame_height - body_bottom, separator_y, page_baseline, dots_top};
}

SettingsLayout settings_layout(const font::Font& f, int frame_width, int frame_height) {
  SettingsLayout l{};
  l.title_baseline = 40 + static_cast<int>(f.ascender);
  l.rule_y = l.title_baseline + static_cast<int>(f.descender) + 10;
  l.content_top = l.rule_y + 26;
  const BackHint hint = back_hint(f, frame_width);
  l.hint_left = hint.left;
  l.hint_baseline = std::min(hint.baseline,
                             frame_height - static_cast<int>(f.descender) - 12);
  l.hint_max_width = hint.max_width;
  const int hint_top = l.hint_baseline - static_cast<int>(f.ascender);
  l.row_limit = std::min(hint_top - 6, TOUCH_BACK_BUTTON_Y - 8);
  const int h = text_height(f);
  const int section_min = h + 4;
  const int row_min = h + 8;
  int section_step = std::max(h + 16, 36);
  int row_step = std::max(h + 18, 60);
  const auto cards_bottom = [&](int rs, int ss) {
    const int gap = std::max(4, rs / 12);
    return l.content_top + kSettingsSections * ss + kSettingsRows * rs - gap;
  };
  for (; section_step > section_min && cards_bottom(row_step, section_step) > l.row_limit;
       --section_step) {}
  for (; row_step > row_min && cards_bottom(row_step, section_step) > l.row_limit;
       --row_step) {}
  l.section_step = section_step;
  l.row_step = row_step;
  l.card_gap = std::max(4, row_step / 12);
  l.card_h = row_step - l.card_gap;
  return l;
}

int settings_section_top(const SettingsLayout& layout, int section) {
  static constexpr int kRowsBefore[] = {0, 2, 5};
  const int idx = std::clamp(section, 0, kSettingsSections - 1);
  return layout.content_top + idx * layout.section_step + kRowsBefore[idx] * layout.row_step;
}

int settings_row_top(const SettingsLayout& layout, int index) {
  const int sections = index >= 5 ? 3 : (index >= 2 ? 2 : 1);
  return layout.content_top + sections * layout.section_step + index * layout.row_step;
}

}  // namespace reader::ui_metrics
