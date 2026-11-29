#include "epub_html.h"

#include <algorithm>

#include "epub_xml.h"

namespace reader::epub {
namespace {

constexpr size_t kMaxBufferedBytes = 512 * 1024;
constexpr size_t kOutputFlush = 4096;
constexpr size_t kRawSkipKeep = 32;

bool is_space_char(char ch) {
  return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == '\f';
}

bool is_space_codepoint(uint32_t cp) {
  if (cp == ' ' || cp == '\t' || cp == '\r' || cp == '\n' || cp == '\f') return true;
  if (cp == 0xa0 || cp == 0x3000 || cp == 0x202f || cp == 0x205f) return true;
  // En/em quad and friends used by HTML for spacing.
  return cp >= 0x2000 && cp <= 0x200a;
}

bool is_cjk(uint32_t cp) {
  return (cp >= 0x1100 && cp <= 0x11ff) || (cp >= 0x2e80 && cp <= 0x303f) ||
         (cp >= 0x3040 && cp <= 0x30ff) || (cp >= 0x3400 && cp <= 0x4dbf) ||
         (cp >= 0x4e00 && cp <= 0x9fff) || (cp >= 0xa960 && cp <= 0xa97f) ||
         (cp >= 0xac00 && cp <= 0xd7af) || (cp >= 0xf900 && cp <= 0xfaff) ||
         (cp >= 0xfe10 && cp <= 0xfe1f) || (cp >= 0xfe30 && cp <= 0xfe4f) ||
         (cp >= 0xff00 && cp <= 0xffef) || (cp >= 0x20000 && cp <= 0x2fa1f);
}

size_t encode_utf8(uint32_t cp, char* out) {
  if (cp > 0x10ffff || (cp >= 0xd800 && cp <= 0xdfff)) cp = 0xfffd;
  if (cp < 0x80) {
    out[0] = static_cast<char>(cp);
    return 1;
  }
  if (cp < 0x800) {
    out[0] = static_cast<char>(0xc0 | (cp >> 6));
    out[1] = static_cast<char>(0x80 | (cp & 0x3f));
    return 2;
  }
  if (cp < 0x10000) {
    out[0] = static_cast<char>(0xe0 | (cp >> 12));
    out[1] = static_cast<char>(0x80 | ((cp >> 6) & 0x3f));
    out[2] = static_cast<char>(0x80 | (cp & 0x3f));
    return 3;
  }
  out[0] = static_cast<char>(0xf0 | (cp >> 18));
  out[1] = static_cast<char>(0x80 | ((cp >> 12) & 0x3f));
  out[2] = static_cast<char>(0x80 | ((cp >> 6) & 0x3f));
  out[3] = static_cast<char>(0x80 | (cp & 0x3f));
  return 4;
}

uint32_t next_codepoint(std::string_view text, size_t& offset) {
  const uint8_t first = static_cast<uint8_t>(text[offset++]);
  if (first < 0x80) return first;
  int continuation = 0;
  uint32_t value = 0;
  if ((first & 0xe0) == 0xc0) { continuation = 1; value = first & 0x1f; }
  else if ((first & 0xf0) == 0xe0) { continuation = 2; value = first & 0x0f; }
  else if ((first & 0xf8) == 0xf0) { continuation = 3; value = first & 0x07; }
  else return 0xfffd;
  if (offset + static_cast<size_t>(continuation) > text.size()) {
    offset = text.size();
    return 0xfffd;
  }
  for (int i = 0; i < continuation; ++i) {
    const uint8_t byte = static_cast<uint8_t>(text[offset]);
    if ((byte & 0xc0) != 0x80) return 0xfffd;
    value = (value << 6) | (byte & 0x3f);
    ++offset;
  }
  if (value > 0x10ffff || (value >= 0xd800 && value <= 0xdfff)) return 0xfffd;
  return value;
}

size_t find_tag_end(std::string_view text) {
  char quote = 0;
  for (size_t i = 1; i < text.size(); ++i) {
    const char ch = text[i];
    if (quote != 0) {
      if (ch == quote) quote = 0;
    } else if (ch == '"' || ch == '\'') {
      quote = ch;
    } else if (ch == '>') {
      return i;
    }
  }
  return std::string_view::npos;
}

size_t find_case_insensitive(std::string_view haystack, std::string_view needle,
                             size_t from) {
  auto lower = [](char ch) {
    return (ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch - 'A' + 'a') : ch;
  };
  if (needle.empty() || haystack.size() < needle.size()) return std::string_view::npos;
  for (size_t i = from; i + needle.size() <= haystack.size(); ++i) {
    bool match = true;
    for (size_t n = 0; n < needle.size(); ++n) {
      if (lower(haystack[i + n]) != lower(needle[n])) {
        match = false;
        break;
      }
    }
    if (match) return i;
  }
  return std::string_view::npos;
}

std::string lower_ascii(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (char ch : text) {
    out.push_back((ch >= 'A' && ch <= 'Z') ? static_cast<char>(ch - 'A' + 'a') : ch);
  }
  return out;
}

// Number of trailing bytes that must wait for the next input block: a partial
// entity or a partial UTF-8 sequence.
size_t incomplete_tail(std::string_view text) {
  size_t keep = 0;
  const size_t amp = text.rfind('&');
  if (amp != std::string_view::npos && text.find(';', amp) == std::string_view::npos &&
      text.size() - amp <= 32) {
    keep = text.size() - amp;
  }

  size_t safe = text.size();
  size_t index = safe;
  size_t back = 0;
  while (index > 0 && back < 4) {
    const uint8_t byte = static_cast<uint8_t>(text[index - 1]);
    if ((byte & 0xc0) != 0x80) {
      size_t length = 1;
      if ((byte & 0xe0) == 0xc0) length = 2;
      else if ((byte & 0xf0) == 0xe0) length = 3;
      else if ((byte & 0xf8) == 0xf0) length = 4;
      if (index - 1 + length > safe) safe = index - 1;
      break;
    }
    --index;
    ++back;
  }
  return std::max(keep, text.size() - safe);
}

uint32_t parse_dimension(std::string_view value) {
  size_t i = 0;
  while (i < value.size() && is_space_char(value[i])) ++i;
  uint32_t result = 0;
  while (i < value.size() && value[i] >= '0' && value[i] <= '9') {
    result = result * 10 + static_cast<uint32_t>(value[i] - '0');
    if (result > 100000) return 100000;
    ++i;
  }
  return result;
}

bool is_block_tag(std::string_view name) {
  static constexpr std::string_view kBlocks[] = {
      "p", "div", "section", "article", "blockquote", "figure", "figcaption",
      "pre", "h1", "h2", "h3", "h4", "h5", "h6", "ul", "ol", "li", "dl",
      "dt", "dd", "table", "tr", "header", "footer", "aside", "nav", "body",
  };
  for (const auto block : kBlocks) {
    if (name == block) return true;
  }
  return false;
}

bool is_heading_tag(std::string_view name) {
  return name.size() == 2 && name[0] == 'h' && name[1] >= '1' && name[1] <= '6';
}

// EPUBs indent paragraphs with CSS (text-indent), which this reader ignores.
// Supply the usual Chinese two-em indent ourselves, but only when the first
// character is Chinese: Latin books keep their flush-left paragraphs, and the
// layout already separates paragraphs with a blank line.
bool is_cjk_paragraph_start(uint32_t codepoint) {
  if (is_cjk(codepoint)) return true;
  switch (codepoint) {
    case 0x2013:  // en dash
    case 0x2014:  // em dash
    case 0x2018:
    case 0x2019:
    case 0x201c:
    case 0x201d:
    case 0x2026:  // ellipsis
      return true;
    default:
      return false;
  }
}

}  // namespace

HtmlToText::HtmlToText(HtmlDelegate& delegate, std::string_view document_path,
                       const HtmlOptions& options)
    : delegate_(delegate), document_path_(document_path), options_(options) {
  buffer_.reserve(8192);
  output_.reserve(kOutputFlush + 16);
}

HtmlToText::~HtmlToText() = default;

bool HtmlToText::feed(const uint8_t* data, size_t size) {
  if (!ok_) return false;
  if (data != nullptr && size != 0) {
    buffer_.append(reinterpret_cast<const char*>(data), size);
  }
  delegate_.tick();
  return process_available(false);
}

bool HtmlToText::finish() {
  if (!ok_) return false;
  const bool processed = process_available(true);
  if (processed) flush_text();
  return ok_;
}

bool HtmlToText::process_available(bool finishing) {
  while (ok_) {
    if (buffer_.size() > kMaxBufferedBytes && !finishing) {
      // An unterminated tag, comment or raw-text block. Do not buffer a whole
      // broken chapter.
      ok_ = false;
      return false;
    }
    if (buffer_.empty()) return true;

    if (!raw_skip_tag_.empty()) {
      const std::string closing = "</" + raw_skip_tag_;
      const size_t position = find_case_insensitive(buffer_, closing, 0);
      if (position == std::string_view::npos) {
        if (finishing) {
          buffer_.clear();
          raw_skip_tag_.clear();
          return true;
        }
        if (buffer_.size() > kRawSkipKeep) {
          // script/style bodies can be arbitrarily large; keep only a tail that
          // could contain the start of the closing tag.
          buffer_.erase(0, buffer_.size() - kRawSkipKeep);
        }
        return true;
      }
      const size_t end = buffer_.find('>', position);
      if (end == std::string::npos) {
        if (finishing) {
          buffer_.clear();
          raw_skip_tag_.clear();
          return true;
        }
        return true;
      }
      buffer_.erase(0, end + 1);
      raw_skip_tag_.clear();
      continue;
    }

    if (buffer_[0] != '<') {
      const size_t next_tag = buffer_.find('<');
      if (next_tag == std::string::npos) {
        if (finishing) {
          const bool ok = process_text(buffer_, true);
          buffer_.clear();
          return ok;
        }
        const size_t keep = incomplete_tail(buffer_);
        const size_t take = buffer_.size() - keep;
        if (take != 0 && !process_text(std::string_view(buffer_.data(), take), false)) {
          return false;
        }
        buffer_.erase(0, take);
        return true;
      }
      if (next_tag != 0 &&
          !process_text(std::string_view(buffer_.data(), next_tag), false)) {
        return false;
      }
      buffer_.erase(0, next_tag);
      continue;
    }

    if (buffer_.size() >= 4 && buffer_.compare(0, 4, "<!--") == 0) {
      const size_t end = buffer_.find("-->", 4);
      if (end == std::string::npos) {
        if (finishing) {
          buffer_.clear();
          return true;
        }
        return true;
      }
      buffer_.erase(0, end + 3);
      continue;
    }
    if (buffer_.size() >= 9 && buffer_.compare(0, 9, "<![CDATA[") == 0) {
      const size_t end = buffer_.find("]]>", 9);
      if (end == std::string::npos) {
        if (finishing) {
          if (!process_text(buffer_.substr(9), true)) return false;
          buffer_.clear();
          return true;
        }
        return true;
      }
      if (!process_text(buffer_.substr(9, end - 9), true)) return false;
      buffer_.erase(0, end + 3);
      continue;
    }
    if (buffer_.size() >= 2 && (buffer_[1] == '!' || buffer_[1] == '?')) {
      const size_t end = buffer_.find('>', 2);
      if (end == std::string::npos) {
        if (finishing) {
          buffer_.clear();
          return true;
        }
        return true;
      }
      buffer_.erase(0, end + 1);
      continue;
    }

    const size_t tag_end = find_tag_end(buffer_);
    if (tag_end == std::string_view::npos) {
      if (finishing) {
        buffer_.clear();
        return true;
      }
      return true;
    }
    const std::string_view tag(buffer_.data(), tag_end + 1);
    if (!parse_tag(tag)) return false;
    buffer_.erase(0, tag_end + 1);
    if (++spin_guard_ % 64 == 0) delegate_.tick();
  }
  return false;
}

bool HtmlToText::process_text(std::string_view text, bool final_chunk) {
  if (text.empty()) return true;

  if (in_title_) {
    decode_entities(text, decoded_);
    for (size_t i = 0; i < decoded_.size();) {
      const uint32_t cp = next_codepoint(decoded_, i);
      if (is_space_codepoint(cp)) {
        title_pending_space_ = !title_.empty();
      } else {
        if (title_pending_space_) {
          title_.push_back(' ');
          title_pending_space_ = false;
        }
        char encoded[4];
        const size_t length = encode_utf8(cp, encoded);
        title_.append(encoded, length);
      }
    }
    return true;
  }
  if (in_head_ || math_depth_ > 0 || svg_depth_ > 0 || rt_depth_ > 0 || rp_depth_ > 0) {
    return true;
  }

  decode_entities(text, decoded_);
  (void)final_chunk;
  for (size_t i = 0; i < decoded_.size();) {
    if (!emit_codepoint(next_codepoint(decoded_, i))) return false;
  }
  return true;
}

bool HtmlToText::parse_tag(std::string_view tag) {
  if (tag.size() < 3 || tag.front() != '<') return true;
  if (tag[1] == '/') {
    size_t end = 2;
    while (end < tag.size() && !is_space_char(tag[end]) && tag[end] != '>') ++end;
    tag_name_ = lower_ascii(tag.substr(2, end - 2));
    attributes_.clear();
    return handle_end_tag(tag_name_);
  }

  size_t name_end = 1;
  while (name_end < tag.size() && !is_space_char(tag[name_end]) &&
         tag[name_end] != '/' && tag[name_end] != '>') {
    ++name_end;
  }
  tag_name_ = lower_ascii(tag.substr(1, name_end - 1));

  size_t content_end = tag.size();
  if (content_end > 0 && tag[content_end - 1] == '>') --content_end;
  while (content_end > name_end && is_space_char(tag[content_end - 1])) --content_end;
  const bool self_closing = content_end > name_end && tag[content_end - 1] == '/';
  if (self_closing) --content_end;

  attributes_.clear();
  size_t i = name_end;
  while (i < content_end) {
    while (i < content_end && is_space_char(tag[i])) ++i;
    if (i >= content_end) break;
    if (tag[i] == '/') {
      ++i;
      continue;
    }
    const size_t attr_start = i;
    while (i < content_end && !is_space_char(tag[i]) && tag[i] != '=' &&
           tag[i] != '/') {
      ++i;
    }
    if (i == attr_start) {
      ++i;
      continue;
    }
    const std::string_view attr_name = tag.substr(attr_start, i - attr_start);
    while (i < content_end && is_space_char(tag[i])) ++i;
    std::string_view value;
    if (i < content_end && tag[i] == '=') {
      ++i;
      while (i < content_end && is_space_char(tag[i])) ++i;
      if (i < content_end && (tag[i] == '"' || tag[i] == '\'')) {
        const char quote = tag[i++];
        const size_t value_start = i;
        while (i < content_end && tag[i] != quote) ++i;
        value = tag.substr(value_start, i - value_start);
        if (i < content_end) ++i;
      } else {
        const size_t value_start = i;
        while (i < content_end && !is_space_char(tag[i]) && tag[i] != '/') ++i;
        value = tag.substr(value_start, i - value_start);
      }
    }
    attributes_.push_back({local_name(attr_name), value});
  }

  return handle_start_tag(tag_name_, self_closing);
}

bool HtmlToText::handle_start_tag(std::string_view name, bool self_closing) {
  if (name == "head") {
    in_head_ = true;
    return true;
  }
  if (name == "title") {
    if (in_head_) in_title_ = true;
    return true;
  }
  if (in_head_) {
    if (name == "body") in_head_ = false;
    return true;
  }
  if (name == "script" || name == "style") {
    if (!self_closing) raw_skip_tag_ = std::string(name);
    return true;
  }
  if (name == "math") {
    ++math_depth_;
    return true;
  }
  if (name == "rt") {
    ++rt_depth_;
    return true;
  }
  if (name == "rp") {
    ++rp_depth_;
    return true;
  }
  if (name == "svg") {
    ++svg_depth_;
    return true;
  }
  if (math_depth_ > 0 || rt_depth_ > 0 || rp_depth_ > 0) return true;
  if (svg_depth_ > 0) {
    if (name == "image") {
      if (!paragraph_break()) return false;
      image_from_attributes();
      indent_pending_ = false;
    }
    return true;
  }

  if (name == "br") return line_break();
  if (name == "hr") return paragraph_break();
  if (name == "img") {
    if (!paragraph_break()) return false;
    image_from_attributes();
    indent_pending_ = false;
    return ok_;
  }
  if (name == "td" || name == "th") {
    pending_space_ = !output_.empty() || last_codepoint_ != 0;
    return true;
  }
  if (is_block_tag(name)) {
    if (!paragraph_break()) return false;
    if (name == "table") ++table_depth_;
    if (name == "pre") ++pre_depth_;
    if (is_heading_tag(name)) ++heading_depth_;
    if (name == "li") {
      ++list_depth_;
      indent_pending_ = false;
      return emit_bytes("\xC2\xB7 ");  // U+00B7 middle dot
    }
    return true;
  }
  return true;
}

bool HtmlToText::handle_end_tag(std::string_view name) {
  if (name == "title") {
    in_title_ = false;
    return true;
  }
  if (name == "head") {
    in_head_ = false;
    return true;
  }
  if (name == "math") {
    if (math_depth_ > 0) --math_depth_;
    return true;
  }
  if (name == "svg") {
    if (svg_depth_ > 0) --svg_depth_;
    return true;
  }
  if (name == "rt") {
    if (rt_depth_ > 0) --rt_depth_;
    return true;
  }
  if (name == "rp") {
    if (rp_depth_ > 0) --rp_depth_;
    return true;
  }
  if (name == "script" || name == "style") {
    // Normally consumed by the raw-skip path; this covers a malformed
    // self-closing open tag.
    raw_skip_tag_.clear();
    return true;
  }
  if (math_depth_ > 0 || svg_depth_ > 0 || rt_depth_ > 0 || rp_depth_ > 0) return true;
  if (name == "table" && table_depth_ > 0) --table_depth_;
  if (name == "pre" && pre_depth_ > 0) --pre_depth_;
  if (name == "li" && list_depth_ > 0) --list_depth_;
  if (is_heading_tag(name) && heading_depth_ > 0) --heading_depth_;
  if (is_block_tag(name)) return paragraph_break();
  return true;
}

std::string_view HtmlToText::attribute(std::string_view name) const {
  for (const auto& attribute : attributes_) {
    if (equals_ignore_case(attribute.name, name)) return attribute.value;
  }
  return {};
}

bool HtmlToText::equals_ignore_case(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    char left = a[i];
    char right = b[i];
    if (left >= 'A' && left <= 'Z') left = static_cast<char>(left - 'A' + 'a');
    if (right >= 'A' && right <= 'Z') right = static_cast<char>(right - 'A' + 'a');
    if (left != right) return false;
  }
  return true;
}

