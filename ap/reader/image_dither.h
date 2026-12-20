#pragma once

//
// 用行回调而不是整幅浮点图：源图按行取亮度，误差也只保留 3 行，
// 480x800 的图只占约 5.8 KB 临时内存。

#include <cstdint>

#include "image_scale.h"
#include "pal/pal_err.h"

namespace reader::image {

// 亮度行提供者。callback 把源图 (src_x, src_y) 起 count 个像素的亮度
// 填进 dst[0..count-1]，值域 0..255。src_y 是自上而下的逻辑行号，
// 行序转换（例如 BMP 的 bottom-up）由回调自己处理。
struct LumaRowSource {
  void* ctx = nullptr;
  void (*load)(void* ctx, int src_x, int src_y, int count, float* dst) = nullptr;
};

// 把源图渲染到 frame_width x frame_height 的灰度帧，按 levels（4 或 16）
// 直接做误差扩散。frame16 每像素 1 字节，0=黑 15=白；4 级时只写 0/5/10/15。
// 源图以外的区域保持白色（15）。
// cover == nullptr：旧的居中裁剪路径（不缩放）。
// cover != nullptr：按 cover（compute_fill/compute_contain）给出的裁剪、
// 缩放和落点渲染；缩小用 2D box 平均，绝不放大。
// floyd_steinberg=false 用 Atkinson，true 用 Floyd-Steinberg；
// gamma 在量化前作用到亮度上。
reader_err_t render_gray(const LumaRowSource& source, int src_width, int src_height,
                         uint8_t* frame16, int frame_width, int frame_height,
                         int levels, bool floyd_steinberg, float gamma,
                         bool clear_output = true, const Cover* cover = nullptr);

}  // namespace reader::image
