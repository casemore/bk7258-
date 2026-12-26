#pragma once

#include <utility>
#include "epub/epub_marker.h"
#include "reading_session.h"
#include "text_aa.h"
#include "ui_renderer.h"
#include "config.h"

namespace reader::reading {

inline reader_err_t draw_page(const Session& session, std::string_view title,
                              uint32_t page, std::string_view text, uint8_t* pixels) {
  const int chapter = session.chapter_for_page(page);
  const std::string_view label = chapter < 0 ? std::string_view{} : session.chapters()[chapter].title;
  return ui::render_reader_page_gray4({pixels, EPD_WIDTH, EPD_HEIGHT, EPD_WIDTH / 4},
                                     title, text, page, session.page_count(),
                                     session.explicit_markers(), label);
}

// Borrow the idle reader frame and UI overlay after the current frame is on
// the controller. The preview contains no panel history or saved progress.
class PagePreview {
 public:
  void reset() {
    owner_ = nullptr;
    std::string{}.swap(text_);
  }

  bool prepare(Session& session, std::string_view title, uint8_t* pixels, uint8_t* planes) {
    owner_ = nullptr;
    const uint32_t page = session.page() + 1;
    if (!pixels || !planes || !session.is_open() || page >= session.page_count()) return false;
    if (session.preview_page(page, text_) != READER_OK) return false;
    uint32_t image = 0;
    if (session.explicit_markers() && epub::page_image_index(text_, image)) return false;
    if (draw_page(session, title, page, text_, pixels) != READER_OK) return false;
    textaa_build_inputs(pixels, EPD_WIDTH, EPD_HEIGHT, planes, planes + EPD_BUFFER_SIZE);
    owner_ = &session;
    revision_ = session.revision();
    return true;
  }

  bool take(Session& session) {
    if (owner_ != &session || revision_ != session.revision()) return false;
    owner_ = nullptr;
    return session.commit_preview(session.page() + 1, std::move(text_));
  }

 private:
  const Session* owner_ = nullptr;
  uint32_t revision_ = 0;
  std::string text_;
};

}  // namespace reader::reading
