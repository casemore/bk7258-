// Copyright 2020-2021 Beken
#include "pal_time.h"

#include <arch_delay.h>
#include <driver/aon_rtc.h>
#include <os/os.h>

int64_t pal_now_us(void)
{
    /* 64 位 AON RTC，不受 32 位 ms 计数 49 天回绕影响 */
    return (int64_t)bk_aon_rtc_get_us();
}

uint32_t pal_now_ms(void)
{
    return rtos_get_time();
}

void pal_delay_ms(uint32_t ms)
{
    rtos_delay_milliseconds(ms);
}

void pal_delay_us(uint32_t us)
{
    arch_delay_us(us);
}
