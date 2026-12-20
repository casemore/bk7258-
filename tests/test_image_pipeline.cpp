// 图片通路宿主单测：cover 几何、YUYV 行缩放、16 级抖动、灰阶桶位平面、控制器顺序打包。
//
// 由 tests/run_host_tests.sh 调用；单独编译见脚本里 test_image_pipeline 那一行。

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <vector>

#include "image_frame16.h"
#include "image_scale.h"

using namespace reader::image;

static int failures = 0;

static void expect(bool ok, const char* what) {
  if (!ok) {
    std::printf("FAIL %s\n", what);
    ++failures;
  } else {
    std::printf("PASS %s\n", what);
  }
}

static void expect_eq(int got, int want, const char* what) {
  if (got != want) {
    std::printf("FAIL %s: got %d want %d\n", what, got, want);
    ++failures;
  } else {
    std::printf("PASS %s: %d\n", what, got);
  }
}

// ── cover 几何 ───────────────────────────────────────────────
static void test_cover() {
  {
    const Cover c = compute_cover(480, 800, 480, 800);
    expect(!c.scaled && c.dst_w == 480 && c.dst_h == 800 && c.offset_x == 0,
           "cover: exact fit is 1:1");
  }
  {
    const Cover c = compute_cover(300, 400, 480, 800);
    expect(!c.scaled, "cover: small image not upscaled");
    expect_eq(c.offset_x, 90, "cover: small image centred x");
    expect_eq(c.offset_y, 200, "cover: small image centred y");
  }
  {
    // 4:3 竖图：按高度贴合后裁掉两侧，输出正好 480x800。
    const Cover c = compute_cover(1200, 1600, 480, 800);
    expect(c.scaled, "cover: 1200x1600 scaled");
    expect_eq(c.dst_w, 480, "cover: 1200x1600 dst_w");
    expect_eq(c.dst_h, 800, "cover: 1200x1600 dst_h");
    expect_eq(c.src_w, 960, "cover: 1200x1600 cropped width");
    expect_eq(c.src_x0, 120, "cover: 1200x1600 crop origin x");
    expect_eq(c.src_h, 1600, "cover: 1200x1600 full height");
  }
  {
    // 横图塞进竖屏：裁两侧。
    const Cover c = compute_cover(1600, 1200, 480, 800);
    expect_eq(c.dst_w, 480, "cover: 1600x1200 dst_w");
    expect_eq(c.dst_h, 800, "cover: 1600x1200 dst_h");
    expect_eq(c.src_w, 720, "cover: 1600x1200 cropped width");
    expect_eq(c.src_x0, 440, "cover: 1600x1200 crop origin x");
  }
  {
    const Cover c = compute_cover(2000, 3000, 480, 800);
    expect_eq(c.dst_w, 480, "cover: 2000x3000 dst_w");
    expect_eq(c.dst_h, 800, "cover: 2000x3000 dst_h");
    expect_eq(c.src_w, 1800, "cover: 2000x3000 cropped width");
    expect_eq(c.src_x0, 100, "cover: 2000x3000 crop origin x");
  }
}

