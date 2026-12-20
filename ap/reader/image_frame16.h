#pragma once

// 4/16 级灰度帧 + 4 个灰阶桶位平面 + 控制器 RAM 顺序打包。
//
// 对应显示通路：frame16 -> epd_display_image_gray4()（单次激活 X4 factory 波形）
// 或 epd_display_gray16()。抖动直接按目标级数（4 或 16）做误差扩散：
//   16 级：gray 存 0..15；
//   4 级：gray 只出现 0/5/10/15，按 >>2 分桶后正好是 4 级。
// 位平面打包成 SSD1677 的 RAM 顺序（RAM-Y = 逻辑 x，RAM-X = 逻辑 y/8），
// 显示时直接写，不用再转置。
//
// 纯计算，不依赖 SDK；内存全部由调用方提供（固件走 PSRAM，宿主单测走 vector）。

#include <cstddef>
#include <cstdint>

#include "pal/pal_err.h"

namespace reader::image {

struct Frame16 {
  uint8_t* gray = nullptr;     // width*height，0=黑 15=白；4 级时存 0/5/10/15
  uint8_t* buckets = nullptr;  // 4 个平面，每个 height*(width/8) 字节，逻辑顺序，0 位=属于该桶
  int width = 0;
  int height = 0;
};

struct Dither {
  int width = 0;
  int levels = 16;         // 4 或 16：误差扩散直接量化的目标级数
  bool floyd = true;
  float* rows = nullptr;   // 3 * width 的误差环，调用方提供
  uint8_t gamma[256] = {};
};

// 填白：gray 全 15，buckets 全 0xFF。
void frame16_clear(Frame16& f);

// gamma_rows 由调用方分配（3 * width 个 float）。gamma <= 0 时按 1.0。
// levels 为 4 或 16。
void dither_init(Dither& d, int width, int levels, bool floyd, float gamma,
                 float* rows);

// 写一行：从 luma 取 count 个亮度，落在 page 的 dst_x 处。y 必须从 0 递增，
// 因为误差要跨行累积（中途重来要重新 dither_init）。
void dither_row(Dither& d, Frame16& f, int y, const uint8_t* luma, int dst_x,
                int count);

// 写一行到任意目标缓冲：out_width 必须等于 d.width（页面宽度）。只写
// [dst_x, dst_x + count) 区间，区间外由调用方预先填白；不更新灰阶桶平面。
// y 用于误差环，page_height 用于跨行误差的边界判断。JPEG 插图的 16 行
// staging 缓冲用这个入口，避免每行直接写 non-cacheable PSRAM。
void dither_row_to(Dither& d, uint8_t* out_row, int out_width,
                   int page_height, int y, const uint8_t* luma, int dst_x,
                   int count);

// 逻辑 1bpp（width/8 字节/行，MSB 在左，1=白）→ SSD1677 RAM 顺序：
// out[x * (height/8) + y/8]，位 0x80>>(y%8)。out 需要 width*(height/8) 字节。
reader_err_t pack_plane_transposed(const uint8_t* logical, int width, int height,
                                   uint8_t* out);

}  // namespace reader::image
