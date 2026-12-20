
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

constexpr int kOutStageRows = 16;

// staging 到 frame16 的连续写；行对齐时用 32-bit 存取。
void copy_out_stage(uint8_t* dst, const uint8_t* src, size_t bytes) {
  size_t i = 0;
  const bool aligned =
      ((reinterpret_cast<std::uintptr_t>(dst) |
        reinterpret_cast<std::uintptr_t>(src)) & 0x3u) == 0;
  if (aligned) {
    for (; i + 4 <= bytes; i += 4) {
      uint32_t word = 0;
      std::memcpy(&word, src + i, sizeof(word));
      std::memcpy(dst + i, &word, sizeof(word));
    }
  }
  for (; i < bytes; ++i) dst[i] = src[i];
}

}  // namespace

reader_err_t render_gray(const LumaRowSource& source, int src_width, int src_height,
                         uint8_t* frame16, int frame_width, int frame_height,
                         int levels, bool floyd_steinberg, float gamma,
                         bool clear_output, const Cover* cover) {
  if (source.load == nullptr || frame16 == nullptr) return READER_ERR_INVALID_ARG;
  if (src_width <= 0 || src_height <= 0) return READER_ERR_INVALID_ARG;
  if (frame_width <= 0 || frame_height <= 0) return READER_ERR_INVALID_ARG;
  if (levels != 4 && levels != 16) return READER_ERR_INVALID_ARG;
  if (gamma <= 0.0f) return READER_ERR_INVALID_ARG;
  if (cover != nullptr &&
      (cover->dst_w <= 0 || cover->dst_h <= 0 || cover->src_w <= 0 ||
       cover->src_h <= 0 || cover->src_x0 < 0 || cover->src_y0 < 0 ||
       cover->src_x0 + cover->src_w > src_width ||
       cover->src_y0 + cover->src_h > src_height ||
       cover->offset_x < 0 || cover->offset_y < 0 ||
       cover->offset_x + cover->dst_w > frame_width ||
       cover->offset_y + cover->dst_h > frame_height)) {
    return READER_ERR_INVALID_ARG;
  }

  const int max_level = levels - 1;

  // 输出初始化为白（15）；源图覆盖区域稍后按量化结果写入。
  if (clear_output) {
    std::memset(frame16, 15, static_cast<size_t>(frame_width) * frame_height);
  }

  int offset_x = 0;
  int offset_y = 0;
  int crop_x = 0;
  int crop_y = 0;
  int copy_w = 0;
  int copy_h = 0;
  if (cover != nullptr) {
    offset_x = cover->offset_x;
    offset_y = cover->offset_y;
    copy_w = cover->dst_w;
    copy_h = cover->dst_h;
  } else {
    // 旧路径：居中裁剪，不缩放。
    offset_x = std::max(0, (frame_width - src_width) / 2);
    offset_y = std::max(0, (frame_height - src_height) / 2);
    crop_x = std::max(0, (src_width - frame_width) / 2);
    crop_y = std::max(0, (src_height - frame_height) / 2);
    copy_w = std::min(src_width, frame_width);
    copy_h = std::min(src_height, frame_height);
  }

  // 只保留当前行和接收扩散误差的两行：480x802 的整幅 float 图约
  // 1.5 MiB，在 SD 字库占用 PSRAM 后经常分配失败。
  const int buf_w = copy_w;
  constexpr int buf_rows = 3;
  const size_t luminance_bytes =
      static_cast<size_t>(buf_w) * buf_rows * sizeof(float);
  // 3 行误差环是逐像素热数据，优先内部 SRAM；失败才回退 PSRAM。
  float* luminance = static_cast<float*>(pal_internal_malloc(luminance_bytes));
  bool luminance_in_psram = false;
  if (luminance == nullptr) {
    luminance = static_cast<float*>(pal_psram_malloc(luminance_bytes));
    luminance_in_psram = true;
  }
  // progressive / BMP 的 frame16 也先写 16 行 SRAM staging，再 32-bit 连续写。
  uint8_t* out_stage = nullptr;
  if (clear_output) {
    out_stage = static_cast<uint8_t*>(pal_internal_malloc(
        static_cast<size_t>(frame_width) * kOutStageRows));
  }
  // cover 路径的 2D box 缩放工作区：hbounds/vbounds + 垂直累加 + 源行缓存。
  // 一次分配，内部 SRAM 优先，失败回退 PSRAM。
  void* cover_buf = nullptr;
  bool cover_buf_in_psram = false;
  int* hbounds = nullptr;
  int* vbounds = nullptr;
  float* acc = nullptr;
  float* src_row = nullptr;
  if (cover != nullptr) {
    const size_t bytes =
        (static_cast<size_t>(copy_w) + 1 +
         static_cast<size_t>(copy_h) + 1) * sizeof(int) +
        static_cast<size_t>(copy_w) * sizeof(float) +
        static_cast<size_t>(cover->src_w) * sizeof(float);
    cover_buf = pal_internal_malloc(bytes);
    if (cover_buf == nullptr) {
      cover_buf = pal_psram_malloc(bytes);
      cover_buf_in_psram = true;
    }
  }
  if (luminance == nullptr || (cover != nullptr && cover_buf == nullptr)) {
    if (cover_buf != nullptr) {
      if (cover_buf_in_psram) pal_psram_free(cover_buf);
      else pal_internal_free(cover_buf);
    }
    if (luminance != nullptr) {
      if (luminance_in_psram) pal_psram_free(luminance);
      else pal_internal_free(luminance);
    }
    if (out_stage != nullptr) pal_internal_free(out_stage);
    PAL_LOGE(TAG, "cannot allocate raster buffers (%d x %d floats)", buf_w, buf_rows);
    return READER_ERR_NO_MEM;
  }
  if (cover != nullptr) {
    char* cursor = static_cast<char*>(cover_buf);
    hbounds = reinterpret_cast<int*>(cursor);
    cursor += sizeof(int) * (static_cast<size_t>(copy_w) + 1);
    vbounds = reinterpret_cast<int*>(cursor);
    cursor += sizeof(int) * (static_cast<size_t>(copy_h) + 1);
    acc = reinterpret_cast<float*>(cursor);
    cursor += sizeof(float) * static_cast<size_t>(copy_w);
    src_row = reinterpret_cast<float*>(cursor);
    build_bounds(cover->src_x0, cover->src_w, copy_w, hbounds);
    build_bounds(cover->src_y0, cover->src_h, copy_h, vbounds);
  }
  std::memset(luminance, 0, luminance_bytes);

  // gamma 曲线在量化前查表，量化与误差扩散都工作在 gamma 校正后的域。
  float gamma_lut[256];
  for (int v = 0; v < 256; ++v) {
    gamma_lut[v] = 255.0f * std::pow(static_cast<float>(v) / 255.0f, gamma);
  }

  auto load_row = [&](int y, float* dst) {
    std::memset(dst, 0, static_cast<size_t>(buf_w) * sizeof(float));
    if (y >= copy_h) return;
    if (cover == nullptr) {
      source.load(source.ctx, crop_x, crop_y + y, copy_w, dst);
      for (int x = 0; x < copy_w; ++x) {
        dst[x] = gamma_lut[static_cast<int>(clamp_float(dst[x]))];
      }
      return;
    }
    int sy0 = vbounds[y];
    int sy1 = vbounds[y + 1];
    if (sy1 <= sy0) {
      sy0 = std::clamp(sy0, cover->src_y0,
                       cover->src_y0 + cover->src_h - 1);
      sy1 = sy0 + 1;
    }
    std::memset(acc, 0, static_cast<size_t>(copy_w) * sizeof(float));
    int loaded = 0;
    for (int sy = sy0; sy < sy1; ++sy) {
      if (sy < 0 || sy >= src_height) continue;
      source.load(source.ctx, cover->src_x0, sy, cover->src_w, src_row);
      ++loaded;
      for (int x = 0; x < copy_w; ++x) {
        int x0 = hbounds[x] - cover->src_x0;
        int x1 = hbounds[x + 1] - cover->src_x0;
        x0 = std::clamp(x0, 0, cover->src_w - 1);
        x1 = std::clamp(x1, x0 + 1, cover->src_w);
        float sum = 0.0f;
        for (int sx = x0; sx < x1; ++sx) sum += src_row[sx];
        acc[x] += sum / static_cast<float>(x1 - x0);
      }
    }
    const float inv = loaded > 0 ? 1.0f / static_cast<float>(loaded) : 0.0f;
    for (int x = 0; x < copy_w; ++x) {
      dst[x] = gamma_lut[static_cast<int>(clamp_float(acc[x] * inv))];
    }
  };

  // 预填环形缓冲。第 y 行的误差只写 y+1 / y+2，所以第 y+3 槽可以复用。
  for (int y = 0; y < buf_rows; ++y) load_row(y, luminance + y * buf_w);

  for (int y = 0; y < copy_h; ++y) {
    float* row = luminance + static_cast<size_t>(y % buf_rows) * buf_w;
    float* row_next = luminance + static_cast<size_t>((y + 1) % buf_rows) * buf_w;
    float* row_next2 = luminance + static_cast<size_t>((y + 2) % buf_rows) * buf_w;
    uint8_t* stage_row = nullptr;
    if (out_stage != nullptr) {
      stage_row = out_stage +
                  static_cast<size_t>(y % kOutStageRows) * frame_width;
      std::memset(stage_row, 15, static_cast<size_t>(frame_width));
    }
    for (int x = 0; x < copy_w; ++x) {
      const float old_pixel = clamp_float(row[x]);
      const int quantized_lum = static_cast<int>(std::min(
          static_cast<float>(max_level),
          std::round(old_pixel * static_cast<float>(max_level) / 255.0f)));
      const float new_pixel =
          quantized_lum * 255.0f / static_cast<float>(max_level);
      const float error = old_pixel - new_pixel;
      const uint8_t out_level =
          static_cast<uint8_t>(quantized_lum * 15 / max_level);
      if (stage_row != nullptr) {
        stage_row[offset_x + x] = out_level;
      } else {
        frame16[static_cast<size_t>(offset_y + y) * frame_width + offset_x + x] =
            out_level;
      }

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
    if (out_stage != nullptr) {
      const int slot = y % kOutStageRows;
      if (slot == kOutStageRows - 1 || y == copy_h - 1) {
        const int base = y - slot;
        const int rows = slot + 1;
        copy_out_stage(frame16 + static_cast<size_t>(offset_y + base) * frame_width,
                       out_stage, static_cast<size_t>(rows) * frame_width);
      }
    }
    // 这一槽不再被后续误差引用，直接装下一行。
    load_row(y + buf_rows, row);
  }

  if (luminance_in_psram) {
    pal_psram_free(luminance);
  } else {
    pal_internal_free(luminance);
  }
  if (cover_buf != nullptr) {
    if (cover_buf_in_psram) pal_psram_free(cover_buf);
    else pal_internal_free(cover_buf);
  }
  if (out_stage != nullptr) pal_internal_free(out_stage);
  return READER_OK;
}

}  // namespace reader::image