// ── 列边界与行缩放 ────────────────────────────────────────────
static void test_scale() {
  {
    int bounds[5] = {0, 0, 0, 0, 0};
    build_bounds(10, 8, 4, bounds);
    bool monotonic = true;
    for (int i = 0; i < 4; ++i) {
      if (bounds[i + 1] < bounds[i]) monotonic = false;
    }
    expect(monotonic, "bounds: monotonic");
    expect_eq(bounds[0], 10, "bounds: start");
    expect_eq(bounds[4], 18, "bounds: end closes on source");
  }
  {
    // 8 个源像素 0,200,0,200... → 4 个目标像素各取 2 个的平均 = 100。
    uint8_t row[16];
    for (int i = 0; i < 8; ++i) {
      row[i * 2 + 0] = (i % 2 == 0) ? 0 : 200;  // YUYV: Y 在偶数下标
      row[i * 2 + 1] = 128;                     // U/V
    }
    int bounds[5];
    build_bounds(0, 8, 4, bounds);
    uint8_t luma[4];
    scale_row_yuyv(row, bounds, 4, 0, luma);
    expect(luma[0] == 100 && luma[3] == 100, "scale_row_yuyv: box average");
  }
  {
    uint8_t row[16];
    for (int i = 0; i < 8; ++i) {
      row[i * 2 + 0] = 0;
      row[i * 2 + 1] = static_cast<uint8_t>(i * 10);  // Y 在奇数下标
    }
    int bounds[9];
    build_bounds(0, 8, 8, bounds);
    uint8_t luma[8];
    scale_row_yuyv(row, bounds, 8, 1, luma);
    expect(luma[0] == 0 && luma[7] == 70, "scale_row_yuyv: y_index selects byte");
  }
  {
    uint8_t row[16];
    for (int i = 0; i < 8; ++i) {
      row[i * 2 + 0] = static_cast<uint8_t>(10 + i * 3);
      row[i * 2 + 1] = 0;
    }
    uint8_t luma[8];
    copy_row_yuyv(row, 8, 0, luma);
    expect(luma[0] == 10 && luma[7] == 31, "copy_row_yuyv: 1:1 luma");
  }
  {
    // 灰度行（tjpgd JD_FORMAT_Grayscale）
    uint8_t row[8] = {0, 200, 0, 200, 0, 200, 0, 200};
    int bounds[3];
    build_bounds(0, 8, 2, bounds);
    uint8_t luma[2];
    scale_row_gray(row, bounds, 2, luma);
    expect(luma[0] == 100 && luma[1] == 100, "scale_row_gray: box average");
  }
  {
    // 2 个源像素放大到 4 个：按目标中心做双线性，不能是 0,200,200,200。
    uint8_t row[2] = {0, 200};
    int bounds[5];
    build_bounds(0, 2, 4, bounds);
    uint8_t luma[4];
    scale_row_gray(row, bounds, 4, luma);
    expect(luma[0] >= 40 && luma[0] <= 60, "scale_row_gray: bilinear upscale left");
    expect(luma[1] >= 140 && luma[1] <= 160,
           "scale_row_gray: bilinear upscale right");
    expect(luma[2] == 200 && luma[3] == 200,
           "scale_row_gray: bilinear clamps right edge");
  }
}

// ── contain 几何（图片查看器使用）────────────────────────────
static void test_contain() {
  {
    const Cover c = compute_contain(640, 480, 480, 800);
    expect(c.scaled, "contain: 640x480 scaled");
    expect_eq(c.dst_w, 480, "contain: 640x480 dst_w");
    expect_eq(c.dst_h, 360, "contain: 640x480 dst_h");
    expect_eq(c.offset_y, 220, "contain: 640x480 centred y");
    expect_eq(c.src_w, 640, "contain: keeps full width");
    expect_eq(c.src_h, 480, "contain: keeps full height");
  }
  {
    const Cover c = compute_contain(1080, 1600, 480, 800);
    expect_eq(c.dst_w, 480, "contain: 1080x1600 dst_w");
    expect_eq(c.dst_h, 711, "contain: 1080x1600 dst_h");
    expect_eq(c.offset_y, 44, "contain: 1080x1600 centred y");
  }
  {
    const Cover c = compute_contain(400, 1000, 480, 800);
    expect_eq(c.dst_w, 320, "contain: 400x1000 dst_w");
    expect_eq(c.dst_h, 800, "contain: 400x1000 dst_h");
    expect_eq(c.offset_x, 80, "contain: 400x1000 centred x");
  }
  {
    const Cover c = compute_contain(300, 400, 480, 800);
    expect(!c.scaled, "contain: small image stays 1:1");
    expect_eq(c.dst_w, 300, "contain: small image dst_w");
    expect_eq(c.dst_h, 400, "contain: small image dst_h");
    expect_eq(c.offset_x, 90, "contain: small image centred x");
    expect_eq(c.offset_y, 200, "contain: small image centred y");
  }
}

