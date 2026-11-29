// Host unit tests for reader::epd::compute_dirty_rect.
// Build:
//   g++ -std=c++17 -Wall -Wextra -Werror -Imain main/dirty_rect.cpp tests/test_dirty_rect.cpp -o /tmp/test_dirty_rect
//   /tmp/test_dirty_rect

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "dirty_rect.h"

using reader::epd::DirtyRect;
using reader::epd::compute_dirty_rect;

static int failures = 0;

static void check(const char* name, DirtyRect got, DirtyRect expected) {
  if (got.x != expected.x || got.y != expected.y ||
      got.width != expected.width || got.height != expected.height) {
    std::printf("FAIL %s: got (%d,%d,%d,%d) expected (%d,%d,%d,%d)\n",
                name, got.x, got.y, got.width, got.height,
                expected.x, expected.y, expected.width, expected.height);
    ++failures;
  } else {
    std::printf("PASS %s: (%d,%d,%d,%d)\n", name, got.x, got.y, got.width, got.height);
  }
}

int main() {
  constexpr int W = 480;
  constexpr int H = 800;
  constexpr int ROW = W / 8;  // 60
  std::vector<uint8_t> a(static_cast<size_t>(ROW) * H, 0xff);  // all white
  std::vector<uint8_t> b = a;

  // 1. Identical frames → zero rect.
  check("identical", compute_dirty_rect(a.data(), b.data(), W, H), {0, 0, 0, 0});

  // 2. Null pointer handling.
  check("null-current", compute_dirty_rect(nullptr, b.data(), W, H), {0, 0, 0, 0});
  check("null-prev", compute_dirty_rect(a.data(), nullptr, W, H), {0, 0, 0, 0});
  check("zero-dims", compute_dirty_rect(a.data(), b.data(), 0, 0), {0, 0, 0, 0});

  // 3. Single pixel change at (0,0): bit 7 of byte (row 0, byte 0).
  b[0] = static_cast<uint8_t>(0x7f);
  check("single-pixel-corner", compute_dirty_rect(a.data(), b.data(), W, H), {0, 0, 1, 1});

  // 4. Single pixel change at (7,5): bit 0 of byte (row 5, byte 0).
  b = a;
  b[static_cast<size_t>(5) * ROW] = static_cast<uint8_t>(0xfe);
  check("single-pixel-x7", compute_dirty_rect(a.data(), b.data(), W, H), {7, 5, 1, 1});

  // 5. Single pixel change at (8,5): bit 7 of byte (row 5, byte 1).
  b = a;
  b[static_cast<size_t>(5) * ROW + 1] = static_cast<uint8_t>(0x7f);
  check("single-pixel-x8", compute_dirty_rect(a.data(), b.data(), W, H), {8, 5, 1, 1});

  // 6. Changed pixels spanning two source bytes retain exact x boundaries.
  b = a;
  b[static_cast<size_t>(10) * ROW] &= static_cast<uint8_t>(~(0x80 >> 3));
  b[static_cast<size_t>(10) * ROW + 1] &= static_cast<uint8_t>(~(0x80 >> 4));
  check("pixel-accurate-two-byte-row",
        compute_dirty_rect(a.data(), b.data(), W, H), {3, 10, 10, 1});

  // 7. A horizontal run occupying two complete bytes.
  b = a;
  b[static_cast<size_t>(10) * ROW + 1] = static_cast<uint8_t>(0x00);
  b[static_cast<size_t>(10) * ROW + 2] = static_cast<uint8_t>(0x00);
  check("two-byte-row", compute_dirty_rect(a.data(), b.data(), W, H), {8, 10, 16, 1});

  // 8. Vertical span: same byte column changed on rows 3..7.
  b = a;
  for (int y = 3; y <= 7; ++y) {
    b[static_cast<size_t>(y) * ROW + 2] = static_cast<uint8_t>(0x00);
  }
  check("vertical-span", compute_dirty_rect(a.data(), b.data(), W, H), {16, 3, 8, 5});

  // 9. Two separated regions → merged bounding box (by design).
  b = a;
  b[0] = static_cast<uint8_t>(0x00);                                    // row0 byte0
  b[static_cast<size_t>(H - 1) * ROW + ROW - 1] = static_cast<uint8_t>(0x00);  // last row last byte
  check("merged-extent", compute_dirty_rect(a.data(), b.data(), W, H), {0, 0, W, H});

  // 10. Self-comparison (current == prev pointer).
  check("self-compare", compute_dirty_rect(a.data(), a.data(), W, H), {0, 0, 0, 0});

  if (failures == 0) {
    std::printf("ALL TESTS PASSED\n");
    return 0;
  }
  std::printf("%d TEST(S) FAILED\n", failures);
  return 1;
}