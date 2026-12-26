#include "menu.h"

#include <algorithm>

#include "config.h"
#include "display_settings.h"
#include "pal/pal_log.h"
#include "font_settings.h"
#include "reader_font.h"
#include "touch/hit_test.h"

namespace reader::ui {
namespace {
constexpr char TAG[] = "ui";

bool is(input::Button button, input::EventType type, const input::Event& event) {
  return event.button == button && event.type == type;
}
}

reader_err_t StateMachine::start() {
  state_ = State::MainMenu;
  menu_item_ = MenuItem::TxtReading;
  settings_selected_ = 0;
  settings_category_ = -1;
  PAL_LOGI(TAG, "state=main menu");
  return READER_OK;
}

void StateMachine::enter(State state) {
  if (state == State::FileBrowser) browser_.restore_listing(reader::touch::list_rows());
  state_ = state;
  if (state == State::JumpMenu) {
    jump_target_chapter_ = -1;
    jump_selected_ = 0;
    jump_first_ = 0;
  }
  if (state == State::Settings) {
    settings_category_ = -1;
    settings_selected_ = 0;
  }
  PAL_LOGI(TAG, "state=%u", static_cast<unsigned>(state));
}

void StateMachine::on_input(const input::Event& event) {
  // Only top-level pages have tabs. All transitions still pass through
  // app::dispatch, including stopping the AP before scanning uploaded files.
  if (state_ == State::MainMenu || state_ == State::FileBrowser ||
      state_ == State::WiFiFileMgr || (state_ == State::Settings && settings_category_ < 0)) {
    switch (event.type) {
      case input::EventType::TouchHome: enter(State::MainMenu); return;
      case input::EventType::TouchShelf:
        browser_.open(SD_MOUNT_POINT);
        enter(State::FileBrowser);
        return;
      case input::EventType::TouchWifi: enter(State::WiFiFileMgr); return;
      case input::EventType::TouchSettings: enter(State::Settings); return;
      case input::EventType::TouchResume:
        if (state_ == State::MainMenu && selected_file() &&
            (selected_file()->kind == browser::EntryKind::TextFile ||
             selected_file()->kind == browser::EntryKind::EpubFile)) enter(State::Reader);
        return;
      default: break;
    }
  }
  switch (state_) {
    case State::MainMenu: handle_main_menu(event); break;
    case State::FileBrowser: handle_file_browser(event); break;
    case State::Reader: handle_reader(event); break;
    case State::JumpMenu: handle_jump_menu(event); break;
    case State::ImageViewer: handle_image_viewer(event); break;
    case State::WiFiFileMgr: handle_wifi_file_mgr(event); break;
    case State::Settings: handle_settings(event); break;
    case State::About: handle_about(event); break;
    default: break;
  }
}

void StateMachine::handle_main_menu(const input::Event& event) {
  if (is(input::Button::Up, input::EventType::Release, event)) {
    const auto value = static_cast<unsigned>(menu_item_);
    menu_item_ = static_cast<MenuItem>((value + static_cast<unsigned>(MenuItem::Count) - 1) % static_cast<unsigned>(MenuItem::Count));
    PAL_LOGI(TAG, "main menu selection=%u", static_cast<unsigned>(menu_item_));
  } else if (is(input::Button::Down, input::EventType::Release, event)) {
    const auto value = static_cast<unsigned>(menu_item_);
    menu_item_ = static_cast<MenuItem>((value + 1) % static_cast<unsigned>(MenuItem::Count));
    PAL_LOGI(TAG, "main menu selection=%u", static_cast<unsigned>(menu_item_));
  } else if (is(input::Button::Confirm, input::EventType::Release, event)) {
    if (menu_item_ == MenuItem::TxtReading) {
      /* 主菜单是文件的“根入口”：每次从这里进入都回到 SD 根目录。
       * 从阅读页/图片查看器返回文件浏览时有意保留当前目录（方便换书），
       * 但浏览器里没有返回上一级的按键；如果这里不重置，进过一次子目录
       * 后就再也选不到其它目录了。 */
      const reader_err_t result = browser_.open(SD_MOUNT_POINT);
      if (result != READER_OK)
        PAL_LOGW(TAG, "cannot open SD root: %s", reader_err_name(result));
      enter(State::FileBrowser);
    }
    else if (menu_item_ == MenuItem::WiFiFileTransfer) enter(State::WiFiFileMgr);
    else if (menu_item_ == MenuItem::Settings) enter(State::Settings);
    else if (menu_item_ == MenuItem::About) enter(State::About);
  }
}

void StateMachine::handle_settings(const input::Event& event) {
  const int row_count = settings_page_row_count(settings_category_);
  if (is(input::Button::Up, input::EventType::Release, event)) {
    settings_selected_ = ((settings_selected_ + row_count) - 1) % row_count;
    PAL_LOGI(TAG, "settings selection=%d", settings_selected_);
  } else if (is(input::Button::Down, input::EventType::Release, event)) {
    settings_selected_ = (settings_selected_ + 1) % row_count;
    PAL_LOGI(TAG, "settings selection=%d", settings_selected_);
  } else if (is(input::Button::Confirm, input::EventType::LongPress, event)) {
    if (settings_category_ >= 0) {
      // 子页返回分类列表，光标停在刚退出的分类上。
      settings_selected_ = settings_category_;
      settings_category_ = -1;
      PAL_LOGI(TAG, "settings back to categories");
    } else {
      settings_selected_ = 0;
      enter(State::MainMenu);
    }
  } else if (is(input::Button::Confirm, input::EventType::Release, event)) {
    if (settings_category_ < 0) {
      if (settings_selected_ == static_cast<int>(SettingsCategory::About)) {
        enter(State::About);
        return;
      }
      if (settings_selected_ >= 0 && settings_selected_ < settings_category_count()) {
        settings_category_ = settings_selected_;
        settings_selected_ = 0;
        PAL_LOGI(TAG, "settings enter category=%d", settings_category_);
      }
      return;
    }
    const SettingsCategory category =
        static_cast<SettingsCategory>(settings_category_);
    if (category == SettingsCategory::Reading) {
      if (settings_selected_ == 1) {
        const auto result = font::cycle_size();
        if (result != READER_OK && result != READER_ERR_NOT_FOUND)
          PAL_LOGW(TAG, "cannot load native reading size: %s", reader_err_name(result));
      } else if (settings_selected_ == 0) {
        const auto result = font::select_next_font();
        if (result == READER_OK) {
          PAL_LOGI(TAG, "settings: selected font %s (%u bpp)", font::current_font_name(),
                   static_cast<unsigned>(font::body_font_bpp()));
          if (!font::body_font_is_gray4()) {
            PAL_LOGW(TAG, "selected font has no gray coverage; TextAA will render it as mono");
          }
        } else {
          PAL_LOGW(TAG, "settings: failed to select next font: %s", reader_err_name(result));
        }
      }
    } else if (category == SettingsCategory::Image) {
      if (settings_selected_ == 0) {
        const reader_err_t result = display::toggle_image_gray16();
        if (result == READER_OK) {
          PAL_LOGI(TAG, "settings: image_gray16=%d", display::image_gray16());
        }
      } else if (settings_selected_ == 1) {
        const reader_err_t result = display::toggle_epub_image_gray16();
        if (result == READER_OK) {
          PAL_LOGI(TAG, "settings: epub_image_gray16=%d",
                   display::epub_image_gray16());
        }
      } else if (settings_selected_ == 2) {
        const reader_err_t result = display::toggle_image_fit();
        if (result == READER_OK) {
          PAL_LOGI(TAG, "settings: image_fit=%s",
                   display::image_fit() == reader::image::ImageFit::Contain
                       ? "contain" : "fill");
        } else {
          PAL_LOGW(TAG, "settings: failed to toggle image fit: %s",
                   reader_err_name(result));
        }
      } else if (settings_selected_ == 3) {
        const reader_err_t result = display::toggle_epub_image_fit();
        if (result == READER_OK) {
          PAL_LOGI(TAG, "settings: epub_image_fit=%s",
                   display::epub_image_fit() == reader::image::ImageFit::Contain
                       ? "contain" : "fill");
        } else {
          PAL_LOGW(TAG, "settings: failed to toggle epub image fit: %s",
                   reader_err_name(result));
        }
      } else if (settings_selected_ == 4) {
        const reader_err_t result = display::toggle_image_floyd_dither();
        if (result == READER_OK) {
          PAL_LOGI(TAG, "settings: image dither=%s",
                   display::image_floyd_dither() ? "Floyd-Steinberg" : "Atkinson");
        } else {
          PAL_LOGW(TAG, "settings: failed to toggle image dither: %s",
                   reader_err_name(result));
        }
      } else if (settings_selected_ == 5) {
        // Cycle image gamma 1.0 -> 3.0 in 0.2 steps, wrapping back to 1.0.
        const reader_err_t result = display::cycle_image_gamma();
        if (result == READER_OK) {
          PAL_LOGI(TAG, "settings: image gamma=%.1f", display::image_gamma());
        } else {
          PAL_LOGW(TAG, "settings: failed to cycle image gamma: %s", reader_err_name(result));
        }
      }
    } else if (category == SettingsCategory::Display) {
      if (settings_selected_ == 0) {
        const reader_err_t result = display::toggle_inverted();
        if (result == READER_OK) {
          PAL_LOGI(TAG, "settings: inverted=%d", display::inverted());
        } else {
          PAL_LOGW(TAG, "settings: failed to toggle inversion: %s", reader_err_name(result));
        }
      } else if (settings_selected_ == 1) {
        const reader_err_t result = display::toggle_show_progress_bar();
        if (result == READER_OK) {
          PAL_LOGI(TAG, "settings: progress_bar=%d", display::show_progress_bar());
        } else {
          PAL_LOGW(TAG, "settings: failed to toggle progress bar: %s", reader_err_name(result));
        }
      } else if (settings_selected_ == 2) {
        const reader_err_t result = display::toggle_show_separator();
        if (result == READER_OK) {
          PAL_LOGI(TAG, "settings: separator=%d", display::show_separator());
        } else {
          PAL_LOGW(TAG, "settings: failed to toggle separator: %s", reader_err_name(result));
        }
      }
    }
  }
}

void StateMachine::handle_file_browser(const input::Event& event) {
  if (is(input::Button::Up, input::EventType::Release, event)) {
    browser_.select_previous();
    browser_.ensure_selected_visible(reader::touch::list_rows());
  } else if (is(input::Button::Down, input::EventType::Release, event)) {
    browser_.select_next();
    browser_.ensure_selected_visible(reader::touch::list_rows());
  } else if (is(input::Button::Confirm, input::EventType::LongPress, event)) {
    /* 返回上一级目录。parent() 在 SD 根目录返回 READER_ERR_INVALID_STATE，
     * 只有那时（以及上一级打不开）才回主菜单 —— 否则进过子目录就再也退不出来。 */
    if (browser_.parent() != READER_OK) enter(State::MainMenu);
  } else if (is(input::Button::Confirm, input::EventType::Release, event)) {
    const browser::Entry* selected = browser_.selected_entry();
    if (selected != nullptr && selected->kind == browser::EntryKind::Directory) {
      if (browser_.enter_selected() != READER_OK) PAL_LOGW(TAG, "cannot enter selected directory");
    } else if (selected != nullptr) {
      if (selected->kind == browser::EntryKind::TextFile) {
        /* name 是 UTF-8；path 是 FatFs 的 GBK 字节，只用于实际打开。 */
        PAL_LOGI(TAG, "selected TXT file: %s", selected->name.c_str());
        enter(State::Reader);
      } else if (selected->kind == browser::EntryKind::EpubFile) {
        PAL_LOGI(TAG, "selected EPUB file: %s", selected->name.c_str());
        enter(State::Reader);
      } else if (selected->kind == browser::EntryKind::BmpFile) {
        PAL_LOGI(TAG, "selected BMP file: %s", selected->name.c_str());
        enter(State::ImageViewer);
      } else if (selected->kind == browser::EntryKind::JpegFile) {
        PAL_LOGI(TAG, "selected JPEG file: %s", selected->name.c_str());
        enter(State::ImageViewer);
      }
    }
  }
}

void StateMachine::handle_reader(const input::Event& event) {
  if (is(input::Button::Confirm, input::EventType::TouchPagePrevious, event)) {
    reader_page_delta_ = -1;
    PAL_LOGI(TAG, "reader previous page");
  } else if (is(input::Button::Confirm, input::EventType::TouchPageNext, event)) {
    reader_page_delta_ = 1;
    PAL_LOGI(TAG, "reader next page");
  } else if (is(input::Button::Confirm, input::EventType::TouchOpenJump, event)) {
    enter(State::JumpMenu);
  } else if (is(input::Button::Confirm, input::EventType::TouchExit, event)) {
    enter(State::FileBrowser);
  }
}

void StateMachine::handle_jump_menu(const input::Event& event) {
  constexpr int kVisibleRows = CHAPTER_VISIBLE_ROWS;
  constexpr int kLongJump = 4;

  if (is(input::Button::Up, input::EventType::Release, event)) {
    if (jump_selected_ > 0) --jump_selected_;
    if (jump_selected_ < jump_first_) jump_first_ = jump_selected_;
    PAL_LOGI(TAG, "jump menu selection=%d", jump_selected_);
  } else if (is(input::Button::Down, input::EventType::Release, event)) {
    ++jump_selected_;
    if (jump_selected_ >= jump_first_ + kVisibleRows) jump_first_ = jump_selected_ - kVisibleRows + 1;
    PAL_LOGI(TAG, "jump menu selection=%d", jump_selected_);
  } else if (is(input::Button::Up, input::EventType::LongPress, event) ||
             is(input::Button::Up, input::EventType::LongPressRepeat, event)) {
    if (jump_selected_ > 0) {
      jump_selected_ = std::max(0, jump_selected_ - kLongJump);
    }
    if (jump_selected_ < jump_first_) jump_first_ = jump_selected_;
    PAL_LOGI(TAG, "jump menu selection=%d (long up)", jump_selected_);
  } else if (is(input::Button::Down, input::EventType::LongPress, event) ||
             is(input::Button::Down, input::EventType::LongPressRepeat, event)) {
    jump_selected_ += kLongJump;
    if (jump_selected_ >= jump_first_ + kVisibleRows) jump_first_ = jump_selected_ - kVisibleRows + 1;
    PAL_LOGI(TAG, "jump menu selection=%d (long down)", jump_selected_);
  } else if (is(input::Button::Confirm, input::EventType::LongPress, event)) {
    jump_selected_ = 0;
    jump_first_ = 0;
    jump_target_chapter_ = -1;
    enter(State::Reader);
  } else if (is(input::Button::Confirm, input::EventType::Release, event)) {
    /* 这里存的是章节**下标**，不是页码：换算成页码是 Session::go_to_chapter()
     * 的事（它查章节表里的 page 字段）。 */
    PAL_LOGI(TAG, "jump menu confirm: chapter=%d", jump_selected_);
    jump_target_chapter_ = jump_selected_;
    jump_selected_ = 0;
    jump_first_ = 0;
    enter(State::Reader);
  }
}

void StateMachine::jump_page_previous(int rows, int item_count) {
  if (rows <= 0 || item_count <= 0) return;
  const int max_first = (item_count - 1) / rows * rows;
  jump_first_ = std::max(0, jump_first_ - rows);
  if (jump_first_ > max_first) jump_first_ = max_first;
  jump_selected_ = jump_first_;
  PAL_LOGI(TAG, "jump menu page up: first=%d", jump_first_);
}

void StateMachine::jump_page_next(int rows, int item_count) {
  if (rows <= 0 || item_count <= 0) return;
  const int max_first = (item_count - 1) / rows * rows;
  jump_first_ = std::min(max_first, jump_first_ + rows);
  jump_selected_ = jump_first_;
  PAL_LOGI(TAG, "jump menu page down: first=%d", jump_first_);
}

void StateMachine::handle_image_viewer(const input::Event& event) {
  if (is(input::Button::Up, input::EventType::Release, event)) {
    image_nav_delta_ = -1;
    PAL_LOGI(TAG, "image viewer previous");
  } else if (is(input::Button::Down, input::EventType::Release, event)) {
    image_nav_delta_ = 1;
    PAL_LOGI(TAG, "image viewer next");
  } else if (is(input::Button::Confirm, input::EventType::LongPress, event)) {
    PAL_LOGI(TAG, "image viewer return to file browser");
    enter(State::FileBrowser);
  }
  // Confirm(Release) is intentionally no-op.
}

void StateMachine::handle_about(const input::Event& event) {
  if (is(input::Button::Confirm, input::EventType::LongPress, event)) {
    PAL_LOGI(TAG, "exiting about screen");
    enter(State::Settings);
  }
}

void StateMachine::handle_wifi_file_mgr(const input::Event& event) {
  if (is(input::Button::Confirm, input::EventType::LongPress, event)) {
    PAL_LOGI(TAG, "exiting wifi file manager");
    enter(State::MainMenu);
  }
}

}  // namespace reader::ui