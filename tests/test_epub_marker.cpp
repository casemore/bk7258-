// Host tests for the EPUB cache markers shared by the extractor, the paginator
// and the reader.
//
// Build:
//   g++ -std=c++17 -Wall -Wextra -Werror -Imain tests/test_epub_marker.cpp
//       main/epub_marker.cpp -o /tmp/test_epub_marker && /tmp/test_epub_marker

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

#include "epub_marker.h"

using reader::epub::MarkerKind;
using reader::epub::page_image_index;
using reader::epub::sanitize_title;
using reader::epub::scan_marker_line;

namespace {

std::string repeat(std::string_view unit, size_t count) {
  std::string out;
  for (size_t i = 0; i < count; ++i) out += unit;
  return out;
}

}  // namespace

int main() {
  {
    // A chapter marker line carries its title and is consumed with its newline.
    constexpr std::string_view text = "\f第一章 起点\nbody";
    const auto marker = scan_marker_line(text, 0);
    assert(marker.kind == MarkerKind::Chapter);
    assert(marker.title == "第一章 起点");
    assert(marker.end == std::string_view("\f第一章 起点\n").size());
  }
  {
    // CRLF is accepted; the title does not keep the '\r'.
    constexpr std::string_view text = "\f第二章\r\n";
    const auto marker = scan_marker_line(text, 0);
    assert(marker.kind == MarkerKind::Chapter);
    assert(marker.title == "第二章");
    assert(marker.end == text.size());
  }
  {
    // The marker must be at a line start chosen by the caller; scanning a
    // marker byte in the middle of a word is still possible but does not eat
    // the preceding text.
    constexpr std::string_view text = "abc\n\fTitle\n";
    const auto marker = scan_marker_line(text, 4);
    assert(marker.kind == MarkerKind::Chapter);
    assert(marker.title == "Title");
    assert(marker.end == text.size());
  }
  {
    constexpr std::string_view text = "\x0e" "12\n";
    const auto marker = scan_marker_line(text, 0);
    assert(marker.kind == MarkerKind::Image);
    assert(marker.image_index == 12);
    assert(marker.end == text.size());
  }
  {
    // No newline yet: the indexer must be told to buffer more input.
    constexpr std::string_view text = "\f第一章";
    const auto marker = scan_marker_line(text, 0);
    assert(marker.kind == MarkerKind::Incomplete);
  }
  {
    // Malformed lines are not markers; the bytes stay visible text.
    assert(scan_marker_line("hello", 0).kind == MarkerKind::NotMarker);
    assert(scan_marker_line("\x0e\n", 0).kind == MarkerKind::NotMarker);
    assert(scan_marker_line("\x0e" "abc\n", 0).kind == MarkerKind::NotMarker);
    assert(scan_marker_line("\x0e" "-1\n", 0).kind == MarkerKind::NotMarker);
    assert(scan_marker_line("\x0e" "99999999999\n", 0).kind == MarkerKind::NotMarker);
    assert(scan_marker_line("", 0).kind == MarkerKind::NotMarker);
  }
  {
    // A page may start with several invisible chapter markers before the
    // image marker.
    uint32_t index = 0;
    assert(page_image_index("\x0e" "3\n", index) && index == 3);
    assert(page_image_index("\fChapter\n\x0e" "7\n", index) && index == 7);
    assert(page_image_index("\fA\n\fB\n\x0e" "9\n", index) && index == 9);
    assert(!page_image_index("\fChapter\nbody", index));
    assert(!page_image_index("body", index));
    assert(!page_image_index("", index));
  }
  {
    // Titles: whitespace collapsed, controls dropped, empty gets a fallback.
    assert(sanitize_title("  第一章\t 起点 \r\n", "x") == "第一章 起点");
    assert(sanitize_title("\x01\x02第一章\x03\x04", "x") == "第一章");
    assert(sanitize_title("\x01\x02", "备用") == "备用");
    assert(sanitize_title("   ", "") == "未命名章节");
    assert(sanitize_title("", "") == "未命名章节");
    assert(sanitize_title("第一章　　起点", "x") == "第一章 起点");
    assert(sanitize_title("A\xc2\xa0" "B", "x") == "A B");
    assert(sanitize_title("\xff" "A", "x") == "A");
  }
  {
    // The .ridx chapter section stores byte strings and rejects empty titles;
    // the cap must not split a multi-byte character.
    const std::string ascii = repeat("A", 300);
    assert(sanitize_title(ascii, "x").size() == 200);
    const std::string cjk = repeat("一", 100);  // 3 bytes each
    const std::string capped = sanitize_title(cjk, "x");
    assert(capped.size() == 198);  // 66 whole characters
    assert(capped.size() % 3 == 0);
  }

  std::printf("PASS epub markers\n");
  return 0;
}
