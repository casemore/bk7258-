// 灰度图片抖动 —— 移植自 /home/mixpaff/READER/main/image_dither.cpp。

#include "image_dither.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "pal/pal_log.h"
#include "pal/pal_mem.h"

namespace reader::image {
namespace {

constexpr char TAG[] = "image_dither";

float clamp_float(float v) {
  if (v < 0.0f) return 0.0f;
  if (v > 255.0f) return 255.0f;
  return v;
}

}  // namespace

reader_err_t render_gray16(const LumaRowSource& source, int src_width, int src_height,
                           uint8_t* frame16, int frame_width, int frame_height,
                           bool floyd_steinberg, float gamma, bool clear_output) {
  if (source.load == nullptr || frame16 == nullptr) return READER_ERR_INVALID_ARG;
  if (src_width <= 0 || src_height <= 0) return READER_ERR_INVALID_ARG;
  if (frame_width <= 0 || frame_height <= 0) return READER_ERR_INVALID_ARG;
  if (gamma <= 0.0f) return READER_ERR_INVALID_ARG;

  // 输出初始化为白（15）；源图覆盖区域稍后按量化结果写入。
  if (clear_output) {
    std::memset(frame16, 15, static_cast<size_t>(frame_width) * frame_height);
  }

  // 居中裁剪。
  const int offset_x = std::max(0, (frame_width - src_width) / 2);
  const int offset_y = std::max(0, (frame_height - src_height) / 2);
  const int crop_x = std::max(0, (src_width - frame_width) / 2);
  const int crop_y = std::max(0, (src_height - frame_height) / 2);
  const int copy_w = std::min(src_width, frame_width);
  const int copy_h = std::min(src_height, frame_height);

  // 只保留当前行和接收扩散误差的两行：480x802 的整幅 float 图约
  // 1.5 MiB，在 SD 字库占用 PSRAM 后经常分配失败。
  const int buf_w = copy_w;
  constexpr int buf_rows = 3;
  float* luminance = static_cast<float*>(pal_psram_malloc(
      static_cast<size_t>(buf_w) * buf_rows * sizeof(float)));
  if (luminance == nullptr) {
    PAL_LOGE(TAG, "cannot allocate luminance rows (%d x %d floats)", buf_w, buf_rows);
    return READER_ERR_NO_MEM;
  }
  std::memset(luminance, 0, static_cast<size_t>(buf_w) * buf_rows * sizeof(float));

  // gamma 曲线在量化前查表，量化与误差扩散都工作在 gamma 校正后的域。
  float gamma_lut[256];
  for (int v = 0; v < 256; ++v) {
    gamma_lut[v] = 255.0f * std::pow(static_cast<float>(v) / 255.0f, gamma);
  }

  auto load_row = [&](int y, float* dst) {
    std::memset(dst, 0, static_cast<size_t>(buf_w) * sizeof(float));
    if (y >= copy_h) return;
    source.load(source.ctx, crop_x, crop_y + y, copy_w, dst);
    for (int x = 0; x < copy_w; ++x) {
      dst[x] = gamma_lut[static_cast<int>(clamp_float(dst[x]))];
    }
  };

  // 预填环形缓冲。第 y 行的误差只写 y+1 / y+2，所以第 y+3 槽可以复用。
  for (int y = 0; y < buf_rows; ++y) load_row(y, luminance + y * buf_w);

  for (int y = 0; y < copy_h; ++y) {
    float* row = luminance + static_cast<size_t>(y % buf_rows) * buf_w;
    float* row_next = luminance + static_cast<size_t>((y + 1) % buf_rows) * buf_w;
    float* row_next2 = luminance + static_cast<size_t>((y + 2) % buf_rows) * buf_w;
    for (int x = 0; x < copy_w; ++x) {
      const float old_pixel = clamp_float(row[x]);
      const int quantized_lum = static_cast<int>(
          std::min(15.0f, std::round(old_pixel * 15.0f / 255.0f)));
      const float new_pixel = quantized_lum * 255.0f / 15.0f;
      const float error = old_pixel - new_pixel;
      frame16[static_cast<size_t>(offset_y + y) * frame_width + offset_x + x] =
          static_cast<uint8_t>(quantized_lum);

      if (floyd_steinberg) {
        if (x + 1 < copy_w) row[x + 1] += error * (7.0f / 16.0f);
        if (x > 0 && y + 1 < copy_h) row_next[x - 1] += error * (3.0f / 16.0f);
        if (y + 1 < copy_h) row_next[x] += error * (5.0f / 16.0f);
        if (x + 1 < copy_w && y + 1 < copy_h) row_next[x + 1] += error * (1.0f / 16.0f);
      } else {
        const float err_frac = error / 8.0f;
        if (x + 1 < copy_w) row[x + 1] += err_frac;
        if (x + 2 < copy_w) row[x + 2] += err_frac;
        if (x > 0 && y + 1 < copy_h) row_next[x - 1] += err_frac;
        if (y + 1 < copy_h) row_next[x] += err_frac;
        if (x + 1 < copy_w && y + 1 < copy_h) row_next[x + 1] += err_frac;
        if (y + 2 < copy_h) row_next2[x] += err_frac;
      }
    }
    // 这一槽不再被后续误差引用，直接装下一行。
    load_row(y + buf_rows, row);
  }

  pal_psram_free(luminance);
  return READER_OK;
}

}  // namespace reader::image
