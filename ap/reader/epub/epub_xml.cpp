#include "epub_xml.h"

namespace reader::epub {
namespace {

bool is_space(char ch) {
  return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n' || ch == '\f';
}

bool is_ascii_alpha(unsigned char ch) {
  return (ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z');
}

bool is_name_start(unsigned char ch) {
  return is_ascii_alpha(ch) || ch == '_' || ch == ':' || ch >= 0x80;
}

bool is_name_char(unsigned char ch) {
  return is_name_start(ch) || (ch >= '0' && ch <= '9') || ch == '-' || ch == '.';
}

bool starts_with(std::string_view text, size_t offset, std::string_view literal) {
  return offset + literal.size() <= text.size() &&
         text.substr(offset, literal.size()) == literal;
}

int hex_value(char ch) {
  if (ch >= '0' && ch <= '9') return ch - '0';
  if (ch >= 'a' && ch <= 'f') return ch - 'a' + 10;
  if (ch >= 'A' && ch <= 'F') return ch - 'A' + 10;
  return -1;
}

struct NamedEntity {
  std::string_view name;
  uint32_t codepoint;
};

constexpr NamedEntity kNamedEntities[] = {
    {"amp", 0x26},    {"lt", 0x3c},      {"gt", 0x3e},      {"quot", 0x22},
    {"apos", 0x27},   {"nbsp", 0xa0},    {"ensp", 0x2002},  {"emsp", 0x2003},
    {"thinsp", 0x2009},{"shy", 0xad},     {"copy", 0xa9},    {"reg", 0xae},
    {"trade", 0x2122},{"deg", 0xb0},     {"middot", 0xb7},  {"bull", 0x2022},
    {"laquo", 0xab},  {"raquo", 0xbb},   {"times", 0xd7},   {"divide", 0xf7},
    {"ndash", 0x2013}, {"mdash", 0x2014},{"hellip", 0x2026},{"lsquo", 0x2018},
    {"rsquo", 0x2019}, {"ldquo", 0x201c},{"rdquo", 0x201d},{"sbquo", 0x201a},
    {"bdquo", 0x201e}, {"dagger", 0x2020},{"Dagger", 0x2021},{"permil", 0x2030},
    {"prime", 0x2032},{"Prime", 0x2033},{"euro", 0x20ac},  {"pound", 0xa3},
    {"yen", 0xa5},    {"cent", 0xa2},    {"sect", 0xa7},    {"para", 0xb6},
    {"plusmn", 0xb1}, {"frac12", 0xbd},  {"frac14", 0xbc},  {"frac34", 0xbe},
};

const NamedEntity* lookup_entity(std::string_view name) {
  for (const auto& entity : kNamedEntities) {
    if (entity.name == name) return &entity;
  }
  return nullptr;
}

}  // namespace

void append_utf8(uint32_t codepoint, std::string& out) {
  if (codepoint > 0x10ffff || (codepoint >= 0xd800 && codepoint <= 0xdfff)) {
    codepoint = 0xfffd;
  }
  if (codepoint < 0x80) {
    out.push_back(static_cast<char>(codepoint));
  } else if (codepoint < 0x800) {
    out.push_back(static_cast<char>(0xc0 | (codepoint >> 6)));
    out.push_back(static_cast<char>(0x80 | (codepoint & 0x3f)));
  } else if (codepoint < 0x10000) {
    out.push_back(static_cast<char>(0xe0 | (codepoint >> 12)));
    out.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3f)));
    out.push_back(static_cast<char>(0x80 | (codepoint & 0x3f)));
  } else {
    out.push_back(static_cast<char>(0xf0 | (codepoint >> 18)));
    out.push_back(static_cast<char>(0x80 | ((codepoint >> 12) & 0x3f)));
    out.push_back(static_cast<char>(0x80 | ((codepoint >> 6) & 0x3f)));
    out.push_back(static_cast<char>(0x80 | (codepoint & 0x3f)));
  }
}

bool decode_entities(std::string_view in, std::string& out) {
  out.clear();
  out.reserve(in.size());
  for (size_t i = 0; i < in.size();) {
    if (in[i] != '&') {
      out.push_back(in[i++]);
      continue;
    }
    const size_t semicolon = in.find(';', i + 1);
    if (semicolon == std::string_view::npos || semicolon - i > 32) {
      out.push_back('&');
      ++i;
      continue;
    }
    const std::string_view body = in.substr(i + 1, semicolon - i - 1);
    if (!body.empty() && body[0] == '#') {
      uint32_t codepoint = 0;
      bool valid = body.size() > 1;
      if (valid && (body[1] == 'x' || body[1] == 'X')) {
        valid = body.size() > 2;
        for (size_t n = 2; n < body.size() && valid; ++n) {
          const int value = hex_value(body[n]);
          if (value < 0 || codepoint > 0x10ffffu / 16) valid = false;
          else codepoint = codepoint * 16 + static_cast<uint32_t>(value);
        }
      } else {
        for (size_t n = 1; n < body.size() && valid; ++n) {
          if (body[n] < '0' || body[n] > '9' || codepoint > 0x10ffffu / 10) valid = false;
          else codepoint = codepoint * 10 + static_cast<uint32_t>(body[n] - '0');
        }
      }
      append_utf8(valid ? codepoint : 0xfffd, out);
      i = semicolon + 1;
      continue;
    }
    const NamedEntity* entity = lookup_entity(body);
    if (entity != nullptr) {
      append_utf8(entity->codepoint, out);
    } else {
      // Unknown entity: preserve it rather than dropping text.
      out.append(in.substr(i, semicolon - i + 1));
    }
    i = semicolon + 1;
  }
  return true;
}

