#pragma once

#include "image_scale.h"
#include "pal/pal_err.h"


namespace reader::display {

// 文件浏览器里打开的图片（JPEG / 24-bit BMP）的图片灰度。
bool image_gray16();
reader_err_t toggle_image_gray16();

// 小说（EPUB）里的插图灰度，与文件浏览器图片独立设置。
bool epub_image_gray16();
reader_err_t toggle_epub_image_gray16();

// 文件浏览器里打开的一般图片（JPEG / BMP）的显示方式。
// 默认 Fill = 当前填充；Contain = 缩放保证整张图完整显示。
reader::image::ImageFit image_fit();
reader_err_t toggle_image_fit();

// 小说（EPUB）内插图的显示方式，与文件浏览器图片独立设置。
reader::image::ImageFit epub_image_fit();
reader_err_t toggle_epub_image_fit();

// Image error diffusion: false=Atkinson, true=Floyd-Steinberg.
bool image_floyd_dither();
reader_err_t toggle_image_floyd_dither();

// Image display gamma exponent. 1.0 is a linear quantizer; larger values
// darken midtones. Confirm in the settings menu cycles it by 0.2.
float image_gamma();
reader_err_t cycle_image_gamma();

// Load the persistent black/white inversion preference. Defaults to normal
// black text on a white background when no preference has been saved.
reader_err_t init();

// 灰度抗锯齿（TextAA）现在是唯一文字刷新路径，不再是可切换设置。

bool inverted();
reader_err_t set_inverted(bool enabled);
reader_err_t toggle_inverted();

// Reader status bar visibility (page number + progress dots).
bool show_progress_bar();
reader_err_t set_show_progress_bar(bool enabled);
reader_err_t toggle_show_progress_bar();

// Returns the pixel height available for text layout. When the progress
// bar is hidden the bottom margin is reclaimed so text fills the screen.
int text_layout_height();

// Separator line above the page number in the reader.
bool show_separator();
reader_err_t set_show_separator(bool enabled);
reader_err_t toggle_show_separator();

}  // namespace reader::display
