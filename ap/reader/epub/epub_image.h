#pragma once

#include <cstdint>

#include "image_scale.h"
#include "pal/pal_err.h"

namespace reader::epub {

// 启动固定在 core0 的 JPEG 解码 worker；tjpgd 工作区放在 .dtcm_cpu0。
// 失败时 render_image_file 自动退回当前任务的 SRAM 解码，不影响功能。
reader_err_t image_worker_init();

// 把缓存里的一张插图按 levels（4 或 16）直接抖动成整页灰度帧
// （每像素 1 字节，0=黑 15=白；4 级值域为 0/5/10/15）。
//
// JPEG 走 tjpgd 流式解码：按 compute_fit()（Fill/Contain）的几何选
// 1/1..1/8 的 IDCT 缩放，逐 MCU 行落到 SRAM 条带里，再按目标行做 box
// 缩放 + 抖动，全程不把整张 JPEG 放进内存。BMP 是缓存阶段筛过的未压缩
// 1/2/24-bit，直接读进 PSRAM 交给 bmp_decoder（缓存单张上限 8 MiB）。
//
// kind 取 epub_meta.h 的 kImageJpeg / kImageBmp。fit 控制 Fill（当前填充）
// 或 Contain（缩放、完整显示整张图）。返回失败时 frame16 内容未定义，调用方
// 应显示占位页而不是把残帧送上屏。
reader_err_t render_image_file(const char* path, uint8_t kind, uint8_t* frame16,
                               int page_width, int page_height, int levels,
                               bool floyd, float gamma, image::ImageFit fit);

}  // namespace reader::epub
