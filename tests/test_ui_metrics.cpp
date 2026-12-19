#include <algorithm>
#include <cassert>
#include <cstdio>

#include "config.h"
#include "reader_font.h"
#include "touch/hit_test.h"
#include "ui_metrics.h"

namespace reader::font {
namespace {
Glyph g_notdef{0xfffd, 0, 0, 0, 0, 16, 0, 0};
}
Font g_test_font{32, 46, 37, 10, 1, 0, &g_notdef, nullptr};
const Font& body_font() { return g_test_font; }
}  // namespace reader::font

namespace {

using reader::font::Font;
using namespace reader::ui_metrics;

Font font32() { return Font{32, 46, 37, 10, 0, 0, nullptr, nullptr}; }
Font font28() { return Font{28, 40, 32, 8, 0, 0, nullptr, nullptr}; }

void test_back_hint() {
  const Font f = font32();
  const BackHint h = back_hint(f, EPD_WIDTH);
  assert(h.left > TOUCH_BACK_BUTTON_X + TOUCH_BACK_BUTTON_W);
  assert(h.max_width > 0);
  assert(h.baseline - static_cast<int>(f.ascender) >= TOUCH_BACK_BUTTON_Y);
  assert(h.baseline + static_cast<int>(f.descender) <=
         TOUCH_BACK_BUTTON_Y + TOUCH_BACK_BUTTON_H);
}

void test_reader_status_bar() {
  const Font f32 = font32();
  const ReaderStatusBar bar = reader_status_bar(f32, EPD_HEIGHT);
  const int dots_h = 2 * 8 + 4;
  assert(bar.dots_top == EPD_HEIGHT - 2 - dots_h);
  assert(bar.page_baseline - static_cast<int>(f32.ascender) > bar.separator_y);
  assert(bar.page_baseline + static_cast<int>(f32.descender) <= bar.dots_top);
  assert(EPD_HEIGHT - bar.height <= bar.separator_y - 8);

  const Font f28 = font28();
  const ReaderStatusBar bar28 = reader_status_bar(f28, EPD_HEIGHT);
  assert(bar28.height < bar.height);
  assert(bar28.page_baseline >= bar.page_baseline);
  assert(bar28.page_baseline - static_cast<int>(f28.ascender) > bar28.separator_y);
  assert(bar28.page_baseline + static_cast<int>(f28.descender) <= bar28.dots_top);
}

}  // namespace

int main() {
  test_back_hint();
  test_reader_status_bar();
  std::printf("PASS ui metrics status bar\n");
  return 0;
}
