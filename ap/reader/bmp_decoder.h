#pragma once

// 支持未压缩的 1-bit / 2-bit / 24-bit BMP，居中裁剪到 480x800。

#include <cstddef>
#include <cstdint>

#include "image_scale.h"
#include "pal/pal_err.h"

namespace reader::bmp {

struct ImageInfo {
  int width = 0;                 // 像素（绝对值）
  int height = 0;                // 像素（符号表示行序）
  uint16_t bpp = 0;              // 1 / 2 / 24
  uint32_t data_offset = 0;      // 像素数据在文件中的偏移
  uint32_t row_size = 0;         // 源图行字节数（含 4 字节对齐填充）
  bool bottom_up = true;         // true：最后一行先存
  uint32_t palette_offset = 0;   // 调色板偏移（1/2 bpp）
  uint16_t palette_entries = 0;  // 调色板项数（0 表示 2^bpp）
};

// 解析头。只接受未压缩的 1/2/24-bit BMP，其它返回 READER_ERR_NOT_SUPPORTED。
reader_err_t parse_header(const uint8_t* data, size_t size, ImageInfo& info);

// 1-bit BMP -> 灰度帧 frame16（每像素 1 字节，0=黑 15=白）。
// 不再输出 1bpp 逻辑帧：所有图像统一走灰度波形通路。
reader_err_t render_1bit(const uint8_t* file, size_t file_size, const ImageInfo& info,
                         uint8_t* frame16, int frame_width, int frame_height,
                         image::ImageFit fit = image::ImageFit::Fill);

// 2-bit BMP -> 2bpp 灰度帧（4 像素/字节，MSB 在前，0=黑 3=白）。
reader_err_t render_2bit(const uint8_t* file, size_t file_size, const ImageInfo& info,
                         uint8_t* frame2, int frame_width, int frame_height,
                         image::ImageFit fit = image::ImageFit::Fill);

// 24-bit BMP -> 按 levels（4/16）直接误差扩散的灰度帧（每像素 1 字节；
// 0=黑 15=白，4 级值域为 0/5/10/15）。
reader_err_t render_24bit_gray(const uint8_t* file, size_t file_size,
                               const ImageInfo& info, uint8_t* frame16,
                               int frame_width, int frame_height, int levels,
                               bool floyd_steinberg, float gamma,
                               image::ImageFit fit = image::ImageFit::Fill);

}  // namespace reader::bmp
