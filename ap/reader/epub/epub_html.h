#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "epub_common.h"

namespace reader::epub {

struct HtmlOptions {};

struct HtmlImageRef {
  std::string zip_path;  // resolved archive path (empty when unresolvable)
  std::string href;      // raw attribute value, for diagnostics
  std::string alt;
  uint32_t width = 0;    // attribute hints; 0 when absent
  uint32_t height = 0;
};

class HtmlDelegate {
 public:
  virtual ~HtmlDelegate() = default;
  // The sink returns false to abort extraction (size limit, SD write error).
  virtual bool on_text(const char* data, size_t size) = 0;
  virtual bool on_newline() = 0;
  virtual bool on_paragraph_break() = 0;
  virtual bool on_image(const HtmlImageRef& image) = 0;
  // Called once, just before the first text or image of this document. The
  // importer uses it to write the invisible chapter marker.
  virtual bool on_body_start(std::string_view title) = 0;
  // Called periodically from feed(); lets the caller yield to the watchdog.
  virtual void tick() = 0;
};

// Streaming XHTML -> plain text. The caller feeds raw decompressed bytes; the
// parser keeps only an incomplete tag or partial entity between calls, so a
// whole chapter never has to be in memory. It keeps heading/list/table text,
// drops script/style/math and ruby annotations, and turns <img> and SVG
// <image> into callbacks.
class HtmlToText {
 public:
  HtmlToText(HtmlDelegate& delegate, std::string_view document_path,
             const HtmlOptions& options = {});
  ~HtmlToText();

  bool feed(const uint8_t* data, size_t size);
  bool finish();
  const String& title() const { return title_; }

 private:
  struct AttrView {
    std::string_view name;
    std::string_view value;
  };

  bool process_available(bool finishing);
  bool process_text(std::string_view text, bool finishing);
  bool parse_tag(std::string_view tag);
  bool handle_start_tag(std::string_view name, bool self_closing);
  bool handle_end_tag(std::string_view name);
  bool emit_codepoint(uint32_t codepoint);
  bool emit_ascii(char ch);
  bool emit_bytes(std::string_view bytes);
  bool flush_text();
  bool start_body();
  bool paragraph_break();
  bool line_break();
  void image_from_attributes();

  std::string_view attribute(std::string_view name) const;
  static bool equals_ignore_case(std::string_view a, std::string_view b);

  HtmlDelegate& delegate_;
  std::string document_path_;
  HtmlOptions options_;
  String buffer_;
  String title_;
  String output_;            // batched text handed to the delegate
  std::string tag_name_;     // lowercased
  std::string decoded_;      // decoded text / attribute scratch
  std::vector<AttrView> attributes_;
  std::string raw_skip_tag_;  // script/style: skip until the closing tag

  bool ok_ = true;
  bool body_started_ = false;
  bool pending_space_ = false;
  bool title_pending_space_ = false;
  // Set after a paragraph break; the first visible character decides whether
  // to insert a Chinese two-em indent.
  bool indent_pending_ = true;
  uint32_t last_codepoint_ = 0;
  bool in_head_ = false;
  bool in_title_ = false;
  int math_depth_ = 0;
  int svg_depth_ = 0;
  int rt_depth_ = 0;
  int rp_depth_ = 0;
  int heading_depth_ = 0;
  int list_depth_ = 0;
  int table_depth_ = 0;
  int pre_depth_ = 0;
  int spin_guard_ = 0;
  int64_t last_tick_ = 0;
};

}  // namespace reader::epub
