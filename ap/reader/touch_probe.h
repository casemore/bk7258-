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

/* 开机自检：只起 I2C 读寄存器，**不复位面板**，不阻塞启动。
 * 面板复位由随后调用它的 bk_tp_driver_init() 完成（唯一一次）。
 * 失败时扫描常见地址，输出通信结果供实板排查。
 * 驱动初始化是否成功仍由 driver_init 决定。 */
void reader_touch_probe(void);

/* 完整诊断：硬复位 TP（RST 低 50ms → 高 → 等待至少 300ms），校验寄存器读写
 * 并读取 ID。比 reader_touch_probe() 多约 350ms，只在开机自检或驱动初始化
 * 失败后调用 —— 那时才需要回答"IC 到底在不在总线上"。 */
void reader_touch_probe_full(void);

#ifdef __cplusplus
}
#endif
