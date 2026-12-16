// 章节跳转列表的行几何：必须整块落在左下角"返回"按钮上方。
//
// 现场问题："章节数够多，返回键跟章节标题重合"。原因是行距按整个屏幕高度
// 反算（800 - 92 - 16）/ 8 = 86px，8 行铺到 y=773，而返回按钮从 y=728 起、
// 高 56 —— 最后一行卡片和文字正好压在按钮上。章节少的时候列表不满屏，
// 最后一行在上方，所以只有"章节够多"才暴露。
//
// 这里锁死两条不变量：
//   1. 最后一张卡片的底边 <= 返回按钮的顶边；
//   2. 落在返回按钮上的触摸不能被算成章节行（否则点"返回"会跳章）。
//
// 为了让这个测试只依赖几何、不牵扯字库，测试自己提供 body_font()：
// 章节列表的行距只由屏幕尺寸/返回键位置/行数决定，与字体无关（字体只影响
// 主菜单和文件列表的行高）。
//
// Build: see run_host_tests.sh (test_chapter_rows).

#include <algorithm>
#include <cassert>
#include <cstdio>

#include "config.h"
#include "reader_font.h"
#include "touch/hit_test.h"

// 只给 hit_test.cpp 用的最小字体替身。
namespace reader::font {
namespace {

constexpr Glyph kGlyphs[] = {
    {0x20, 0, 0, 0, 0, 5, 0, 0},
    {0x4e00, 0, 0, 0, 0, 28, 0, 0},
};
constexpr Font kFont{28, 36, 26, 10, sizeof(kGlyphs) / sizeof(kGlyphs[0]), 0, kGlyphs,
                     nullptr};

}  // namespace

const Font& body_font() { return kFont; }

}  // namespace reader::font

int main() {
  using namespace reader::touch;

  const int top = chapter_first_row_y();
  const int pitch = chapter_row_pitch();
  const int rows = kChapterVisibleRows;
  const int gap = std::max(4, pitch / 12);
  const int card_h = pitch - gap;
  const int last_bottom = top + (rows - 1) * pitch + card_h;

  std::printf(
      "chapter rows: top=%d pitch=%d card_h=%d rows=%d last_bottom=%d "
      "content_bottom=%d back_top=%d back_bottom=%d\n",
      top, pitch, card_h, rows, last_bottom, chapter_content_bottom(),
      TOUCH_BACK_BUTTON_Y, TOUCH_BACK_BUTTON_Y + TOUCH_BACK_BUTTON_H);

  // 1) 最后一行不能在返回键身上。
  assert(last_bottom <= TOUCH_BACK_BUTTON_Y);
  assert(chapter_content_bottom() <= TOUCH_BACK_BUTTON_Y);

  // 2) 最后一行仍然点得中；返回键整条横带都不能映射成章节行。
  constexpr int kItems = 1000;
  assert(chapter_row_at_y(last_bottom - 1, 0, kItems) == rows - 1);
  for (int y = TOUCH_BACK_BUTTON_Y; y < EPD_HEIGHT; ++y) {
    assert(chapter_row_at_y(y, 0, kItems) == -1);
  }
  // 列表上方（标题区）同理。
  assert(chapter_row_at_y(top - 1, 0, kItems) == -1);

  // 3) 章节数少于可见行数时，多余的行不能映射出越界下标。
  assert(chapter_row_at_y(top + 1, 0, 1) == 0);
  assert(chapter_row_at_y(top + pitch + 1, 0, 1) == -1);

  std::printf("PASS chapter row geometry\n");
  return 0;
}