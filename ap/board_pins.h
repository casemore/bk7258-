// Copyright 2020-2021 Beken
//
// READER 板级引脚定义 —— 唯一引脚来源。
//
// 设计约定
// --------
//   * 引脚已全部定案（见下面各节）。改动只改这个文件 + usr_gpio_cfg.h 两处。
//   * -1 表示"不配置"，reader_validate_pins() 会在启动时报告缺失。
//   * usr_gpio_cfg.h 里 GPIO_DEFAULT_DEV_CONFIG 的表项与此处必须一致：
//     第二功能（SDIO / SPI1 / 触摸 I2C）在开机 gpio_hal_default_map_init()
//     时被套用，所以"引脚复用"必须写在那张表里，而不是运行时改。
//
// 已验证的硬件约束（见 SDK 源码）
// ------------------------------
//   * SDIO 4 线固定在 GPIO14~19（第一功能就是 SDIO），由 usr_gpio_cfg.h 配置。
//   * 墨水屏走 SPI1：GPIO2=SCK / 3=CSN / 4=MOSI，见 spi_ll.h:41-44。
//     （★ 不要照抄旧笔记的"SPI0 组 B：44=SCK 45=CSN" —— 那张映射表
//      GPIO_SPI0_MAP_TABLE 的第二行 CSN/SCK 是写反的，见 SDK 缺陷说明。）
//   * 触摸 I2C1 走 GPIO42=SCL / 43=SDA（第一功能）。
//   * 触摸驱动（middleware/driver/tp/tp_driver.c:51-56）默认吃 GPIO6(INT)/
//     GPIO9(RST)，是宏默认值而非 Kconfig，必须在 ap/CMakeLists.txt 用 -D 覆盖。

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

/* ============================================================
 * 电子墨水屏 (EPD, 4 线 SPI) —— 已定案，走 SPI1
 *
 * ★ 为什么是 SPI1 而不是 SPI0：
 *   GPIO2/3/4 在 bk7258 的第一功能分别是 SPI1_SCK / SPI1_CSN / SPI1_MOSI
 *   （gpio_map.h:30-32），而 spi_ll.h:41-44 的 SPI1_LL_*_PIN 正好也是
 *   SCK=2 / CSN=3 / MOSI=4 / MISO=5 —— 与实测接法逐一吻合。
 *
 * ★ 顺带避开了一个 SDK 缺陷：
 *   GPIO_SPI0_MAP_TABLE（gpio_map.h:260-264）第二行把 CSN 和 SCK 写反了
 *   （BIT64(44) 标成 SPI0_CSN，实际 44 是 SPI0_SCK）。SPI_Set_Pin(1) 走的是
 *   gpio_dev_map() 逐个绑定，不碰那张表，所以本项目不受影响。
 *   但要记住：以后谁想用 GPIO44~47 做 SPI0，就得自己纠正那张表。
 * ============================================================ */
#ifndef PIN_EPD_CS
#define PIN_EPD_CS          (3)     /* -> SPI1 CSN */
#endif
#ifndef PIN_EPD_DC
#define PIN_EPD_DC          (22)    /* 数据/命令选择；低=命令，高=数据 */
#endif
#ifndef PIN_EPD_RST
#define PIN_EPD_RST         (21)    /* 复位；低有效 */
#endif
#ifndef PIN_EPD_BUSY
#define PIN_EPD_BUSY        (20)    /* 忙信号输入；高电平=忙 */
#endif
#ifndef PIN_EPD_SCLK
#define PIN_EPD_SCLK        (2)     /* -> SPI1 SCK */
#endif
#ifndef PIN_EPD_MOSI
#define PIN_EPD_MOSI        (4)     /* -> SPI1 MOSI */
#endif

/* EPD 没有 MISO。但 SPI1 的 MISO 被 SDK 固定在 GPIO5（spi_ll.h:44），
 * 而板上 GPIO5 接的是 sd_det。SD 驱动当前未启用插入检测
 * （CONFIG_SDCARD_CHECK_INSERTION_EN=n），所以 GPIO5 让给 SPI1 是安全的。
 * 若将来要恢复热插拔检测，必须改为在 SPI1 空闲期手动把 GPIO5 切回 GPIO。 */
#ifndef PIN_SD_DET
#define PIN_SD_DET          (5)     /* sd_det，仅供启动时打印一次，勿占用 */
#endif

/* ============================================================
 * SD 卡：4 线 SDIO 固定在 GPIO14~19，由 usr_gpio_cfg.h 配置
 * 这里只声明可选的 3.3V LDO 使能脚
 * ============================================================ */
#ifndef PIN_SD_LDO_CTRL
#define PIN_SD_LDO_CTRL     (-1)    /* 参考设计是 GPIO13；板子不用就保持 -1 */
#endif

