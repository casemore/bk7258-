#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>

namespace reader::epub {

// Structural markers embedded in the cached EPUB text. They are ordinary bytes
// that cannot appear in extracted XHTML text, so the existing text pipeline can
// carry them without a side table. The chapter marker is invisible: it only
// starts a new page and gives the chapter menu a title. The visible heading
// comes from the XHTML body. The image marker turns the page it sits on into a
// full-screen image page.
constexpr char kChapterMarker = '\f';
constexpr char kImageMarker = '\x0e';

// Longest marker line accepted. Chapter titles are capped at 200 bytes on
// output; image markers are a few digits.
constexpr size_t kMaxMarkerLineBytes = 512;

enum class MarkerKind {
  NotMarker,   // the byte is not a marker, or the line is malformed
  Incomplete,  // a marker line without its terminating '\n' yet
  Chapter,
  Image,
};

struct Marker {
  MarkerKind kind = MarkerKind::NotMarker;
  size_t end = 0;                 // offset just past the marker line
  std::string_view title;         // Chapter: raw title bytes (not sanitized)
  uint32_t image_index = 0;       // Image: image number in the cache
};

// Parses the marker line at `offset`, which must be a line start. Returns
// Incomplete when the line has not been fully buffered yet; the indexer then
// asks for more input instead of rendering a partial marker.
Marker scan_marker_line(std::string_view text, size_t offset);

// True when the page's leading markers include an image marker. Leading chapter
// markers are skipped, so a chapter that starts with an illustration works.
bool page_image_index(std::string_view page, uint32_t& index);

// Cleans a TOC/document title for the chapter menu: drops control bytes,
// collapses whitespace, caps at kMaxChapterTitleBytes and guarantees a
// non-empty result (the .ridx format rejects empty titles).
std::string sanitize_title(std::string_view title, std::string_view fallback);

}  // namespace reader::epub
