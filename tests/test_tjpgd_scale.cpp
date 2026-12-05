// tjpgd 缩放路径回归。
//
// reader 使用 JD_FORMAT=2（8-bit 灰度/Y）输出。JD_USE_SCALE=1 时
// jd_mcu_output() 必须先把 2^scale 见方的像素块做 box 平均，workbuf 里
// 留下的是 rect 尺寸的紧密排布；输出回调按 rect 宽度取行。之前这份
// tjpgd 把整块全分辨率 MCU 直接交给回调，scale>0 的图（大图会自动选
// 1/2 或 1/4 IDCT）每个 16x16 MCU 只取到第一行，表现为横向条纹/锯齿。
// 这里用 64x48（正好 4x3 个 16x16 MCU）的夹具做精确比对。
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "tjpgd.h"

#ifndef EPUB_FIXTURE_DIR
#error "EPUB_FIXTURE_DIR must point at projects/reader/tests/fixtures"
#endif

namespace {

struct Memory {
  const uint8_t* data = nullptr;
  size_t size = 0;
  size_t pos = 0;
};

struct Image {
  int w = 0;
  int h = 0;
  std::vector<uint8_t> px;
};

struct Crop {
  int x0 = 0;
  int y0 = 0;
  int x1 = 0;
  int y1 = 0;
};

// jd_prepare() 只接受一个 device 指针，输入回调和输出回调共用它。
struct Context {
  Memory memory;
  Image image;
};

size_t memory_in(JDEC* jd, uint8_t* buf, size_t len) {
  auto* memory = &static_cast<Context*>(jd->device)->memory;
  const size_t left = memory->size - memory->pos;
  const size_t take = len < left ? len : left;
  if (buf != nullptr && take != 0) {
    std::memcpy(buf, memory->data + memory->pos, take);
  }
  memory->pos += take;
  return take;
}

// 与 epub_image.cpp 的 jpeg_out() 相同的取行方式：rect 宽度即行跨距。
// JD_FORMAT=2 时每个像素 1 字节（Y）。
int image_out(JDEC* jd, void* bitmap, JRECT* rect) {
  auto* image = &static_cast<Context*>(jd->device)->image;
  const int w = static_cast<int>(rect->right) - static_cast<int>(rect->left) + 1;
  const int h = static_cast<int>(rect->bottom) - static_cast<int>(rect->top) + 1;
  const auto* src = static_cast<const uint8_t*>(bitmap);
  for (int ry = 0; ry < h; ++ry) {
    uint8_t* dst = image->px.data() +
                   (static_cast<size_t>(rect->top) + ry) * image->w +
                   static_cast<size_t>(rect->left);
    std::memcpy(dst, src + static_cast<size_t>(ry) * w,
                static_cast<size_t>(w));
  }
  return 1;
}

Image decode(const std::string& bytes, int scale, Crop crop = Crop{}) {
  static std::vector<uint8_t> pool(32 * 1024);
  Context ctx;
  ctx.memory = Memory{reinterpret_cast<const uint8_t*>(bytes.data()), bytes.size(), 0};
  JDEC jd;
  assert(jd_prepare(&jd, memory_in, pool.data(), pool.size(), &ctx) == JDR_OK);
  if (crop.x1 > crop.x0 && crop.y1 > crop.y0) {
    jd.crop_x0 = static_cast<uint16_t>(crop.x0);
    jd.crop_y0 = static_cast<uint16_t>(crop.y0);
    jd.crop_x1 = static_cast<uint16_t>(crop.x1);
    jd.crop_y1 = static_cast<uint16_t>(crop.y1);
  }
  ctx.image.w = static_cast<int>(jd.width) >> scale;
  ctx.image.h = static_cast<int>(jd.height) >> scale;
  assert(ctx.image.w > 0 && ctx.image.h > 0);
  ctx.image.px.assign(static_cast<size_t>(ctx.image.w) * ctx.image.h, 0);
  assert(jd_decomp(&jd, image_out, static_cast<uint8_t>(scale)) == JDR_OK);
  return ctx.image;
}

std::string read_file(const char* path) {
  FILE* file = std::fopen(path, "rb");
  assert(file != nullptr);
  std::fseek(file, 0, SEEK_END);
  const long size = std::ftell(file);
  std::fseek(file, 0, SEEK_SET);
  assert(size > 0);
  std::string bytes(static_cast<size_t>(size), '\0');
  assert(std::fread(bytes.data(), 1, bytes.size(), file) == bytes.size());
  std::fclose(file);
  return bytes;
}

// scale>0 的每个 Y 像素必须等于 scale=0 对应 2^scale × 2^scale 块的均值
// （tjpgd 用移位取整，这里同样 sum >> (2*scale)）。
void check_scale(const Image& full, const Image& scaled, int scale) {
  const int step = 1 << scale;
  const int shift = 2 * scale;
  assert(scaled.w * step == full.w);
  assert(scaled.h * step == full.h);
  for (int y = 0; y < scaled.h; ++y) {
    for (int x = 0; x < scaled.w; ++x) {
      unsigned sum = 0;
      for (int dy = 0; dy < step; ++dy) {
        for (int dx = 0; dx < step; ++dx) {
          const size_t at =
              static_cast<size_t>(y * step + dy) * full.w + x * step + dx;
          sum += full.px[at];
        }
      }
      const size_t out = static_cast<size_t>(y) * scaled.w + x;
      assert(scaled.px[out] == static_cast<uint8_t>(sum >> shift));
    }
  }
}

}  // namespace

int main() {
  const std::string path = std::string(EPUB_FIXTURE_DIR) + "/four_tables.jpg";
  const std::string bytes = read_file(path.c_str());
  const Image full = decode(bytes, 0);
  assert(full.w == 64 && full.h == 48);

  // 夹具是红/蓝双色块，转成 Y 后仍有明显明暗差。
  int lo = 255;
  int hi = 0;
  for (uint8_t v : full.px) {
    if (v < lo) lo = v;
    if (v > hi) hi = v;
  }
  assert(hi - lo > 40);

  check_scale(full, decode(bytes, 1), 1);
  check_scale(full, decode(bytes, 2), 2);

  // 1/8 走 DC-only 分支（跳过 IDCT）。夹具是红/蓝块，Y 的 DC 恰好相同，
  // 所以这里只确认尺寸和 API 不崩，不拿它做内容变化的断言。
  const Image dc = decode(bytes, 3);
  assert(dc.w == 8 && dc.h == 6);

  // 源像素 crop 外的 Y block 会跳过 dequant/IDCT；crop 内的像素必须与
  // 全图解码完全一致。8..48 x 8..40 同时覆盖左、右、上、下被跳过的块。
  const Crop crop{8, 8, 48, 40};
  const Image cropped = decode(bytes, 0, crop);
  for (int y = crop.y0; y < crop.y1; ++y) {
    for (int x = crop.x0; x < crop.x1; ++x) {
      const size_t at = static_cast<size_t>(y) * full.w + x;
      assert(cropped.px[at] == full.px[at]);
    }
  }

  std::puts("tjpgd grayscale scale/crop paths match full decode");
  return 0;
}
