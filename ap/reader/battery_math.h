// 电池电压的纯逻辑部分：中值滤波、分压标定、格式化、合法性判断。
//
// 这里刻意**完全不碰浮点**：
//   1. 嵌入式 newlib 的 printf 不一定带浮点支持，格式化路径用整数最安全；
//   2. 整数运算在宿主机单元测试里可以逐位比对，不受编译器浮点实现影响。
//
// 单位统一用毫伏（mV）。本文件不 include 任何 SDK 头，宿主机可直接编译。

#pragma once

#include <cstdint>

namespace reader::battery {

// 分压比：原理图 R14 = R15 = 100k，精确 1/2，即 scale = 2.000。
//
// 存成 permille（千分比）而不是百分比的倍率，是为了用整数算的同时保留
// 0.001 的调整精度：实测若发现固定比例偏差，改 KV 里的
// battery/scale_permille（例如 2105 = ×2.105）即可，不必改代码。
constexpr int32_t kDefaultScalePermille = 2000;
constexpr int32_t kDefaultOffsetMv      = 0;

// 合法范围。超出即认为"没接电池 / 采样异常 / 标定写错"，不当成有效读数。
// 本板是单节锂电，工作区 3.0~4.2V；留一点余量到 2.5~4.6V。
constexpr uint16_t kMinValidMv = 2500;
constexpr uint16_t kMaxValidMv = 4600;

// 三取中值：一次采样偶尔会撞上瞬态干扰（Q1 刚导通、屏幕刷新干扰），
// 中值比平均更抗单点毛刺，而且不需要缓存历史。
uint16_t median3(uint16_t a, uint16_t b, uint16_t c);

// 把引脚上的毫伏换算成电池电压：
//   pin_mv * scale_permille / 1000 + offset_mv
// 结果被夹到 [0, 60000]，避免标定参数写错时溢出成天文数字。
uint16_t to_battery_mv(uint16_t pin_mv, int32_t scale_permille, int32_t offset_mv);

// 是否落在可信区间 [kMinValidMv, kMaxValidMv] 内。
bool is_valid(uint16_t battery_mv);

// 格式化：4050 -> "4.05V"（两位小数，永不写浮点）。
// 返回写入的字符数（不含结尾 '\0'）；buf 太小（< 6 字节）时返回 0 并置空串。
int format_volts(char* buf, unsigned size, uint16_t battery_mv);

}  // namespace reader::battery
