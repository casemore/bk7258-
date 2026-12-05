// Copyright 2020-2021 Beken
//
// READER —— BK7258 墨水屏 TXT 阅读器（移植自 /home/mixpaff/READER, ESP32-S3）
//
// 本文件只做 C 入口：
//   1. bk_init()  —— SDK 组件初始化（时钟 / PM / WiFi / CLI ...）
//   2. 打印芯片 / 内存 / 引脚信息
//   3. 启动 C++ 阅读器核心 reader_app_start()
//   4. 注册调试 CLI（A5 触摸接入前用它驱动 UI）
//
// 交互方式：本项目没有物理按键，也没有休眠；
// A5 阶段之前用串口 CLI 驱动 UI 进行调试。

#define CRLF "\r\n"

#include <components/system.h>
#include <modules/pm.h>
#include <os/mem.h>
#include <os/os.h>

#include "bk_private/bk_init.h"
#include "sys_driver.h"

#include "board_pins.h"
#include "reader/app.h"
#include "reader/reader_sdcard.h"
#include "reader/reader_ui_bridge.h"

/* reader_ipc.c：CP 串口 `reader ...` 的 IPC 接收端 */
int reader_ipc_init(void);

/* 由 ram_regions.csv 生成（build/<proj>/partitions/ram_regions.h） */
#include "ram_regions.h"

#define TAG "reader"

/* AP 用 -nostdlib 链接，不带 crtbegin/crti。一旦 .init_array 真的进镜像，
 * 全局构造函数的注册代码就会引用下面两个 CRT 符号，需要自己补：
 *   __dso_handle  —— __cxa_atexit 的 DSO 句柄（拿它的地址，值无所谓）
 *   _fini         —— newlib __libc_fini_array 的退出回调
 * 本工程没有卸载/退出流程，空的即可。 */
void *__dso_handle = NULL;
void _fini(void) {}

/* C++ 全局构造函数表（链接脚本 bk7258_ap_bsp.ld 提供）。
 * AP 的启动流程不调 __libc_init_array()，SDK 又在 CONFIG_GCOV 关闭时把
 * .init_array 丢掉，导致 g_ui / g_session / g_current_sd_name 这些全局
 * 对象从未构造 —— 全零的 std::string 一旦 clear() 就写空指针。
 * 这里在 bk_init() 之后手动跑一遍（堆/日志此时已就绪）。 */
extern void (*__init_array_start[])(void);
extern void (*__init_array_end[])(void);

static void run_cpp_global_constructors(void)
{
    unsigned count = 0;

    for (void (**ctor)(void) = __init_array_start; ctor < __init_array_end; ctor++) {
        if (*ctor != NULL) {
            (*ctor)();
            count++;
        }
    }

    BK_LOGI(TAG, "ran %u C++ global constructors" CRLF, count);
}

static int pin_is_set(int pin) { return pin >= 0; }

static bool reader_validate_pins(void)
{
    bool ok = true;

    const struct { const char *name; int pin; } required[] = {
        {"EPD_CS",   PIN_EPD_CS},
        {"EPD_DC",   PIN_EPD_DC},
        {"EPD_RST",  PIN_EPD_RST},
        {"EPD_BUSY", PIN_EPD_BUSY},
        {"EPD_SCLK", PIN_EPD_SCLK},
        {"EPD_MOSI", PIN_EPD_MOSI},
    };

    for (unsigned i = 0; i < sizeof(required) / sizeof(required[0]); i++) {
        if (!pin_is_set(required[i].pin)) {
            BK_LOGW(TAG, "pin not configured: %s" CRLF, required[i].name);
            ok = false;
        }
    }

    if (!ok) {
        BK_LOGE(TAG, "board pins incomplete; edit projects/reader/ap/board_pins.h" CRLF);
    }
    return ok;
}

/* 读 PM 的 CPU 时钟寄存器，打印实际频率。bk_pm_module_vote_cpu_freq()
 * 只保证 mailbox 命令发出，CP 超时也会返回 BK_OK，所以不能只看返回值。 */
static void reader_log_actual_cpu_freq(void)
{
    const uint32_t reg8 = REG_READ(SOC_SYS_REG_BASE + 8 * 4);
    const uint32_t reg4 = REG_READ(SOC_SYS_REG_BASE + 4 * 4);
    const uint32_t reg5 = REG_READ(SOC_SYS_REG_BASE + 5 * 4);
    const uint32_t src = (reg8 >> 4) & 0x3u;
    const uint32_t div0 = ((reg4 >> 4) & 0x1u)
                              ? (reg8 & 0xFu) + 1
                              : ((reg8 & 0xFu) + 1) * 2;
    const uint32_t div1 = ((reg5 >> 4) & 0x1u)
                              ? (reg8 & 0xFu) + 1
                              : ((reg8 & 0xFu) + 1) * 2;
    const uint32_t base_mhz = (src == 3u) ? 480u : (src == 2u ? 320u : 0u);
    if (base_mhz != 0u) {
        BK_LOGI(TAG, "actual CPU freq: CPU0=%u MHz, CPU1/CPU2=%u MHz (src=%u div0=%u div1=%u)" CRLF,
                (unsigned)(base_mhz / div0), (unsigned)(base_mhz / div1),
                (unsigned)src, (unsigned)div0, (unsigned)div1);
    } else {
        BK_LOGI(TAG, "actual CPU freq: src=%u div0=%u div1=%u reg8=0x%x" CRLF,
                (unsigned)src, (unsigned)div0, (unsigned)div1,
                (unsigned)reg8);
    }
}

