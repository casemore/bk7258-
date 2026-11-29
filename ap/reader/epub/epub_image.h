#pragma once

#include <cstdint>

#include "pal/pal_err.h"

namespace reader::epub {

// 把缓存里的一张插图渲染成整页 16 级灰度帧（每像素 1 字节，0=黑 15=白）。
//
// JPEG 走 tjpgd 流式解码：按 compute_cover() 的几何选 1/1..1/8 的 IDCT
// 缩放，逐 MCU 行落到 SRAM 条带里，再按目标行做 box 缩放 + 抖动，全程
// 不把整张 JPEG 放进内存。BMP 是缓存阶段筛过的未压缩 1/2/24-bit，直接
// 读进 PSRAM 交给 bmp_decoder（缓存单张上限 8 MiB）。
//
// kind 取 epub_meta.h 的 kImageJpeg / kImageBmp。返回失败时 frame16 内容
// 未定义，调用方应显示占位页而不是把残帧送上屏。
reader_err_t render_image_file(const char* path, uint8_t kind, uint8_t* frame16,
                               int page_width, int page_height, bool floyd,
                               float gamma);

}  // namespace reader::epub