void HtmlToText::image_from_attributes() {
  std::string_view source = attribute("src");
  if (source.empty()) source = attribute("href");
  if (source.empty()) return;

  HtmlImageRef image;
  image.href.assign(source);
  std::string resolved;
  if (resolve_url(document_path_, source, resolved)) {
    image.zip_path = std::move(resolved);
  }
  if (image.zip_path.empty()) return;  // remote/data/image fragment: skip
  const std::string_view alt = attribute("alt");
  image.alt.assign(alt);
  image.width = parse_dimension(attribute("width"));
  image.height = parse_dimension(attribute("height"));
  if (!start_body()) {
    ok_ = false;
    return;
  }
  if (!delegate_.on_image(image)) ok_ = false;
}

bool HtmlToText::start_body() {
  if (body_started_) return true;
  body_started_ = true;
  return delegate_.on_body_start(title_);
}

bool HtmlToText::emit_codepoint(uint32_t codepoint) {
  if (is_space_codepoint(codepoint)) {
    if (last_codepoint_ != 0) pending_space_ = true;
    return true;
  }
  if (!start_body()) {
    ok_ = false;
    return false;
  }
  if (indent_pending_) {
    indent_pending_ = false;
    if (last_codepoint_ == 0 && heading_depth_ == 0 && list_depth_ == 0 &&
        table_depth_ == 0 && pre_depth_ == 0 && is_cjk_paragraph_start(codepoint)) {
      output_.append("\xE3\x80\x80\xE3\x80\x80");  // two U+3000 full-width spaces
    }
  }
  if (pending_space_) {
    if (last_codepoint_ != 0 && !is_cjk(last_codepoint_) && !is_cjk(codepoint)) {
      output_.push_back(' ');
    }
    pending_space_ = false;
  }
  char encoded[4];
  const size_t length = encode_utf8(codepoint, encoded);
  output_.append(encoded, length);
  last_codepoint_ = codepoint;
  if (output_.size() >= kOutputFlush) return flush_text();
  return true;
}

bool HtmlToText::emit_ascii(char ch) { return emit_codepoint(static_cast<uint8_t>(ch)); }

bool HtmlToText::emit_bytes(std::string_view bytes) {
  if (!start_body()) {
    ok_ = false;
    return false;
  }
  for (char ch : bytes) output_.push_back(ch);
  last_codepoint_ = 0;
  return output_.size() < kOutputFlush || flush_text();
}

bool HtmlToText::flush_text() {
  if (output_.empty()) return ok_;
  const bool ok = delegate_.on_text(output_.data(), output_.size());
  output_.clear();
  if (!ok) ok_ = false;
  return ok;
}

bool HtmlToText::paragraph_break() {
  if (!flush_text()) return false;
  pending_space_ = false;
  last_codepoint_ = 0;
  indent_pending_ = true;
  const bool ok = delegate_.on_paragraph_break();
  if (!ok) ok_ = false;
  return ok;
}

bool HtmlToText::line_break() {
  if (!flush_text()) return false;
  pending_space_ = false;
  last_codepoint_ = 0;
  indent_pending_ = false;  // <br> continues the same paragraph
  const bool ok = delegate_.on_newline();
  if (!ok) ok_ = false;
  return ok;
}

}  // namespace reader::epub
