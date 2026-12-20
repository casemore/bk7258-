#pragma once

#include <cstdint>

#include "image_scale.h"
#include "pal/pal_err.h"

namespace reader::epub {

// progressive JPEG（SOF2 等 tjpgd 不支持的格式）兜底渲染。
// 用 stb_image 解码为 8-bit 灰度，再走 image::render_gray。
// 调用方必须已经分配好 frame16（page_width * page_height）。
reader_err_t render_progressive_jpeg(const char* path, uint8_t* frame16,
                                     int page_width, int page_height, int levels,
                                     bool floyd, float gamma,
                                     image::ImageFit fit = image::ImageFit::Fill);

}  // namespace reader::epub
