#include "dirty_rect.h"

#include <cstddef>
#include <cstdint>

namespace reader::epd {

DirtyRect compute_dirty_rect(const uint8_t* current, const uint8_t* prev,
                             int width, int height) {
  DirtyRect rect{0, 0, 0, 0};
  if (current == nullptr || prev == nullptr || width <= 0 || height <= 0) {
    return rect;
  }

  const int row_bytes = width / 8;
  // No valid 1bpp framebuffer can have zero row_bytes at this point.
  if (row_bytes <= 0) return rect;

  int min_x = width;
  int max_x = -1;
  int min_y = height;
  int max_y = -1;

  for (int y = 0; y < height; ++y) {
    const uint8_t* cur = current + static_cast<size_t>(y) * static_cast<size_t>(row_bytes);
    const uint8_t* prv = prev + static_cast<size_t>(y) * static_cast<size_t>(row_bytes);
    for (int byte = 0; byte < row_bytes; ++byte) {
      const uint8_t changed = static_cast<uint8_t>(cur[byte] ^ prv[byte]);
      if (changed == 0) continue;

      min_y = y < min_y ? y : min_y;
      max_y = y > max_y ? y : max_y;
      for (int bit = 0; bit < 8; ++bit) {
        if ((changed & (0x80 >> bit)) == 0) continue;
        const int x = byte * 8 + bit;
        min_x = x < min_x ? x : min_x;
        max_x = x > max_x ? x : max_x;
      }
    }
  }

  if (max_x < 0) return rect;  // no change detected

  rect.x = min_x;
  rect.y = min_y;
  rect.width = max_x - min_x + 1;
  rect.height = max_y - min_y + 1;
  return rect;
}

}  // namespace reader::epd