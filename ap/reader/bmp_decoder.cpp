// BMP 解码 —— 移植自 /home/mixpaff/READER/main/bmp_decoder.cpp。

#include "bmp_decoder.h"

#include <algorithm>
#include <cinttypes>
#include <cstdint>
#include <cstring>

#include "image_dither.h"
#include "pal/pal_log.h"

namespace reader::bmp {
namespace {

constexpr char TAG[] = "bmp";

// BMP 文件头偏移。
constexpr size_t FH_TYPE = 0;       // 2 字节 'BM'
constexpr size_t FH_OFF_BITS = 10;  // 4 字节：像素数据偏移

// DIB 头偏移（BITMAPINFOHEADER）。
constexpr size_t DH_SIZE = 14;       // 4 字节：头长度
constexpr size_t DH_WIDTH = 18;      // 4 字节：宽
constexpr size_t DH_HEIGHT = 22;     // 4 字节：高（正数 = bottom-up）
constexpr size_t DH_PLANES = 26;     // 2 字节：planes（必须 1）
constexpr size_t DH_BIT_COUNT = 28;  // 2 字节：每像素位数
constexpr size_t DH_COMPRESS = 30;   // 4 字节：压缩方式（0 = BI_RGB）
constexpr size_t DH_CLR_USED = 46;   // 4 字节：调色板项数

uint32_t bmp_row_size(int width, uint16_t bpp) {
  return ((static_cast<uint32_t>(width) * bpp + 31) / 32) * 4;
}

// BT.601 亮度：L = 0.299R + 0.587G + 0.114B。调色板项格式为 B,G,R,reserved。
uint8_t palette_luminance(const uint8_t* palette, int index) {
  const uint8_t* entry = palette + index * 4;
  return static_cast<uint8_t>(
      (299U * entry[2] + 587U * entry[1] + 114U * entry[0]) / 1000U);
}

uint8_t rgb_luminance(const uint8_t* pixel) {
  return static_cast<uint8_t>(
      (299U * pixel[2] + 587U * pixel[1] + 114U * pixel[0]) / 1000U);
}

void set_gray2(uint8_t* frame2, int x, int y, int frame_width, uint8_t gray) {
  const size_t byte_idx = static_cast<size_t>(y) * (static_cast<size_t>(frame_width) / 4) +
                          static_cast<size_t>(x / 4);
  const int shift = 6 - 2 * (x % 4);
  frame2[byte_idx] = (frame2[byte_idx] & static_cast<uint8_t>(~(0x03 << shift))) |
                     static_cast<uint8_t>((gray & 0x03) << shift);
}

void set_pixel1(uint8_t* frame, int x, int y, int stride, bool black) {
  uint8_t& byte = frame[y * stride + x / 8];
  const uint8_t mask = static_cast<uint8_t>(0x80 >> (x % 8));
  if (black) byte &= static_cast<uint8_t>(~mask);
  else byte |= mask;
}

struct BmpLumaContext {
  const uint8_t* pixel_data;
  uint32_t row_size;
  int src_height;
  bool bottom_up;
};

// 抖动助手给的是自上而下的逻辑坐标；BMP 可能 bottom-up 存储。
void load_bmp_luma_row(void* raw, int src_x, int src_y, int count, float* dst) {
  const auto* ctx = static_cast<const BmpLumaContext*>(raw);
  const int file_y = ctx->bottom_up ? (ctx->src_height - 1 - src_y) : src_y;
  const uint8_t* src_row = ctx->pixel_data + static_cast<size_t>(file_y) * ctx->row_size;
  for (int x = 0; x < count; ++x) {
    dst[x] = rgb_luminance(src_row + static_cast<size_t>(src_x + x) * 3);
  }
}

}  // namespace

reader_err_t parse_header(const uint8_t* data, size_t size, ImageInfo& info) {
  if (data == nullptr || size < 54) {
    PAL_LOGE(TAG, "BMP data too small: %zu bytes (need >= 54)", size);
    return READER_ERR_INVALID_SIZE;
  }
  if (data[FH_TYPE] != 'B' || data[FH_TYPE + 1] != 'M') {
    PAL_LOGE(TAG, "not a BMP file (bad magic)");
    return READER_ERR_NOT_SUPPORTED;
  }

  uint32_t dib_size;
  std::memcpy(&dib_size, data + DH_SIZE, sizeof(dib_size));
  if (dib_size < 40) {
    PAL_LOGE(TAG, "unsupported DIB header size: %" PRIu32, dib_size);
    return READER_ERR_NOT_SUPPORTED;
  }

  int32_t width, height;
  std::memcpy(&width, data + DH_WIDTH, sizeof(width));
  std::memcpy(&height, data + DH_HEIGHT, sizeof(height));
  if (width <= 0 || height == 0) {
    PAL_LOGE(TAG, "invalid BMP dimensions: %" PRId32 " x %" PRId32, width, height);
    return READER_ERR_INVALID_ARG;
  }

  uint16_t planes;
  std::memcpy(&planes, data + DH_PLANES, sizeof(planes));
  if (planes != 1) {
    PAL_LOGE(TAG, "invalid BMP planes: %u", planes);
    return READER_ERR_NOT_SUPPORTED;
  }

  uint16_t bpp;
  std::memcpy(&bpp, data + DH_BIT_COUNT, sizeof(bpp));
  if (bpp != 1 && bpp != 2 && bpp != 24) {
    PAL_LOGE(TAG, "unsupported BMP bpp: %u (only 1, 2, 24)", bpp);
    return READER_ERR_NOT_SUPPORTED;
  }

  uint32_t compression;
  std::memcpy(&compression, data + DH_COMPRESS, sizeof(compression));
  if (compression != 0) {
    PAL_LOGE(TAG, "unsupported BMP compression: %" PRIu32 " (only BI_RGB=0)",
             compression);
    return READER_ERR_NOT_SUPPORTED;
  }

  uint32_t data_offset;
  std::memcpy(&data_offset, data + FH_OFF_BITS, sizeof(data_offset));
  if (data_offset >= size) {
    PAL_LOGE(TAG, "BMP data offset %" PRIu32 " exceeds file size %zu", data_offset, size);
    return READER_ERR_INVALID_SIZE;
  }

  if (bpp <= 2) {
    uint32_t colors_used = 0;
    std::memcpy(&colors_used, data + DH_CLR_USED, sizeof(colors_used));
    if (colors_used == 0) colors_used = 1u << bpp;
    const uint32_t palette_size = colors_used * 4;
    const uint32_t palette_offset = 14 + dib_size;
    if (palette_offset + palette_size > data_offset) {
      PAL_LOGE(TAG, "BMP palette extends past data offset");
      return READER_ERR_INVALID_SIZE;
    }
    info.palette_offset = palette_offset;
    info.palette_entries = static_cast<uint16_t>(colors_used);
  }

  info.width = static_cast<int>(width);
  info.height = static_cast<int>(height < 0 ? -height : height);
  info.bpp = bpp;
  info.data_offset = data_offset;
  info.row_size = bmp_row_size(info.width, bpp);
  info.bottom_up = (height > 0);
  return READER_OK;
}

reader_err_t render_1bit(const uint8_t* file, size_t file_size, const ImageInfo& info,
                         uint8_t* frame, int frame_width, int frame_height) {
  (void)file_size;
  if (file == nullptr || frame == nullptr) return READER_ERR_INVALID_ARG;
  if (info.bpp != 1) return READER_ERR_INVALID_ARG;

  const int stride = frame_width / 8;
  std::memset(frame, 0xff, static_cast<size_t>(stride) * frame_height);

  const uint8_t* palette = info.palette_entries > 0 ? file + info.palette_offset : nullptr;
  bool palette_0_black = true;
  if (palette != nullptr) {
    const uint8_t lum0 = palette_luminance(palette, 0);
    const uint8_t lum1 = palette_luminance(palette, 1);
    palette_0_black = (lum0 < lum1);
  }

  const int src_w = info.width;
  const int src_h = info.height;
  const int offset_x = std::max(0, (frame_width - src_w) / 2);
  const int offset_y = std::max(0, (frame_height - src_h) / 2);
  const int crop_x = std::max(0, (src_w - frame_width) / 2);
  const int crop_y = std::max(0, (src_h - frame_height) / 2);
  const int copy_w = std::min(src_w, frame_width);
  const int copy_h = std::min(src_h, frame_height);

  const uint8_t* pixel_data = file + info.data_offset;
  for (int y = 0; y < copy_h; ++y) {
    const int src_y = info.bottom_up ? (src_h - 1 - (crop_y + y)) : (crop_y + y);
    const uint8_t* src_row = pixel_data + static_cast<size_t>(src_y) * info.row_size;
    const int dst_y = offset_y + y;
    for (int x = 0; x < copy_w; ++x) {
      const int src_x = crop_x + x;
      const bool bit = (src_row[src_x / 8] >> (7 - (src_x % 8))) & 1;
      const bool is_black = palette_0_black ? (bit == 0) : (bit == 1);
      set_pixel1(frame, offset_x + x, dst_y, stride, is_black);
    }
  }
  return READER_OK;
}

reader_err_t render_2bit(const uint8_t* file, size_t file_size, const ImageInfo& info,
                         uint8_t* frame2, int frame_width, int frame_height) {
  (void)file_size;
  if (file == nullptr || frame2 == nullptr) return READER_ERR_INVALID_ARG;
  if (info.bpp != 2) return READER_ERR_INVALID_ARG;

  const size_t frame2_size = static_cast<size_t>(frame_width) * frame_height / 4;
  std::memset(frame2, 0, frame2_size);  // 0 = 黑

  const uint8_t* palette = file + info.palette_offset;
  uint8_t gray_map[4] = {0, 0, 0, 0};
  for (int i = 0; i < 4 && i < static_cast<int>(info.palette_entries); ++i) {
    const uint8_t lum = palette_luminance(palette, i);
    gray_map[i] = static_cast<uint8_t>(std::min(3, static_cast<int>(lum * 4 / 256)));
  }

  const int src_w = info.width;
  const int src_h = info.height;
  const int offset_x = std::max(0, (frame_width - src_w) / 2);
  const int offset_y = std::max(0, (frame_height - src_h) / 2);
  const int crop_x = std::max(0, (src_w - frame_width) / 2);
  const int crop_y = std::max(0, (src_h - frame_height) / 2);
  const int copy_w = std::min(src_w, frame_width);
  const int copy_h = std::min(src_h, frame_height);

  const uint8_t* pixel_data = file + info.data_offset;
  for (int y = 0; y < copy_h; ++y) {
    const int src_y = info.bottom_up ? (src_h - 1 - (crop_y + y)) : (crop_y + y);
    const uint8_t* src_row = pixel_data + static_cast<size_t>(src_y) * info.row_size;
    const int dst_y = offset_y + y;
    for (int x = 0; x < copy_w; ++x) {
      const int src_x = crop_x + x;
      const int bit_pos = 6 - 2 * (src_x % 4);
      const uint8_t index = (src_row[src_x / 4] >> bit_pos) & 0x03;
      set_gray2(frame2, offset_x + x, dst_y, frame_width, gray_map[index]);
    }
  }
  return READER_OK;
}

reader_err_t render_24bit_gray16(const uint8_t* file, size_t file_size,
                                 const ImageInfo& info, uint8_t* frame16,
                                 int frame_width, int frame_height,
                                 bool floyd_steinberg, float gamma) {
  (void)file_size;
  if (file == nullptr || frame16 == nullptr) return READER_ERR_INVALID_ARG;
  if (info.bpp != 24) return READER_ERR_INVALID_ARG;
  if (gamma <= 0.0f) return READER_ERR_INVALID_ARG;

  BmpLumaContext ctx{file + info.data_offset, info.row_size, info.height, info.bottom_up};
  const reader::image::LumaRowSource source{&ctx, load_bmp_luma_row};
  return reader::image::render_gray16(source, info.width, info.height, frame16,
                                      frame_width, frame_height, floyd_steinberg, gamma);
}

}  // namespace reader::bmp