std::string percent_decode(std::string_view in) {
  std::string out;
  out.reserve(in.size());
  for (size_t i = 0; i < in.size(); ++i) {
    if (in[i] == '%' && i + 2 < in.size()) {
      const int high = hex_value(in[i + 1]);
      const int low = hex_value(in[i + 2]);
      if (high >= 0 && low >= 0) {
        out.push_back(static_cast<char>((high << 4) | low));
        i += 2;
        continue;
      }
    }
    out.push_back(in[i]);
  }
  return out;
}

std::string_view local_name(std::string_view name) {
  const size_t colon = name.rfind(':');
  return colon == std::string_view::npos ? name : name.substr(colon + 1);
}

bool resolve_url(std::string_view base_doc, std::string_view href, std::string& out,
                 bool* had_fragment) {
  out.clear();
  if (had_fragment != nullptr) *had_fragment = false;

  while (!href.empty() && is_space(href.front())) href.remove_prefix(1);
  while (!href.empty() && is_space(href.back())) href.remove_suffix(1);
  if (href.empty()) return false;

  const size_t hash = href.find('#');
  if (hash != std::string_view::npos) {
    if (had_fragment != nullptr) *had_fragment = true;
    href = href.substr(0, hash);
  }
  const size_t query = href.find('?');
  if (query != std::string_view::npos) href = href.substr(0, query);
  if (href.empty()) return false;

  // Any scheme (http:, https:, data:, file:, ftp:, ...) is external.
  const size_t colon = href.find(':');
  const size_t slash = href.find('/');
  if (colon != std::string_view::npos && (slash == std::string_view::npos || colon < slash)) {
    bool scheme = is_ascii_alpha(static_cast<unsigned char>(href[0]));
    for (size_t i = 1; i < colon && scheme; ++i) {
      const unsigned char ch = static_cast<unsigned char>(href[i]);
      scheme = is_ascii_alpha(ch) || (ch >= '0' && ch <= '9') || ch == '+' ||
               ch == '-' || ch == '.';
    }
    if (scheme) return false;
  }
  if (href.front() == '/' || href.front() == '\\') return false;

  std::string decoded = percent_decode(href);
  for (char& ch : decoded) {
    if (ch == '\\') ch = '/';
  }
  while (decoded.rfind("./", 0) == 0) decoded.erase(0, 2);
  if (decoded.empty() || decoded.front() == '/') return false;

  std::string joined;
  const size_t base_slash = base_doc.rfind('/');
  if (base_slash != std::string_view::npos) {
    joined.assign(base_doc.substr(0, base_slash + 1));
  }
  joined += decoded;

  std::string normalized;
  normalized.reserve(joined.size());
  size_t start = 0;
  while (start <= joined.size()) {
    const size_t end = joined.find('/', start);
    const size_t stop = end == std::string::npos ? joined.size() : end;
    const std::string_view segment(joined.data() + start, stop - start);
    if (segment.empty() || segment == ".") {
      // collapse
    } else if (segment == "..") {
      const size_t last = normalized.rfind('/');
      if (last == std::string::npos) return false;  // escapes the archive root
      normalized.resize(last);
    } else {
      if (!normalized.empty()) normalized.push_back('/');
      normalized.append(segment);
    }
    if (end == std::string::npos) break;
    start = stop + 1;
  }
  if (normalized.empty()) return false;
  out = std::move(normalized);
  return true;
}

// ── XmlReader ────────────────────────────────────────────────────

void XmlReader::parse_text() {
  size_t end = document_.find('<', position_);
  if (end == std::string_view::npos) end = document_.size();
  decode_entities(document_.substr(position_, end - position_), text_);
  position_ = end;
  attributes_.clear();
  self_closing_ = false;
}

