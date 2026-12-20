// u8g2 适配层单测：验证"u8g2 画的图形能正确落到 1bpp Frame 上"。
//
// 关键要验证的是三件事：
//   1. 几何正确：u8g2 坐标与 Frame 坐标一一对应，没有错位/镜像。
//   2. 合成语义：只覆盖"画了"的像素，Frame 原有的字不被抹掉。
//   3. 反显（inverted）下黑色语义仍然正确。
//
// 这些都靠直接检查 Frame 的位来断言——不依赖任何硬件。

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "display_settings.h"
#include "ui_gfx.h"
#include "ui_renderer.h"

namespace {

constexpr int kW = 480;
constexpr int kH = 800;
constexpr int kStride = kW / 8;

std::vector<uint8_t> g_pixels;

reader::ui::Frame make_frame() {
  g_pixels.assign(static_cast<size_t>(kStride * kH), 0xff);  // 全白
  return reader::ui::Frame{g_pixels.data(), kW, kH, kStride};
}

// Frame 约定：1=白 0=黑。
bool is_black(const reader::ui::Frame& f, int x, int y) {
  if (x < 0 || y < 0 || x >= f.width || y >= f.height) return false;
  const uint8_t byte = f.pixels[y * f.stride + x / 8];
  return (byte & (0x80 >> (x % 8))) == 0;
}

int count_black(const reader::ui::Frame& f) {
  int n = 0;
  for (int y = 0; y < f.height; ++y)
    for (int x = 0; x < f.width; ++x)
      if (is_black(f, x, y)) ++n;
  return n;
}

void test_init() {
  assert(reader::ui::gfx_init());
  assert(reader::ui::gfx_ready());
  // 重复初始化必须安全（幂等），否则第二次渲染会重建缓冲。
  assert(reader::ui::gfx_init());
  std::printf("  init ok\n");
}

void test_hline_geometry() {
  reader::ui::Frame f = make_frame();
  reader::ui::gfx_clear();
  reader::ui::gfx_hline(100, 200, 50);
  reader::ui::gfx_flush_to(f);

  // 整条线必须落在 y=200、x∈[100,150)。
  for (int x = 100; x < 150; ++x) assert(is_black(f, x, 200));
  // 上下相邻行必须是白的（验证 y 没有镜像/偏移）。
  assert(!is_black(f, 100, 199));
  assert(!is_black(f, 100, 201));
  // 两端之外必须是白的。
  assert(!is_black(f, 99, 200));
  assert(!is_black(f, 150, 200));
  assert(count_black(f) == 50);
  std::printf("  hline geometry ok (50 px, no vertical mirror)\n");
}

void test_vline_geometry() {
  reader::ui::Frame f = make_frame();
  reader::ui::gfx_clear();
  reader::ui::gfx_vline(300, 100, 40);
  reader::ui::gfx_flush_to(f);

  for (int y = 100; y < 140; ++y) assert(is_black(f, 300, y));
  assert(!is_black(f, 300, 99));
  assert(!is_black(f, 300, 140));
  assert(!is_black(f, 299, 100));
  assert(!is_black(f, 301, 100));
  assert(count_black(f) == 40);
  std::printf("  vline geometry ok (40 px)\n");
}

// 圆角框：四角必须是空的（圆角），四边中点必须是黑的。
void test_rframe_corners() {
  reader::ui::Frame f = make_frame();
  reader::ui::gfx_clear();
  reader::ui::gfx_rframe(100, 100, 200, 100, 12);
  reader::ui::gfx_flush_to(f);

  // 四边中点：边框存在。
  assert(is_black(f, 200, 100));   // 上边
  assert(is_black(f, 200, 199));   // 下边
  assert(is_black(f, 100, 150));   // 左边
  assert(is_black(f, 299, 150));   // 右边
  // 四个角：圆角把尖角削掉了。
  assert(!is_black(f, 100, 100));
  assert(!is_black(f, 299, 100));
  assert(!is_black(f, 100, 199));
  assert(!is_black(f, 299, 199));
  // 内部必须是白的（frame 是空心框，不是实心）。
  assert(!is_black(f, 200, 150));
  std::printf("  rframe corners rounded, interior empty ok\n");
}

// 实心圆角框：内部必须是黑的，角上必须留白。
void test_rbox_filled() {
  reader::ui::Frame f = make_frame();
  reader::ui::gfx_clear();
  reader::ui::gfx_rbox(100, 100, 200, 100, 12);
  reader::ui::gfx_flush_to(f);

  assert(is_black(f, 200, 150));  // 中心
  assert(is_black(f, 200, 100));  // 上边中点
  assert(!is_black(f, 100, 100)); // 圆角
  assert(!is_black(f, 299, 199)); // 圆角
  std::printf("  rbox filled, corners rounded ok\n");
}

// 关键：u8g2 图形叠加到 Frame 上时，不能抹掉 Frame 里已有的内容。
void test_flush_preserves_existing() {
  reader::ui::Frame f = make_frame();

  // 先在 Frame 里"画字"：直接清掉一段，模拟已渲染的文字。
  for (int y = 300; y < 320; ++y)
    for (int x = 50; x < 150; ++x) {
      uint8_t& byte = f.pixels[y * f.stride + x / 8];
      byte = static_cast<uint8_t>(byte & ~(0x80 >> (x % 8)));
    }
  const int text_pixels = 20 * 100;
  assert(count_black(f) == text_pixels);

  // u8g2 在别处画一条线。
  reader::ui::gfx_clear();
  reader::ui::gfx_hline(200, 400, 30);
  reader::ui::gfx_flush_to(f);

  // 文字必须还在，线也必须在了。
  assert(is_black(f, 60, 310));
  assert(is_black(f, 200, 400));
  assert(count_black(f) == text_pixels + 30);
  std::printf("  flush preserves existing frame content ok\n");
}

// gfx_clear() 只清 u8g2 自己的缓冲，不会擦掉已经 flush 进 Frame 的内容
// （flush 是"叠加"语义，只负责把画了的像素变黑）。所以验证 clear 必须
// 换一个全新的 Frame：否则上一条线会留在里面，掩盖 clear 的效果。
void test_clear_resets() {
  reader::ui::Frame first = make_frame();
  reader::ui::gfx_clear();
  reader::ui::gfx_hline(100, 100, 20);
  reader::ui::gfx_flush_to(first);
  assert(count_black(first) == 20);

  // 全新 Frame：只有 clear 之后画的内容应该出现。
  reader::ui::Frame second = make_frame();
  reader::ui::gfx_clear();
  reader::ui::gfx_hline(100, 500, 20);
  reader::ui::gfx_flush_to(second);

  // 上一条线已随 clear 消失，只剩新线。
  assert(!is_black(second, 100, 100));
  assert(is_black(second, 100, 500));
  assert(count_black(second) == 20);
  std::printf("  clear resets u8g2 buffer ok\n");
}

void test_circle() {
  reader::ui::Frame f = make_frame();
  reader::ui::gfx_clear();
  reader::ui::gfx_circle(240, 400, 30, true);
  reader::ui::gfx_flush_to(f);

  assert(is_black(f, 240, 400));    // 圆心
  assert(is_black(f, 240, 370));    // 上边缘内
  assert(!is_black(f, 240, 360));   // 圆外
  assert(!is_black(f, 200, 400));   // 圆外（左侧）
  std::printf("  filled circle ok\n");
}

// XBM 图标：逐位验证一个已知图案。
//
// 注意位序：u8g2_DrawXBMP() 走 u8g2_DrawHXBMP()，它从 mask=1 起步
// （LSB 是最左边的像素），而 u8g2_DrawBitmap() 走 u8g2_DrawHorizontalBitmap()，
// 从 mask=128 起步（MSB 在左）。两者相反，画图标数据时必须按 LSB 在左排。
void test_xbmp() {
  // 8x8 对角线，LSB 在左：第 i 行只有 bit i 置位 -> 像素 (i, i)。
  const uint8_t diag[8] = {0x01, 0x02, 0x04, 0x08, 0x10, 0x20, 0x40, 0x80};
  reader::ui::Frame f = make_frame();
  reader::ui::gfx_clear();
  reader::ui::gfx_xbmp(100, 100, 8, 8, diag);
  reader::ui::gfx_flush_to(f);

  for (int i = 0; i < 8; ++i) {
    assert(is_black(f, 100 + i, 100 + i));   // 对角线在
    if (i + 1 < 8) assert(!is_black(f, 100 + i + 1, 100 + i));  // 旁边不在
  }
  assert(count_black(f) == 8);
  std::printf("  xbmp bitmap ok (LSB-left bit order)\n");
}

// 棋盘格：step=2 时黑白交替，且只占一半像素。
void test_dither() {
  reader::ui::Frame f = make_frame();
  reader::ui::gfx_clear();
  reader::ui::gfx_dither(100, 100, 20, 20, 2);
  reader::ui::gfx_flush_to(f);

  assert(is_black(f, 100, 100));       // (0+0)%2==0
  assert(!is_black(f, 101, 100));      // (1+0)%2!=0
  assert(!is_black(f, 100, 101));      // (0+1)%2!=0
  assert(is_black(f, 101, 101));       // (1+1)%2==0
  // 20x20 棋盘格恰好一半是黑。
  assert(count_black(f) == 20 * 20 / 2);
  std::printf("  dither checkerboard ok (exactly half coverage)\n");
}

// 几何不匹配时必须拒绝写入，而不是按错误 stride 写坏帧缓冲。
void test_geometry_mismatch_rejected() {
  std::vector<uint8_t> small(static_cast<size_t>(60 * 100), 0xff);
  reader::ui::Frame wrong{small.data(), 480, 100, 60};  // 高度不对
  reader::ui::gfx_clear();
  reader::ui::gfx_hline(0, 0, 480);
  reader::ui::gfx_flush_to(wrong);
  // 一个像素都不该被改。
  for (uint8_t b : small) assert(b == 0xff);
  std::printf("  geometry mismatch rejected ok\n");
}

}  // namespace

