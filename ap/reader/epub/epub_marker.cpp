#include "epub_marker.h"

#include "epub_common.h"

namespace reader::epub {
namespace {

bool is_continuation(unsigned char byte) { return (byte & 0xc0) == 0x80; }

size_t utf8_length(unsigned char lead) {
  if (lead < 0x80) return 1;
  if ((lead & 0xe0) == 0xc0) return 2;
  if ((lead & 0xf0) == 0xe0) return 3;
  if ((lead & 0xf8) == 0xf0) return 4;
  return 0;
}

// Collapses runs of whitespace to a single space, drops control bytes and other
// unusable title bytes, and stops at a UTF-8 boundary at the title cap.
std::string clean_title(std::string_view title) {
  std::string out;
  out.reserve(std::min(title.size(), kMaxChapterTitleBytes));
  bool pending_space = false;

  for (size_t i = 0; i < title.size();) {
    const unsigned char lead = static_cast<unsigned char>(title[i]);
    if (lead < 0x80) {
      if (lead == ' ' || lead == '\t' || lead == '\r' || lead == '\n') {
        pending_space = !out.empty();
        ++i;
        continue;
      }
      if (lead < 0x20 || lead == 0x7f) {
        ++i;
        continue;
      }
      if (out.size() + 1 > kMaxChapterTitleBytes) break;
      if (pending_space) {
        out.push_back(' ');
        pending_space = false;
      }
      out.push_back(static_cast<char>(lead));
      ++i;
      continue;
    }

    // U+3000 ideographic space and U+00A0 no-break space are separators too.
    const bool uid_space = i + 3 <= title.size() &&
                           static_cast<unsigned char>(title[i]) == 0xe3 &&
                           static_cast<unsigned char>(title[i + 1]) == 0x80 &&
                           static_cast<unsigned char>(title[i + 2]) == 0x80;
    const bool nbsp = i + 2 <= title.size() &&
                      static_cast<unsigned char>(title[i]) == 0xc2 &&
                      static_cast<unsigned char>(title[i + 1]) == 0xa0;
    if (uid_space || nbsp) {
      pending_space = !out.empty();
      i += uid_space ? 3 : 2;
      continue;
    }

    const size_t length = utf8_length(lead);
    if (length == 0 || i + length > title.size()) {
      ++i;  // stray lead/continuation byte: drop it
      continue;
    }
    bool valid = true;
    for (size_t n = 1; n < length; ++n) {
      if (!is_continuation(static_cast<unsigned char>(title[i + n]))) {
        valid = false;
        break;
      }
    }
    if (!valid) {
      ++i;
      continue;
    }
    if (out.size() + length > kMaxChapterTitleBytes) break;
    if (pending_space) {
      out.push_back(' ');
      pending_space = false;
    }
    out.append(title.substr(i, length));
    i += length;
  }
  return out;
}

}  // namespace

Marker scan_marker_line(std::string_view text, size_t offset) {
  if (offset >= text.size()) return {};
  const char kind = text[offset];
  if (kind != kChapterMarker && kind != kImageMarker) return {};

  size_t end = offset + 1;
  while (end < text.size() && text[end] != '\n') {
    if (end - offset > kMaxMarkerLineBytes) return {};
    ++end;
  }
  if (end >= text.size()) {
    // At a line start with no newline yet: the caller may need to buffer more.
    return {MarkerKind::Incomplete, text.size(), {}, 0};
  }

  Marker marker;
  marker.end = end + 1;
  std::string_view body = text.substr(offset + 1, end - offset - 1);
  if (!body.empty() && body.back() == '\r') body.remove_suffix(1);

  if (kind == kChapterMarker) {
    marker.kind = MarkerKind::Chapter;
    marker.title = body;
    return marker;
  }

  if (body.empty()) return {};
  uint64_t index = 0;
  for (char ch : body) {
    if (ch < '0' || ch > '9') return {};
    index = index * 10 + static_cast<unsigned>(ch - '0');
    if (index > 0xffffffffull) return {};
  }
  marker.kind = MarkerKind::Image;
  marker.image_index = static_cast<uint32_t>(index);
  return marker;
}

bool page_image_index(std::string_view page, uint32_t& index) {
  size_t offset = 0;
  while (offset < page.size()) {
    const Marker marker = scan_marker_line(page, offset);
    if (marker.kind == MarkerKind::Chapter) {
      offset = marker.end;
      continue;
    }
    if (marker.kind == MarkerKind::Image) {
      index = marker.image_index;
      return true;
    }
    return false;
  }
  return false;
}

std::string sanitize_title(std::string_view title, std::string_view fallback) {
  std::string out = clean_title(title);
  if (!out.empty()) return out;
  out = clean_title(fallback);
  if (!out.empty()) return out;
  return "未命名章节";
}

}  // namespace reader::epub
