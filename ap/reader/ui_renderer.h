#pragma once

#include "pal/pal_err.h"

#include <cstdint>
#include <string_view>
#include <vector>

#include "image_scale.h"
#include "reader_font.h"
#include "shelf.h"
#include "txt_reader.h"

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
void draw_text(Frame frame, int x, int y, std::string_view text);
// battery_label：标题行右侧的电压串（例如 "4.05V"）。传空则右侧留白，
// 便于宿主机测试以及"电池模块不可用"的情况。
reader_err_t render_main_menu(Frame frame, const std::vector<shelf::Item>& books,
                              std::string_view battery_label, unsigned millivolts,
                              std::string_view notice = {});
reader_err_t render_indexing_dialog(Frame frame);
reader_err_t render_wifi_file_mgr(Frame frame, std::string_view ssid, std::string_view password, std::string_view ip, bool client_connected, std::string_view status, bool active);
reader_err_t render_file_browser(Frame frame, const browser::Browser& files);
// `epub_markers` must be true for a page read out of an EPUB text cache: such a
// page starts with invisible structural marker lines (0x0C chapter / 0x0E image)
// that the paginator that produced the page index already consumed. Laying the
// page out with markers disabled turns those bytes into visible glyphs, which
// costs one to three line starts and pushes real text past the bottom of the
// page -- it is then silently dropped, because the page is only ever asked for
// the bytes [offsets[N], offsets[N+1]) and nothing re-draws the overflow.
// 阅读页只走 2bpp TextAA 灰阶渲染；1bpp 整页渲染路径已删除。
reader_err_t render_reader_page_gray4(GrayFrame frame, std::string_view title,
                                    std::string_view text, int page, int pages,
                                    bool epub_markers = false, std::string_view chapter = {});

// UI uses the mono frame plus a synchronized TextAA plane for text and art.
void set_ui_gray_target(GrayFrame* target);
GrayFrame* ui_gray_target();
reader_err_t render_about_screen(Frame frame, std::string_view version, uint64_t sd_total, uint64_t sd_free);
reader_err_t render_jump_menu(Frame frame, const std::vector<text::Chapter>& chapters, int current, int first_visible, std::string_view title);
reader_err_t render_settings_menu(Frame frame, int category);

}  // namespace reader::ui
