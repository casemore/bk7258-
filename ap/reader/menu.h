#pragma once

#include "pal/pal_err.h"

#include <cstdint>

#include "file_browser.h"
#include "input.h"

namespace reader::ui {

// no sleep: device has only a physical power switch and no wake source
enum class State : uint8_t { MainMenu, FileBrowser, Reader, JumpMenu, ImageViewer, WiFiFileMgr, Settings, About, Error };

// 顺序必须与 render_main_menu() 的 items[] 和 touch::menu_rows() 一致：
// 触摸"点第 N 行"直接把行号 cast 成 MenuItem。
enum class MenuItem : uint8_t { TxtReading, WiFiFileTransfer, Settings, About, Count };

class StateMachine {
 public:
  reader_err_t start();
  void on_input(const input::Event& event);
  State state() const { return state_; }
  MenuItem menu_item() const { return menu_item_; }
  /* 触摸点某一行时直接设定，避免循环发 Down 事件逐项重绘。 */
  void set_menu_item(MenuItem item) { menu_item_ = item; }
  browser::Browser& browser() { return browser_; }
  const browser::Entry* selected_file() const { return browser_.selected_entry(); }
  int reader_page_delta() const { return reader_page_delta_; }
  int take_reader_page_delta() { const int value = reader_page_delta_; reader_page_delta_ = 0; return value; }
  bool take_reader_fast_refresh() { const bool value = reader_fast_refresh_; reader_fast_refresh_ = false; return value; }
  int image_nav_delta() const { return image_nav_delta_; }
  int take_image_nav_delta() { const int value = image_nav_delta_; image_nav_delta_ = 0; return value; }
  int jump_selected() const { return jump_selected_; }
  void set_jump_selected(int n) { jump_selected_ = n; }
  int jump_first() const { return jump_first_; }
  void set_jump_first(int n) { jump_first_ = n; }
  void jump_page_previous(int rows, int item_count);
  void jump_page_next(int rows, int item_count);
  /** 取走跳转菜单确认的**章节下标**（不是页码）；没有待处理的确认时返回 -1。 */
  int take_jump_target_chapter() { const int value = jump_target_chapter_; jump_target_chapter_ = -1; return value; }
  int settings_selected() const { return settings_selected_; }
  void set_settings_selected(int n) { settings_selected_ = n; }
  bool settings_changed() const { return settings_changed_; }
  bool take_settings_changed() { const bool value = settings_changed_; settings_changed_ = false; return value; }

 private:
  void enter(State state);
  void handle_main_menu(const input::Event& event);
  void handle_file_browser(const input::Event& event);
  void handle_reader(const input::Event& event);
  void handle_jump_menu(const input::Event& event);
  void handle_image_viewer(const input::Event& event);
  void handle_wifi_file_mgr(const input::Event& event);
  void handle_settings(const input::Event& event);
  void handle_about(const input::Event& event);

  State state_ = State::MainMenu;
  MenuItem menu_item_ = MenuItem::TxtReading;
  browser::Browser browser_;
  int reader_page_delta_ = 0;
  bool reader_fast_refresh_ = false;
  int image_nav_delta_ = 0;
  int jump_selected_ = 0;
  int jump_first_ = 0;
  /* 跳转菜单确认后待执行的章节下标；-1 表示没有待处理的跳转。 */
  int jump_target_chapter_ = -1;
  int settings_selected_ = 0;
  bool settings_changed_ = false;
};

}  // namespace reader::ui