// ── fill 几何（cover-without-upscale）──────────────
static void test_fill() {
  {
    // 横图：不放大，宽度裁到 480，高度 480 居中留白。
    const Cover c = compute_fill(640, 480, 480, 800);
    expect(!c.scaled, "fill: 640x480 no upscale");
    expect_eq(c.dst_w, 480, "fill: 640x480 dst_w");
    expect_eq(c.dst_h, 480, "fill: 640x480 dst_h");
    expect_eq(c.src_x0, 80, "fill: 640x480 crop x");
    expect_eq(c.offset_y, 160, "fill: 640x480 centred y");
  }
  {
    // 轻微竖长：按宽度缩到 480x800，垂直裁 59 行。
    const Cover c = compute_fill(1080, 1919, 480, 800);
    expect(c.scaled, "fill: 1080x1919 scaled");
    expect_eq(c.dst_w, 480, "fill: 1080x1919 dst_w");
    expect_eq(c.dst_h, 800, "fill: 1080x1919 dst_h");
    expect_eq(c.src_w, 1080, "fill: 1080x1919 full width");
    expect_eq(c.src_h, 1800, "fill: 1080x1919 cropped height");
    expect_eq(c.src_y0, 59, "fill: 1080x1919 crop y");
  }
  {
    // 窄竖图：不放大，保留 400x800，左右留白。
    const Cover c = compute_fill(400, 1000, 480, 800);
    expect(!c.scaled, "fill: 400x1000 no upscale");
    expect_eq(c.dst_w, 400, "fill: 400x1000 dst_w");
    expect_eq(c.dst_h, 800, "fill: 400x1000 dst_h");
    expect_eq(c.src_y0, 100, "fill: 400x1000 crop y");
    expect_eq(c.offset_x, 40, "fill: 400x1000 centred x");
  }
  {
    const Cover c = compute_fill(320, 240, 480, 800);
    expect(!c.scaled, "fill: small image stays 1:1");
    expect_eq(c.dst_w, 320, "fill: small image dst_w");
    expect_eq(c.offset_x, 80, "fill: small image centred x");
    expect_eq(c.offset_y, 280, "fill: small image centred y");
  }
}

// ── 抖动 + 桶位平面 ──────────────────────────────────────────
static void test_dither() {
  constexpr int W = 480;
  constexpr int H = 800;
  std::vector<uint8_t> gray(static_cast<size_t>(W) * H);
  std::vector<uint8_t> buckets(static_cast<size_t>(W) * H / 8 * 4);
  std::vector<float> rows(static_cast<size_t>(W) * 3);
  std::vector<uint8_t> luma(W, 128);

  Frame16 f;
  f.gray = gray.data();
  f.buckets = buckets.data();
  f.width = W;
  f.height = H;
  frame16_clear(f);

  bool all_white = true;
  for (size_t i = 0; i < gray.size(); ++i) {
    if (gray[i] != 15) all_white = false;
  }
  expect(all_white && buckets[0] == 0xff && buckets.back() == 0xff, "frame16_clear: white");

  Dither d;
  dither_init(d, W, 16, true, 1.0f, rows.data());
  for (int y = 0; y < H; ++y) dither_row(d, f, y, luma.data(), 0, W);

  double sum = 0.0;
  int counts[16] = {0};
  for (size_t i = 0; i < gray.size(); ++i) {
    sum += gray[i];
    ++counts[gray[i] & 15];
  }
  const double mean = sum / static_cast<double>(gray.size());
  // 128/255*15 = 7.53：抖动后均值应落在这附近，且 7 与 8 都要出现。
  if (std::fabs(mean - 7.53) > 0.30) {
    std::printf("FAIL dither: mean level %.3f, want ~7.53\n", mean);
    ++failures;
  } else {
    std::printf("PASS dither: mean level %.3f\n", mean);
  }
  expect(counts[7] > 0 && counts[8] > 0, "dither: neighbours 7 and 8 both used");
  expect(counts[0] == 0 && counts[15] == 0, "dither: no clipping at mid grey");

  // 每个像素必须恰好属于一个桶。
  int bad = 0;
  const size_t plane_bytes = static_cast<size_t>(W) * H / 8;
  for (int y = 0; y < H; ++y) {
    for (int x = 0; x < W; ++x) {
      int hit = 0;
      for (int b = 0; b < 4; ++b) {
        const uint8_t* plane = buckets.data() + b * plane_bytes;
        if ((plane[static_cast<size_t>(y) * (W / 8) + x / 8] & (0x80u >> (x & 7))) == 0) {
          ++hit;
        }
      }
      if (hit != 1) ++bad;
    }
  }
  expect_eq(bad, 0, "dither: every pixel in exactly one bucket");

  // 只画中心窗口时，窗口外必须保持纯白。
  {
    frame16_clear(f);
    dither_init(d, W, 16, true, 1.0f, rows.data());
    for (int y = 0; y < H; ++y) {
      dither_row(d, f, y, luma.data(), 100, 100);
    }
    bool margins_white = true;
    for (int y = 0; y < H; ++y) {
      for (int x = 0; x < W; ++x) {
        if ((x < 100 || x >= 200) && gray[static_cast<size_t>(y) * W + x] != 15) {
          margins_white = false;
        }
      }
    }
    expect(margins_white, "dither: margins stay white");
  }

  // 4 级专用抖动：只输出 0/5/10/15 四个值，均值仍跟踪输入亮度。
  {
    frame16_clear(f);
    dither_init(d, W, 4, true, 1.0f, rows.data());
    for (int y = 0; y < H; ++y) dither_row(d, f, y, luma.data(), 0, W);
    double sum4 = 0.0;
    bool valid_levels = true;
    int count5 = 0;
    int count10 = 0;
    for (uint8_t v : gray) {
      sum4 += v;
      if (v != 0 && v != 5 && v != 10 && v != 15) valid_levels = false;
      if (v == 5) ++count5;
      if (v == 10) ++count10;
    }
    const double mean4 = sum4 / static_cast<double>(gray.size());
    expect(valid_levels, "dither4: only 0/5/10/15 emitted");
    expect(std::fabs(mean4 - 7.53) <= 0.30, "dither4: mean level tracks input");
    expect(count5 > 0 && count10 > 0, "dither4: adjacent 4-level buckets used");
  }
}