static void reader_log_board(void)
{
    BK_LOGI(TAG, "========================================================" CRLF);
    BK_LOGI(TAG, "READER on BK7258 (Armino AVDK SMP)" CRLF);
    BK_LOGI(TAG, "  cores=%d core_id=%d" CRLF, CONFIG_CPU_CNT, rtos_get_core_id());
#if defined(__ARM_FEATURE_DSP)
    BK_LOGI(TAG, "  cortex-m33 DSP extension: enabled" CRLF);
#else
    BK_LOGI(TAG, "  cortex-m33 DSP extension: disabled" CRLF);
#endif
    BK_LOGI(TAG, "  SRAM  0x%08x size=%u KB" CRLF, (unsigned)CONFIG_SRAM_BASE,
            (unsigned)(CONFIG_SRAM_CAPACITY / 1024));
    BK_LOGI(TAG, "  PSRAM 0x%08x size=%u KB" CRLF, (unsigned)CONFIG_PSRAM_BASE,
            (unsigned)(CONFIG_PSRAM_CAPACITY / 1024));
    BK_LOGI(TAG, "  AP PSRAM heap 0x%08x size=%u KB" CRLF,
            (unsigned)CONFIG_AP_PSRAM_HEAP_ADDR,
            (unsigned)(CONFIG_AP_PSRAM_HEAP_SIZE / 1024));
    BK_LOGI(TAG, "  EPD pins cs=%d dc=%d rst=%d busy=%d sclk=%d mosi=%d" CRLF,
            PIN_EPD_CS, PIN_EPD_DC, PIN_EPD_RST, PIN_EPD_BUSY,
            PIN_EPD_SCLK, PIN_EPD_MOSI);
    BK_LOGI(TAG, "  TP  pins scl=%d sda=%d int=%d rst=%d pwr=%d" CRLF,
            PIN_TP_I2C_SCL, PIN_TP_I2C_SDA, PIN_TP_INT, PIN_TP_RST, PIN_TP_POWER);
    BK_LOGI(TAG, "  display 480x800 1bpp, SPI mode0 / MSB first" CRLF);
    BK_LOGI(TAG, "  input: capacitive touch only (no buttons); no sleep" CRLF);
    BK_LOGI(TAG, "========================================================" CRLF);
}

int main(void)
{
    bk_init();

    /* 必须先于任何 C++ 全局对象的使用（g_ui 等在 reader_app_start 里）。 */
    run_cpp_global_constructors();

    reader_log_board();
    reader_validate_pins();

    /* AP 默认只有 60 MHz（CP 的 CONFIG_CPU_DEFAULT_FREQ_60M）。本机不休眠，
     * 而分页索引、排版、灰度抖动都是纯 CPU 活，所以启动时直接投票 480 MHz
     * 并一直保持。借用本工程未使用的 LIN 槽位；不写 PM_DEV_ID_DEFAULT，避免
     * 改掉 PM 的"默认频率"语义。 */
    {
        const bk_err_t freq_result =
            bk_pm_module_vote_cpu_freq(PM_DEV_ID_LIN, PM_CPU_FRQ_480M);
        if (freq_result == BK_OK) {
            BK_LOGI(TAG, "CPU frequency: 480 MHz (permanent vote)" CRLF);
        } else {
            BK_LOGW(TAG, "cannot raise CPU frequency to 480 MHz: %d" CRLF,
                    freq_result);
        }
        reader_log_actual_cpu_freq();
    }

    /* 调试 CLI：reader up|down|ok|back|double|state|dir */
    if (reader_cli_init() != 0) {
        BK_LOGW(TAG, "CLI registration failed" CRLF);
    }

    /* CP 串口 `reader ...` 的 IPC 接收端（reader_ipc.c）。AP 自己的 CLI
     * 在本固件里够不到，实际入口是这条通道。 */
    if (reader_ipc_init() != 0) {
        BK_LOGW(TAG, "reader IPC channel unavailable" CRLF);
    }

    if (reader_app_start() != 0) {
        BK_LOGE(TAG, "reader core failed to start" CRLF);
    }

    BK_LOGI(TAG, "READER running; use `reader` CLI to drive the UI" CRLF);

    for (;;) {
        rtos_delay_milliseconds(1000);
    }

    return 0;
}
