// 电池电压采样：GPIO1 / ADC13（BAT_ADC）+ GPIO23 / BAT_CTL。
//
// 为什么必须独立任务：
//   AP 侧的 bk_adc_*() 全是 saradc_client 的 IPC 封装（saradc_client.c），
//   真正的转换在 CP（cp/middleware/driver/saradc/adc_driver.c）。一次完整
//   采样要走十来个 mailbox 往返，耗时几十到几百毫秒。放进 touch_task
//   （10ms 轮询 + 负责刷屏）会明显拖慢触摸响应和翻页。
//
// 为什么关断用高阻：
//   Q1 是 AO3401A（P 沟道），栅极由 R2 上拉到 BAT。输出高电平 3.3V 时
//   Vgs = 3.3 - Vbat，满电 4.2V 只有 -0.9V，正好卡在 Vgs(th) 上，Q1 可能
//   半开、分压器持续漏电。高阻则 Vgs = 0，可靠截止。详见 board_pins.h。

#pragma once

#include <cstdint>
#include <string_view>

#include "pal/pal_err.h"

namespace reader::battery {

// 读 KV 标定值、把 BAT_CTL 置高阻、把 GPIO1 映射到 ADC13。可重复调用（幂等）。
reader_err_t init();

// 立刻采样一次（阻塞，几十~几百 ms）。成功时更新缓存与显示串。
reader_err_t sample_now();

// 缓存值。从未成功采样过时返回 false。
bool last_mv(uint16_t* out);

// 给 UI 用的显示串，例如 "4.05V"；无有效读数时为 "--"。
// 返回的 string_view 指向模块内部静态缓冲，下一次刷新前有效。
std::string_view label();

// 起后台采样任务（30s 一次，低优先级，不抢 UI）。
reader_err_t start_task();

// 采样任务发现"显示值真的变了"时置位；由 touch_task 取走并重绘 ——
// 这样 render_current() 仍然只在触摸任务里发生，不必加锁。
bool take_redraw_request();

// ── 现场标定（给 CLI 用）──────────────────────────────────────────
//
// 用法：先用万用表量电池，再告诉固件"现在实际是多少"，由固件反算增益。
// 不需要手算系数，也不需要重新烧录。
//
// 只做一个数据点时无法区分增益误差和偏移误差，所以这里按**比例**修正
// （offset 保持 0）：分压电阻的误差本来就是比例误差，ADC 增益误差也是。
reader_err_t calibrate_to(uint16_t actual_mv);

// 读回当前生效的标定值。
void get_calibration(int32_t* scale_permille, int32_t* offset_mv);

// 恢复出厂默认（2000 / 0）并落盘。
reader_err_t reset_calibration();

}  // namespace reader::battery
