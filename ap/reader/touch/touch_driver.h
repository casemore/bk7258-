#pragma once

#include "pal/pal_err.h"

#include <cstdint>

#include "touch/gesture.h"

// READER 触摸驱动
//
// 把 Beken 的 tp 驱动（middleware/driver/tp + bk_peripheral 面板组件）
// 封装成"down/move/up + 时间戳"的数据源，交给 gesture::Recognizer。
//
// 面板型号由 SDK 自动探测（GT911 / GT1151 / FT6336 / HY4633 / CST816D）。
// 引脚必须通过 board_pins.h 覆盖默认值：SDK 默认吃 GPIO6(INT)/GPIO9(RST)/GPIO38(PWR)，
// 不覆盖会抢别人的脚。

namespace reader::touch {

/**
 * 启动触摸驱动。
 * @param screen_width  逻辑屏宽（480）
 * @param screen_height 逻辑屏高（800）
 * @return READER_OK 表示驱动已启动；否则调用方应回退到 CLI 输入。
 */
reader_err_t driver_init(int screen_width, int screen_height);

void driver_deinit(void);

/** 驱动是否可用。 */
bool driver_ready(void);

/** 探测到的面板名称，例如 "GT911"；不可用时返回 "none"。 */
const char* driver_panel_name(void);

/**
 * 取一个原始触摸事件。
 * @param out_down true=按下/移动（pressed），false=抬起
 * @param out_point 逻辑坐标
 * @param out_ms 时间戳（毫秒）
 * @param wait_ms 等待首个事件的时间，默认立即返回
 * @return 有事件返回 true
 */
bool driver_poll(bool* out_down, Point* out_point, uint32_t* out_ms, uint32_t wait_ms = 0);

/*** 把面板原始坐标映射到逻辑屏坐标（含镜像/旋转）；无面板时原样返回。 */
Point driver_map(Point raw);

}  // namespace reader::touch