/* ============================================================
 * 电容触摸屏 —— 已定案：FT6336U，I2C1（GPIO42/43）
 *
 * ★ 引脚选得对的证据：gpio_map.h:70-71 里 GPIO42/43 的第一功能就是
 *   GPIO_DEV_I2C1_SCL / GPIO_DEV_I2C1_SDA。
 *   tp_driver.c:60 的 TP_I2C_ID 被写死为 1，正好匹配，无需覆盖。
 *
 * ★ 两个必须覆盖的 SDK 宏默认值（不是 Kconfig！）见 ap/CMakeLists.txt：
 *     tp_driver.c:51-56   TP_RST_GPIO_ID = GPIO_9   → 强制 -D 成 40
 *                         TP_INT_GPIO_ID = GPIO_6   → 强制 -D 成 41
 *   不覆盖的话驱动会先去抢 GPIO9 / GPIO6。
 *   TP_POWER_CTRL_GPIO_ID(GPIO_38) 由 TP_POWER_CTRL_EN=0 关掉，不会碰 38。
 *
 * FT6336 的 RSTN 低有效，复位后进入 Active 模式。
 * 规格书表 3-5 要求复位后至少等待 300ms。
 * I2C 七位地址为 0x38，SDK 默认期望 CIPHER(0xA3)=0x64。
 * ============================================================ */
#ifndef PIN_TP_I2C_SCL
#define PIN_TP_I2C_SCL      (42)    /* -> I2C1 SCL */
#endif
#ifndef PIN_TP_I2C_SDA
#define PIN_TP_I2C_SDA      (43)    /* -> I2C1 SDA */
#endif
#ifndef PIN_TP_INT
#define PIN_TP_INT          (41)    /* 触摸中断输入，下降沿 */
#endif
#ifndef PIN_TP_RST
#define PIN_TP_RST          (40)    /* 复位，低有效 */
#endif
#ifndef PIN_TP_POWER
#define PIN_TP_POWER        (-1)    /* 本板无独立供电脚，3.3V 常供 */
#endif

/* ============================================================
 * 电池电压检测
 *
 * 电路（BAT 为电池正极）：
 *
 *        BAT ──┬────────── R2(100k) ──┬── Q1 栅极
 *              │                      │
 *              └──── Q1 源极      Q1(AO3401A, P 沟道)
 *                       │             │
 *                       └──── 漏极 ── R14(100k) ──┬── BAT_ADC ── GPIO1 (ADC13)
 *                                                 │
 *                                            R15(100k)
 *                                                 │
 *                                                GND
 *
 * BAT_CTL = Q1 栅极 = GPIO23
 *
 * ★ BAT_CTL 低电平导通，但**关断必须用高阻，不能输出高电平**：
 *   AO3401A 的 Vgs(th) 是 -0.5V ~ -1.0V。输出 3.3V 时 Vgs = 3.3 - Vbat，
 *   满电 4.2V 只有 -0.9V，正好卡在阈值上，Q1 可能半开、分压器持续漏电。
 *   高阻时 R2 把栅极拉回 BAT，Vgs = 0，Q1 可靠截止（空闲零漏电）。
 *   见 battery.cpp 的 ctl_high_z() / ctl_enable()。
 *
 * ★ 分压比 1/2：4.2V 电池在引脚上是 2.1V，接近 ADC 线性区上限（约 2V）。
 *   软件带两点标定（KV 键 battery/scale_permille、battery/offset_mv）。
 *
 * ★ GPIO1 ⇔ ADC13 是硬件写死的，见 soc/adc_map.h 的 ADC_DEV_MAP：
 *       {ADC_13, GPIO_1, GPIO_DEV_ADC13}
 *   通道号不能随便换。GPIO1 原本记作 UART1 RXD，本板 UART 不使用它
 *   （CONFIG_UART_PRINT_PORT=1 实际只用到 TXD=GPIO0），整块让给 ADC13。
 * ============================================================ */
#ifndef PIN_BAT_ADC
#define PIN_BAT_ADC         (1)     /* -> ADC13（ADC_DEV_MAP 固定映射） */
#endif
#ifndef PIN_BAT_CTL
#define PIN_BAT_CTL         (23)    /* 栅极：低=导通测量，高阻=关断 */
#endif

/* ============================================================
 * 串口（日志/CLI）——由 SDK 决定，这里只做记录
 * CONFIG_UART_PRINT_PORT=1 => UART1: TXD=GPIO0
 * ★ RXD(GPIO1) 本板未使用：GPIO1 已分配给 BAT_ADC（ADC13）。
 * ============================================================ */

#ifdef __cplusplus
}
#endif