// ── 控制器 RAM 顺序打包 ──────────────────────────────────────
static void test_pack() {
  constexpr int W = 480;
  constexpr int H = 800;
  constexpr int ROW = W / 8;      // 60
  constexpr int OUT_ROW = H / 8;  // 100
  std::vector<uint8_t> logical(static_cast<size_t>(ROW) * H, 0xff);
  std::vector<uint8_t> out(static_cast<size_t>(W) * OUT_ROW, 0);

  expect(pack_plane_transposed(logical.data(), W, H, out.data()) == READER_OK,
         "pack: returns OK");
  bool all_ff = true;
  for (uint8_t v : out) {
    if (v != 0xff) all_ff = false;
  }
  expect(all_ff, "pack: all-white plane stays 0xff");

  // 单点 (10, 5) 为黑 → out[10*100 + 0] 的 bit5 清零，其余不变。
  logical[static_cast<size_t>(5) * ROW + 10 / 8] &= static_cast<uint8_t>(~(0x80u >> 2));
  std::fill(out.begin(), out.end(), 0);
  expect(pack_plane_transposed(logical.data(), W, H, out.data()) == READER_OK,
         "pack: single pixel OK");
  expect(out[static_cast<size_t>(10) * OUT_ROW + 0] ==
             static_cast<uint8_t>(0xffu & ~(0x80u >> 5)),
         "pack: single pixel lands at x*(H/8)+y/8, bit 0x80>>(y%8)");
  bool others_ff = true;
  for (int x = 0; x < W; ++x) {
    for (int y8 = 0; y8 < OUT_ROW; ++y8) {
      const uint8_t v = out[static_cast<size_t>(x) * OUT_ROW + y8];
      if (x == 10 && y8 == 0) continue;
      if (v != 0xff) others_ff = false;
    }
  }
  expect(others_ff, "pack: neighbours untouched");

  // 伪随机图案做一次往返：逆变换必须还原原始逻辑平面。
  std::vector<uint8_t> rnd(logical.size());
  unsigned seed = 12345;
  for (auto& v : rnd) {
    seed = seed * 1103515245u + 12345u;
    v = static_cast<uint8_t>(seed >> 16);
  }
  std::fill(out.begin(), out.end(), 0);
  pack_plane_transposed(rnd.data(), W, H, out.data());
  bool round_trip = true;
  for (int y = 0; y < H && round_trip; ++y) {
    for (int x = 0; x < W; ++x) {
      const uint8_t want = rnd[static_cast<size_t>(y) * ROW + x / 8];
      const uint8_t got = out[static_cast<size_t>(x) * OUT_ROW + y / 8];
      const bool a = (want & (0x80u >> (x & 7))) != 0;
      const bool b = (got & (0x80u >> (y & 7))) != 0;
      if (a != b) {
        round_trip = false;
        break;
      }
    }
  }
  expect(round_trip, "pack: round-trips a random plane");
}

int main() {
  test_cover();
  test_contain();
  test_fill();
  test_scale();
  test_dither();
  test_pack();
  if (failures != 0) {
    std::printf("\n%d FAILURE(S)\n", failures);
    return 1;
  }
  std::printf("\nall image pipeline tests passed\n");
  return 0;
}
