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

}  // namespace reader::ui_metrics
