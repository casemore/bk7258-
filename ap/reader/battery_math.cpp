#include "battery_math.h"

#include <cstdio>

namespace reader::battery {
namespace {

int32_t clamp_i32(int32_t value, int32_t lo, int32_t hi) {
  if (value < lo) return lo;
  if (value > hi) return hi;
  return value;
}

}  // namespace

uint16_t median3(uint16_t a, uint16_t b, uint16_t c) {
  // 三次比较交换把中位数顶到 b。无分支预测问题，也比排序快。
  if (a > b) { const uint16_t t = a; a = b; b = t; }
  if (b > c) { const uint16_t t = b; b = c; c = t; }
  if (a > b) { const uint16_t t = a; a = b; b = t; }
  return b;
}

uint16_t to_battery_mv(uint16_t pin_mv, int32_t scale_permille, int32_t offset_mv) {
  // int32 足够：65535 * 4000 ≈ 2.6e8，仍在 2^31-1 之内。
  const int32_t scaled =
      (static_cast<int32_t>(pin_mv) * scale_permille) / 1000 + offset_mv;
  return static_cast<uint16_t>(clamp_i32(scaled, 0, 60000));
}

bool is_valid(uint16_t battery_mv) {
  return battery_mv >= kMinValidMv && battery_mv <= kMaxValidMv;
}

int format_volts(char* buf, unsigned size, uint16_t battery_mv) {
  // 最短合法输出是 "0.00V" 加 '\0'，共 6 字节。
  if (buf == nullptr || size < 6u) {
    if (buf != nullptr && size > 0u) buf[0] = '\0';
    return 0;
  }

  const unsigned whole = battery_mv / 1000u;
  const unsigned frac = (battery_mv % 1000u) / 10u;  // 取两位小数（截断）

  const int n = std::snprintf(buf, size, "%u.%02uV", whole, frac);
  if (n <= 0) {
    buf[0] = '\0';
    return 0;
  }
  return n;
}

}  // namespace reader::battery
