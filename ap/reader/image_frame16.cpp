#include "image_frame16.h"

#include <cmath>
#include <cstring>

namespace reader::image {
namespace {

float clamp255(float v) {
  if (v < 0.0f) return 0.0f;
  if (v > 255.0f) return 255.0f;
  return v;
}

void set_bucket(uint8_t* buckets, int width, int height, int bucket, int x, int y) {
  const size_t plane_bytes = static_cast<size_t>(height) * (width / 8);
  uint8_t* plane = buckets + static_cast<size_t>(bucket) * plane_bytes;
  plane[static_cast<size_t>(y) * (width / 8) + x / 8] &=
      static_cast<uint8_t>(~(0x80u >> (x & 7)));
}

void dither_row_impl(Dither& d, uint8_t* out_row, int out_width,
                     int page_height, Frame16* bucket_frame, int y,
                     const uint8_t* luma, int dst_x, int count) {
  if (d.rows == nullptr || out_row == nullptr || d.width <= 0 ||
      out_width != d.width || page_height <= 0 ||
      (d.levels != 4 && d.levels != 16)) {
    return;
  }
  if (y < 0 || y >= page_height) return;

  const int w = d.width;
  const int max_level = d.levels - 1;
  float* cur = d.rows + static_cast<size_t>(y % 3) * w;
  float* next1 = d.rows + static_cast<size_t>((y + 1) % 3) * w;
  float* next2 = d.rows + static_cast<size_t>((y + 2) % 3) * w;

  const int x_end = dst_x + count;

  for (int x = 0; x < w; ++x) {
    const bool inside = luma != nullptr && x >= dst_x && x < x_end;
    const float base = inside ? static_cast<float>(d.gamma[luma[x - dst_x]]) : 255.0f;
    const float old_pixel = clamp255(cur[x] + base);

    int level = static_cast<int>(
        std::lround(old_pixel * static_cast<float>(max_level) / 255.0f));
    if (level < 0) level = 0;
    if (level > max_level) level = max_level;

    const float new_pixel =
        static_cast<float>(level) * 255.0f / static_cast<float>(max_level);
    const float error = old_pixel - new_pixel;

    if (inside) {
      const uint8_t out_level =
          static_cast<uint8_t>(level * 15 / max_level);
      out_row[x] = out_level;
      if (bucket_frame != nullptr && bucket_frame->buckets != nullptr) {
        set_bucket(bucket_frame->buckets, bucket_frame->width,
                   bucket_frame->height, out_level / 4, x, y);
      }
    }

    if (d.floyd) {
      if (x + 1 < w) cur[x + 1] += error * (7.0f / 16.0f);
      if (y + 1 < page_height) {
        if (x > 0) next1[x - 1] += error * (3.0f / 16.0f);
        next1[x] += error * (5.0f / 16.0f);
        if (x + 1 < w) next1[x + 1] += error * (1.0f / 16.0f);
      }
    } else {
      const float share = error / 8.0f;
      if (x + 1 < w) cur[x + 1] += share;
      if (x + 2 < w) cur[x + 2] += share;
      if (y + 1 < page_height) {
        if (x > 0) next1[x - 1] += share;
        next1[x] += share;
        if (x + 1 < w) next1[x + 1] += share;
      }
      if (y + 2 < page_height) next2[x] += share;
    }
  }

  // 当前槽不再被引用，清空后给第 y+3 行用。
  std::memset(cur, 0, sizeof(float) * static_cast<size_t>(w));
}

}  // namespace

void frame16_clear(Frame16& f) {
  if (f.gray != nullptr && f.width > 0 && f.height > 0) {
    std::memset(f.gray, 15, static_cast<size_t>(f.width) * f.height);
  }
  if (f.buckets != nullptr && f.width > 0 && f.height > 0) {
    const size_t plane_bytes = static_cast<size_t>(f.height) * (f.width / 8);
    std::memset(f.buckets, 0xff, plane_bytes * 4);
  }
}

void dither_init(Dither& d, int width, int levels, bool floyd, float gamma,
                 float* rows) {
  d.width = width;
  d.levels = levels;
  d.floyd = floyd;
  d.rows = rows;
  if (gamma <= 0.0f) gamma = 1.0f;
  for (int v = 0; v < 256; ++v) {
    const float norm = static_cast<float>(v) / 255.0f;
    float out = 255.0f * std::pow(norm, gamma);
    out = clamp255(out);
    d.gamma[v] = static_cast<uint8_t>(out + 0.5f);
  }
  if (rows != nullptr && width > 0) {
    std::memset(rows, 0, sizeof(float) * 3 * static_cast<size_t>(width));
  }
}

void dither_row(Dither& d, Frame16& f, int y, const uint8_t* luma, int dst_x,
                int count) {
  if (f.gray == nullptr) return;
  if (y < 0 || y >= f.height) return;
  dither_row_impl(d, f.gray + static_cast<size_t>(y) * f.width, f.width,
                  f.height, &f, y, luma, dst_x, count);
}

void dither_row_to(Dither& d, uint8_t* out_row, int out_width,
                   int page_height, int y, const uint8_t* luma, int dst_x,
                   int count) {
  dither_row_impl(d, out_row, out_width, page_height, nullptr, y, luma,
                  dst_x, count);
}

reader_err_t pack_plane_transposed(const uint8_t* logical, int width, int height,
                                   uint8_t* out) {
  if (logical == nullptr || out == nullptr) return READER_ERR_INVALID_ARG;
  if (width <= 0 || height <= 0 || (width % 8) != 0 || (height % 8) != 0) {
    return READER_ERR_INVALID_ARG;
  }
  const int row_bytes = width / 8;
  const int out_row_bytes = height / 8;

  for (int y8 = 0; y8 < out_row_bytes; ++y8) {
    for (int x = 0; x < width; ++x) {
      uint8_t v = 0;
      const uint8_t mask = static_cast<uint8_t>(0x80u >> (x & 7));
      for (int j = 0; j < 8; ++j) {
        const int y = y8 * 8 + j;
        const uint8_t src = logical[static_cast<size_t>(y) * row_bytes + x / 8];
        if ((src & mask) != 0) v = static_cast<uint8_t>(v | (0x80u >> j));
      }
      out[static_cast<size_t>(x) * out_row_bytes + y8] = v;
    }
  }
  return READER_OK;
}

}  // namespace reader::image
