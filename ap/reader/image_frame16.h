#pragma once

// 16 级灰度帧 + 4 个灰阶桶位平面 + 控制器 RAM 顺序打包。
//
// 对应显示通路：frame16 -> epd_display_image_gray4()（擦白 + 4 桶 = 5 次激活）。
// 这里做的两件"省时间"的事：
//   1. 分桶在抖动时顺手完成，显示时不用再对 frame16 做 4 次全帧扫描；
//   2. 位平面打包成 SSD1677 的 RAM 顺序（RAM-Y = 逻辑 x，RAM-X = 逻辑 y/8），
//      显示时直接写，不用再转置。
//
// 纯计算，不依赖 SDK；内存全部由调用方提供（固件走 PSRAM，宿主单测走 vector）。

#include <cstddef>
#include <cstdint>

#include "pal/pal_err.h"

namespace reader::image {

struct Frame16 {
  uint8_t* gray = nullptr;     // width*height，0=黑 15=白
  uint8_t* buckets = nullptr;  // 4 个平面，每个 height*(width/8) 字节，逻辑顺序，0 位=属于该桶
  int width = 0;
  int height = 0;
};

struct Dither16 {
  int width = 0;
  bool floyd = true;
  float* rows = nullptr;   // 3 * width 的误差环，调用方提供
  uint8_t gamma[256] = {};
};

// 填白：gray 全 15，buckets 全 0xFF。
void frame16_clear(Frame16& f);

// gamma_rows 由调用方分配（3 * width 个 float）。gamma <= 0 时按 1.0。
void dither16_init(Dither16& d, int width, bool floyd, float gamma, float* rows);

// 写一行：从 luma 取 count 个亮度，落在 page 的 dst_x 处。y 必须从 0 递增，
// 因为误差要跨行累积（中途重来要重新 dither16_init）。
void dither16_row(Dither16& d, Frame16& f, int y, const uint8_t* luma, int dst_x,
                  int count);

// 写一行到任意目标缓冲：out_width 必须等于 d.width（页面宽度）。只写
// [dst_x, dst_x + count) 区间，区间外由调用方预先填白；不更新灰阶桶平面。
// y 用于误差环，page_height 用于跨行误差的边界判断。JPEG 插图的 16 行
// staging 缓冲用这个入口，避免每行直接写 non-cacheable PSRAM。
void dither16_row_to(Dither16& d, uint8_t* out_row, int out_width,
                     int page_height, int y, const uint8_t* luma, int dst_x,
                     int count);

// 逻辑 1bpp（width/8 字节/行，MSB 在左，1=白）→ SSD1677 RAM 顺序：
// out[x * (height/8) + y/8]，位 0x80>>(y%8)。out 需要 width*(height/8) 字节。
reader_err_t pack_plane_transposed(const uint8_t* logical, int width, int height,
                                   uint8_t* out);

}  // namespace reader::image
