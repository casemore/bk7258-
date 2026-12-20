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
Font font36() { return Font{36, 52, 42, 11, 0, 0, nullptr, nullptr}; }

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

void test_settings_layout() {
  const Font f = font32();
  const SettingsLayout l = settings_layout(f, EPD_WIDTH, EPD_HEIGHT);

  assert(l.card_h >= text_height(f));
  const int last_bottom = settings_row_top(l, 5) + l.card_h;
  assert(last_bottom <= l.row_limit);
  assert(last_bottom <= l.hint_baseline - static_cast<int>(f.ascender) - 6);
  assert(last_bottom <= TOUCH_BACK_BUTTON_Y - 8);

  // 触摸命中：分类列表 3 行；进入各分类后只命中该分类的选项行。
  for (int category = -1; category < 3; ++category) {
    const int rows = reader::ui::settings_page_row_count(category);
    for (int i = 0; i < rows; ++i) {
      const int top = settings_row_top(l, i);
      assert(reader::touch::settings_row_at_y(top + l.card_h / 2, category) == i);
      assert(reader::touch::settings_row_at_y(top, category) == i);
      assert(reader::touch::settings_row_at_y(top + l.card_h - 1, category) == i);
    }
    // 该页不存在的行（包括最大 6 行布局留下的空白）不能命中。
    for (int i = rows; i < 6; ++i) {
      const int top = settings_row_top(l, i);
      assert(reader::touch::settings_row_at_y(top + l.card_h / 2, category) == -1);
    }
  }
  // 分类列表只有 3 行：第 4 个布局槽位不能命中。
  assert(reader::touch::settings_row_at_y(settings_row_top(l, 3) + l.card_h / 2, -1) == -1);
  assert(reader::touch::settings_row_at_y(EPD_HEIGHT - 1, -1) == -1);
}

void test_wifi_layout() {
  const Font f = font32();
  const WifiLayout w = wifi_layout(f, EPD_WIDTH);
  assert(w.status_baseline - static_cast<int>(f.ascender) >= w.url_y + w.url_h);
  assert(w.footer_baseline + static_cast<int>(f.descender) <= EPD_HEIGHT - 8);
  assert(w.footer_baseline_status - static_cast<int>(f.ascender) >
         w.status_baseline + static_cast<int>(f.descender));
  assert(w.footer_baseline_status + static_cast<int>(f.descender) <= EPD_HEIGHT - 8);

  const int b0 = centered_baseline(w.url_y + w.card_pad, w.row_step, f);
  const int b1 = centered_baseline(w.url_y + w.card_pad + w.row_step, w.row_step, f);
  assert(b0 + static_cast<int>(f.descender) < b1 - static_cast<int>(f.ascender));
  assert(b1 + static_cast<int>(f.descender) <= w.url_y + w.url_h);
}

void test_about_layout() {
  const Font f = font32();
  const AboutLayout a = about_layout(f, EPD_WIDTH, EPD_HEIGHT, true);
  assert(a.footer_lines == 3);
  assert(a.header_baseline[0] + static_cast<int>(f.descender) <
         a.header_baseline[1] - static_cast<int>(f.ascender));
  assert(a.header_baseline[2] + static_cast<int>(f.descender) < a.build_y);
  assert(a.footer_y0 - static_cast<int>(f.ascender) >= a.sd_y + a.sd_h);
  assert(a.footer_y0 + 2 * a.footer_step + static_cast<int>(f.descender) <=
         TOUCH_BACK_BUTTON_Y - 8);

  const AboutLayout no_sd = about_layout(f, EPD_WIDTH, EPD_HEIGHT, false);
  assert(no_sd.footer_y0 < a.footer_y0);
  assert(no_sd.footer_lines == 3);
}

void test_large_font_no_back_overlap() {
  // Siyuan-Song-36-3gray.rfont 的度量（常见 3gray SD 字体）。
  const Font f = font36();
  const SettingsLayout s = settings_layout(f, EPD_WIDTH, EPD_HEIGHT);
  assert(s.card_h >= text_height(f));
  const int last_bottom = settings_row_top(s, 5) + s.card_h;
  assert(last_bottom <= TOUCH_BACK_BUTTON_Y - 4);
  assert(last_bottom <= s.hint_baseline - static_cast<int>(f.ascender) - 4);
  // 命中测试固定用运行时的 body_font() 布局；这里用同一套几何验证第 5 行。
  const SettingsLayout body = settings_layout(reader::font::body_font(), EPD_WIDTH, EPD_HEIGHT);
  assert(reader::touch::settings_row_at_y(settings_row_top(body, 5) + body.card_h / 2, 1) == 5);

  const AboutLayout a = about_layout(f, EPD_WIDTH, EPD_HEIGHT, true);
  assert(a.footer_lines >= 3);
  assert(a.footer_y0 + 2 * a.footer_step + static_cast<int>(f.descender) <=
         TOUCH_BACK_BUTTON_Y - 8);
}

}  // namespace

int main() {
  test_back_hint();
  test_reader_status_bar();
  test_settings_layout();
  test_wifi_layout();
  test_about_layout();
  test_large_font_no_back_overlap();
  std::printf("PASS ui metrics status bar + settings + wifi + about\n");
  return 0;
}
