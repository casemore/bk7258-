#pragma once

#include <cstdint>
#include <string_view>

namespace reader::text {

// Returns true if a trimmed line looks like a standalone chapter title.
bool is_chapter_title(std::string_view line);

// True when a line whose first non-space codepoint is `codepoint` can possibly
// match one of the title rules. Scanners operating on raw text use this to
// reject ordinary body lines before decoding or transcoding them.
bool can_start_chapter_title(uint32_t codepoint);

}  // namespace reader::text