void XmlReader::parse_attributes() {
  while (position_ < document_.size()) {
    while (position_ < document_.size() && is_space(document_[position_])) ++position_;
    if (position_ >= document_.size()) return;
    const char ch = document_[position_];
    if (ch == '>') {
      ++position_;
      return;
    }
    if (ch == '/') {
      if (position_ + 1 < document_.size() && document_[position_ + 1] == '>') {
        self_closing_ = true;
        position_ += 2;
        return;
      }
      ++position_;
      continue;
    }

    const size_t name_start = position_;
    while (position_ < document_.size() &&
           is_name_char(static_cast<unsigned char>(document_[position_]))) {
      ++position_;
    }
    if (position_ == name_start) {
      ++position_;  // stray byte: make progress instead of spinning
      continue;
    }
    const std::string_view attribute_name =
        document_.substr(name_start, position_ - name_start);

    while (position_ < document_.size() && is_space(document_[position_])) ++position_;
    std::string value;
    if (position_ < document_.size() && document_[position_] == '=') {
      ++position_;
      while (position_ < document_.size() && is_space(document_[position_])) ++position_;
      if (position_ < document_.size() &&
          (document_[position_] == '"' || document_[position_] == '\'')) {
        const char quote = document_[position_++];
        const size_t value_start = position_;
        while (position_ < document_.size() && document_[position_] != quote) ++position_;
        decode_entities(document_.substr(value_start, position_ - value_start), value);
        if (position_ < document_.size()) ++position_;  // closing quote
      } else {
        const size_t value_start = position_;
        while (position_ < document_.size() && !is_space(document_[position_]) &&
               document_[position_] != '>' && document_[position_] != '/') {
          ++position_;
        }
        decode_entities(document_.substr(value_start, position_ - value_start), value);
      }
    }
    attributes_.push_back({std::string(local_name(attribute_name)), std::move(value)});
  }
}

XmlToken XmlReader::parse_tag() {
  ++position_;  // '<'
  const size_t name_start = position_;
  while (position_ < document_.size() &&
         is_name_char(static_cast<unsigned char>(document_[position_]))) {
    ++position_;
  }
  raw_name_.assign(document_.substr(name_start, position_ - name_start));
  name_.assign(local_name(raw_name_));
  attributes_.clear();
  self_closing_ = false;
  parse_attributes();
  return XmlToken::StartTag;
}

XmlToken XmlReader::next() {
  for (;;) {
    if (position_ >= document_.size()) return XmlToken::Eof;
    if (document_[position_] != '<') {
      parse_text();
      return XmlToken::Text;
    }

    if (starts_with(document_, position_, "<!--")) {
      const size_t end = document_.find("-->", position_ + 4);
      position_ = end == std::string_view::npos ? document_.size() : end + 3;
      continue;
    }
    if (starts_with(document_, position_, "<![CDATA[")) {
      const size_t end = document_.find("]]>", position_ + 9);
      const size_t stop = end == std::string_view::npos ? document_.size() : end;
      text_.assign(document_.substr(position_ + 9, stop - (position_ + 9)));
      position_ = end == std::string_view::npos ? document_.size() : end + 3;
      attributes_.clear();
      self_closing_ = false;
      return XmlToken::Text;
    }
    if (starts_with(document_, position_, "<!")) {
      // DOCTYPE, possibly with an internal subset in brackets.
      size_t i = position_ + 2;
      int bracket = 0;
      char quote = 0;
      while (i < document_.size()) {
        const char ch = document_[i];
        if (quote != 0) {
          if (ch == quote) quote = 0;
        } else if (ch == '"' || ch == '\'') {
          quote = ch;
        } else if (ch == '[') {
          ++bracket;
        } else if (ch == ']' && bracket > 0) {
          --bracket;
        } else if (ch == '>' && bracket == 0) {
          ++i;
          break;
        }
        ++i;
      }
      position_ = i;
      continue;
    }
    if (starts_with(document_, position_, "<?")) {
      const size_t end = document_.find("?>", position_ + 2);
      position_ = end == std::string_view::npos ? document_.size() : end + 2;
      continue;
    }
    if (starts_with(document_, position_, "</")) {
      position_ += 2;
      const size_t name_start = position_;
      while (position_ < document_.size() &&
             is_name_char(static_cast<unsigned char>(document_[position_]))) {
        ++position_;
      }
      raw_name_.assign(document_.substr(name_start, position_ - name_start));
      name_.assign(local_name(raw_name_));
      const size_t end = document_.find('>', position_);
      position_ = end == std::string_view::npos ? document_.size() : end + 1;
      attributes_.clear();
      self_closing_ = false;
      return XmlToken::EndTag;
    }
    if (position_ + 1 < document_.size() &&
        is_name_start(static_cast<unsigned char>(document_[position_ + 1]))) {
      return parse_tag();
    }

    // A stray '<' that does not begin a tag is text.
    text_.assign(1, '<');
    ++position_;
    attributes_.clear();
    self_closing_ = false;
    return XmlToken::Text;
  }
}

const XmlAttribute* XmlReader::attribute(std::string_view attribute_name) const {
  for (const auto& attribute : attributes_) {
    if (attribute.name == attribute_name) return &attribute;
  }
  return nullptr;
}

}  // namespace reader::epub
