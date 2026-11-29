#pragma once

// READER 触摸自检 —— 在 SDK 的 bk_tp_driver_init() 之前跑一次。
//
// SDK 的 tp 驱动在探测失败时只打一行 "no tp sensor found!"，
// 无法区分「引脚没配好」「I2C 没通」「IC 型号/地址不对」。
// 本探测直接用公开的 I2C API 读 FT6336 的 ID 寄存器，把结果讲清楚。
//
// 实现语言是 C（touch_probe.c），所以这里保持 C 链接，方便 C/C++ 两处调用。

#ifdef __cplusplus
extern "C" {
#endif

/* 硬复位 TP（RST 低 → 20ms → 高），读 CIPHER 寄存器验证 IC；
 * 失败时扫一遍常见地址，区分「总线不通」和「型号不对」。
 * 全程用日志输出，不影响返回值（驱动失败仍由 driver_init 决定）。 */
void reader_touch_probe(void);

#ifdef __cplusplus
}
#endif
