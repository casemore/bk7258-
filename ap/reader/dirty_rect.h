#pragma once

#include <cstdint>

namespace reader::epd {

// Bounding rectangle of changed pixels between two framebuffers, in exact
// logical-pixel coordinates.
struct DirtyRect {
  int x = 0;
  int y = 0;
  int width = 0;
  int height = 0;
};

// Compares two 1bpp portrait framebuffers of width × height pixels (each row
// is width/8 bytes, packed MSB-first). Returns the minimal pixel-accurate
// bounding rectangle of changed pixels. Returns a zero-size DirtyRect {0,0,0,0} when the frames
// are identical or the inputs are invalid.
//
// Pure function: no I/O, no global state — safe to unit-test on the host.
DirtyRect compute_dirty_rect(const uint8_t* current, const uint8_t* prev,
                             int width, int height);

}  // namespace reader::epd