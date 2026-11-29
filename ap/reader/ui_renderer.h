#pragma once

#include "pal/pal_err.h"

#include <cstdint>
#include <string_view>
#include <vector>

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
reader_err_t render_main_menu(Frame frame, int selected_item);
reader_err_t render_indexing_dialog(Frame frame);
reader_err_t render_wifi_file_mgr(Frame frame, std::string_view ssid, std::string_view password, std::string_view ip, bool client_connected, std::string_view status = {});
reader_err_t render_ble_receiver(Frame frame, std::string_view device_name, bool client_connected);
reader_err_t render_file_browser(Frame frame, const std::vector<std::string_view>& names, int selected_item);
reader_err_t render_reader_page(Frame frame, std::string_view path, std::string_view text, int page, int pages);
reader_err_t render_reader_page_gray4(GrayFrame frame, std::string_view path,
                                    std::string_view text, int page, int pages);
reader_err_t render_about_screen(Frame frame, std::string_view version, uint64_t sd_total, uint64_t sd_free);
reader_err_t render_jump_menu(Frame frame, const std::vector<std::string_view>& chapter_titles, int selected_item, int first_visible);
reader_err_t render_settings_menu(Frame frame, int selected_item, font::Face current_face, uint8_t current_size,
                               bool inverted, bool show_progress_bar, bool show_separator,
                               bool reader_gray_antialias, bool image_gray16,
                               bool image_floyd_dither, float image_gamma);

}  // namespace reader::ui
