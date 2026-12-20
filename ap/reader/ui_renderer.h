#pragma once

#include "pal/pal_err.h"

#include <cstdint>
#include <string_view>
#include <vector>

#include "image_scale.h"
#include "reader_font.h"

namespace reader::ui {

struct Frame {
  uint8_t* pixels;
  int width;
  int height;
  int stride;
};

struct GrayFrame {
  uint8_t* pixels;
  int width;
  int height;
  int stride;  // bytes per row, width / 4
};

void clear(Frame frame, bool white = true);
void draw_text(Frame frame, int x, int y, std::string_view text, bool inverted = false);
// battery_label：标题行右侧的电压串（例如 "4.05V"）。传空则右侧留白，
// 便于宿主机测试以及"电池模块不可用"的情况。
reader_err_t render_main_menu(Frame frame, int selected_item,
                              std::string_view battery_label = {});
reader_err_t render_indexing_dialog(Frame frame);
reader_err_t render_wifi_file_mgr(Frame frame, std::string_view ssid, std::string_view password, std::string_view ip, bool client_connected, std::string_view status = {});
reader_err_t render_file_browser(Frame frame, const std::vector<std::string_view>& names, int first_item);
// `epub_markers` must be true for a page read out of an EPUB text cache: such a
// page starts with invisible structural marker lines (0x0C chapter / 0x0E image)
// that the paginator that produced the page index already consumed. Laying the
// page out with markers disabled turns those bytes into visible glyphs, which
// costs one to three line starts and pushes real text past the bottom of the
// page -- it is then silently dropped, because the page is only ever asked for
// the bytes [offsets[N], offsets[N+1]) and nothing re-draws the overflow.
// 阅读页只走 2bpp TextAA 灰阶渲染；1bpp 整页渲染路径已删除。
reader_err_t render_reader_page_gray4(GrayFrame frame, std::string_view path,
                                    std::string_view text, int page, int pages,
                                    bool epub_markers = false);

// UI 文字灰阶叠加层。nullptr = 不写灰阶（UI 走单色路径）。
//
// UI 图形（圆角框/分隔线/图标）本来就是纯黑白，留在 1bpp 的 Frame 里；文字的
// 灰阶信息单独画到一个 2bpp 叠加层。上屏时两层合成 TextAA 输入（见
// epd_display_textaa_dual），render_* 函数一行都不用改 —— 只有文字绘制
// 函数多写一个缓冲。
//
// app.cpp 在 render_current() 开头设置、渲染结束后清空。
void set_ui_gray_target(GrayFrame* target);
GrayFrame* ui_gray_target();
reader_err_t render_about_screen(Frame frame, std::string_view version, uint64_t sd_total, uint64_t sd_free);
reader_err_t render_jump_menu(Frame frame, const std::vector<std::string_view>& chapter_titles, int selected_item, int first_visible);
// category < 0 画分类列表（阅读/图片/显示）；0..2 画进入后的选项页。
reader_err_t render_settings_menu(Frame frame, int category, int selected_item,
                               font::Face current_face, uint8_t current_size,
                               bool inverted, bool show_progress_bar, bool show_separator,
                               bool image_gray16, bool epub_image_gray16,
                               image::ImageFit image_fit,
                               image::ImageFit epub_image_fit,
                               bool image_floyd_dither, float image_gamma);

}  // namespace reader::ui