void test_image_fit_settings() {
  using reader::display::image_fit;
  using reader::display::epub_image_fit;
  using reader::image::ImageFit;

  assert(reader::display::init() == READER_OK);
  assert(image_fit() == ImageFit::Fill);
  assert(epub_image_fit() == ImageFit::Fill);

  // 一般图片与小说插图是两个独立开关。
  assert(reader::display::toggle_image_fit() == READER_OK);
  assert(image_fit() == ImageFit::Contain);
  assert(epub_image_fit() == ImageFit::Fill);

  assert(reader::display::toggle_epub_image_fit() == READER_OK);
  assert(image_fit() == ImageFit::Contain);
  assert(epub_image_fit() == ImageFit::Contain);

  // 关掉一般图片的缩放，不影响小说插图。
  assert(reader::display::toggle_image_fit() == READER_OK);
  assert(image_fit() == ImageFit::Fill);
  assert(epub_image_fit() == ImageFit::Contain);

  // 重新 init 从 KV 读回：持久化且仍然互相独立。
  assert(reader::display::init() == READER_OK);
  assert(image_fit() == ImageFit::Fill);
  assert(epub_image_fit() == ImageFit::Contain);
  std::printf("  image fit settings persist independently ok\n");
}

int main() {
  test_init();
  test_hline_geometry();
  test_vline_geometry();
  test_rframe_corners();
  test_rbox_filled();
  test_flush_preserves_existing();
  test_clear_resets();
  test_circle();
  test_xbmp();
  test_dither();
  test_geometry_mismatch_rejected();
  test_image_fit_settings();
  std::printf("u8g2 gfx adapter: all checks passed\n");
  return 0;
}
