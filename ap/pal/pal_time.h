// Copyright 2020-2021 Beken
//
// READER PAL —— 时间抽象
//
// 移植自 ESP-IDF 的 esp_timer_get_time() / vTaskDelay()。

#pragma once

#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/** 微秒级单调时钟（沿用 ESP 的 <int64_t us> 约定，便于耗时统计）。 */
int64_t pal_now_us(void);

/** 毫秒级单调时钟。 */
uint32_t pal_now_ms(void);

/** 阻塞延时。 */
void pal_delay_ms(uint32_t ms);

/** 微秒级忙等延时（用于 SPI 时序等待）。 */
void pal_delay_us(uint32_t us);

#ifdef __cplusplus
}
#endif
