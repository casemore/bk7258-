// battery_math 宿主机单元测试。
//
// 这里测的是"把引脚毫伏换成电池电压"这一段纯逻辑：中值、分压、合法性、
// 格式化。采样本身（ADC/IPC）无法在宿主机上跑，由实机验证覆盖。

#include "battery_math.h"

#include <cassert>
#include <cstdio>
#include <cstring>

using namespace reader::battery;

namespace {

void test_median() {
  assert(median3(100, 900, 500) == 500);
  assert(median3(500, 100, 900) == 500);
  assert(median3(900, 500, 100) == 500);
  assert(median3(7, 7, 7) == 7);
  // 单点毛刺被压掉：中间那个极端值不能胜出。
  assert(median3(4000, 0, 4020) == 4000);
}

void test_divider() {
  // 1/2 分压：引脚 2025mV -> 电池 4050mV
  assert(to_battery_mv(2025, 2000, 0) == 4050);
  assert(to_battery_mv(1500, 2000, 0) == 3000);

  // 标定比例：2050 * 2030 / 1000 = 4161（截断）
  assert(to_battery_mv(2050, 2030, 0) == 4161);

  // 偏移校正
  assert(to_battery_mv(2025, 2000, -30) == 4020);
  assert(to_battery_mv(2025, 2000, 25) == 4075);

  // 0 引脚电压 + 负偏移必须夹到 0，不能下溢成 65535。
  assert(to_battery_mv(0, 2000, -30) == 0);

  // 参数写错时夹到 60000，不能溢出。
  assert(to_battery_mv(65535, 4000, 0) == 60000);
}

void test_validity() {
  assert(!is_valid(0));
  assert(!is_valid(kMinValidMv - 1));
  assert(is_valid(kMinValidMv));
  assert(is_valid(3700));
  assert(is_valid(kMaxValidMv));
  assert(!is_valid(kMaxValidMv + 1));
  assert(!is_valid(60000));
}

void test_format() {
  char buf[12];

  assert(format_volts(buf, sizeof buf, 4050) > 0);
  assert(std::strcmp(buf, "4.05V") == 0);

  assert(format_volts(buf, sizeof buf, 3000) > 0);
  assert(std::strcmp(buf, "3.00V") == 0);

  assert(format_volts(buf, sizeof buf, 400) > 0);
  assert(std::strcmp(buf, "0.40V") == 0);

  assert(format_volts(buf, sizeof buf, 4200) > 0);
  assert(std::strcmp(buf, "4.20V") == 0);

  // 两位小数是截断而不是四舍五入：4059 -> 4.05V。
  assert(format_volts(buf, sizeof buf, 4059) > 0);
  assert(std::strcmp(buf, "4.05V") == 0);

  // 缓冲区太小：返回 0 且置空串。
  assert(format_volts(buf, 4, 4050) == 0);
  assert(buf[0] == '\0');

  // nullptr 不能崩。
  assert(format_volts(nullptr, 12, 4050) == 0);
}

// 现场标定：由"实测值 / 当前显示值"反算新比例，再验证全量程收敛。
//
// 这是实机那次 4.12V 实测 / 3.99V 显示的直接回归测试。
void test_field_calibration() {
  // 实测 4120mV，当前显示 3990mV -> 新比例 = 2000 * 4120 / 3990
  const int32_t next = (int32_t)((2000LL * 4120) / 3990);
  assert(next == 2065);

  // ADC 只报 1995mV（引脚真实 2060mV），用新比例应还原出 4119mV。
  assert(to_battery_mv(1995, next, 0) == 4119);

  // 全量程一致性：增益误差是乘性的，修正后各点都应贴合。
  const int32_t scale = next;
  struct { uint16_t actual; uint16_t pin_adc; } kCases[] = {
      {4200, 2033}, {4120, 1995}, {4000, 1936}, {3800, 1840},
      {3600, 1743}, {3400, 1646}, {3000, 1452},
  };
  for (const auto& c : kCases) {
    const int32_t shown = to_battery_mv(c.pin_adc, scale, 0);
    const int32_t err = shown - (int32_t)c.actual;
    assert(err >= -10 && err <= 10);
  }
}

}  // namespace

int main() {
  test_median();
  test_divider();
  test_validity();
  test_format();
  test_field_calibration();
  std::printf("battery math ok\n");
  return 0;
}
