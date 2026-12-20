// READER EPD 驱动 —— 板厂例程 GDEQ0426T82-T01C_Arduino.ino 的逐条移植
//
// 目标屏：GDEQ0426T82-T01C（SSD1677，原生 800x480，竖屏 480x800 使用）
// 引脚：SCK=GPIO2  CS=GPIO3  MOSI=GPIO4  BUSY=GPIO20  RST=GPIO21  DC=GPIO22
//
// 命令序列、LUT 表、延时、函数划分都照抄例程；本文件只替换底层传输：
//   例程 SPI_Write / EPD_W21_WriteCMD / WriteDATA / ReadDATA / READBUSY
//   -> BK7258 SPI1（大块数据走 DMA）
//
// 帧缓冲转换见 epd_frame_to_ram()：逻辑竖屏 480x800 -> 控制器 RAM
// （RAM-X = 逻辑 y，RAM-Y = 逻辑 x，100 字节/行）。

#include "epd_driver.h"

#include <stdbool.h>
#include <string.h>

#include <driver/gpio.h>
#include <driver/spi.h>

#include "gpio_driver.h"   /* gpio_dev_unmap() */

#include "board_pins.h"
#include "pal/pal_log.h"
#include "pal/pal_mem.h"
#include "pal/pal_rtos.h"
#include "pal/pal_time.h"
#include "text_aa.h"

#define TAG "reader.epd"

#define EPD_WIDTH               EPD_WIDTH_PX
#define EPD_HEIGHT              EPD_HEIGHT_PX
#define EPD_ARRAY               EPD_FRAME_BYTES   /* 48000 */

/* 例程是软 SPI，没有给时钟上限。按需求取 20MHz。
 *
 * ★ 实际时钟不等于这个值：SDK 用 APLL 98MHz / (2 * clk_div) 分频，
 *   且 clk_div 是整除截断（spi_hal.c:161）。
 *   98 / (2*20) = 2.45 -> div=2 -> 实际 24.5MHz。
 *   SSD1677 串行时钟上限是 20MHz，24.5MHz 属于超一点频。
 *   如果实机出现花屏/丢行，改成 16MHz（div=3，实际 16.3MHz）。 */
#define EPD_SPI_BAUD_HZ         (20 * 1000 * 1000)

/* ★ 必须小于 4096：spi_struct.h:73 的 tx_trans_len 只有 12 bit，
 *   传 4096 会被掩成 0（一个字节都不发，且不报错）。 */
#define EPD_SPI_CHUNK           (2048)

/* 例程 Epaper_READBUSY() 是死等；这里加超时，屏没接时不至于卡死。 */
#define EPD_BUSY_TIMEOUT_MS     (10000)
#define EPD_BUSY_POLL_MS        (2)

#define EPD_LUT_BYTES           (112)
#define EPD_LUT_REG_BYTES       (105)
#define EPD_IMAGE_LUT_BYTES     (110)

/* ================= 灰度波形参数 =================
 *
 * LUT 的 100..104 字节是帧周期（每字节两个 4-bit 码）。留 0 时
 * 实测一帧约 90ms；Papyrix 对同一控制器用 0x8f。缩短帧周期后
 * 每帧电荷变少，所以下面所有剂量（擦除/重建帧数）都是配套的，不能
 * 单独改帧率。灰度偏浅或擦除残留时先把帧数调大，不要盲目回退。 */
#define EPD_GRAY_FRAME_RATE_CODE    (0x8f)
/* 16 级灰度一次激活可能跑 40+ 帧，超时给足。 */
#define EPD_GRAY16_MAX_TIMEOUT_MS   (15000)

/* ================= 例程 LUT 表（112 字节，原样复制） ================= */

// 0--5
static const uint8_t WS_0_5[EPD_LUT_BYTES] = {
    0xAA, 0x48, 0x55, 0x44, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x55, 0x48, 0xAA, 0x88, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0xAA, 0x48, 0x55, 0x44, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x55, 0x48, 0xAA, 0x88, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x1E, 0x23, 0x21, 0x23, 0x00, 0x28, 0x01, 0x28, 0x01, 0x03,
    0x1B, 0x19, 0x05, 0x03, 0x01, 0x05, 0x00, 0x08, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x22, 0x22, 0x22, 0x22, 0x22, 0x17, 0x41, 0xA8, 0x32, 0x48,
    0x00, 0x00,
};

// 5--10
static const uint8_t WS_5_10[EPD_LUT_BYTES] = {
    0xAA, 0x48, 0x55, 0x44, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x55, 0x48, 0xAA, 0x88, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0xAA, 0x48, 0x55, 0x44, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x55, 0x48, 0xAA, 0x88, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x1E, 0x23, 0x05, 0x02, 0x00, 0x2B, 0x01, 0x2B, 0x01, 0x02,
    0x1B, 0x19, 0x05, 0x03, 0x00, 0x05, 0x00, 0x07, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x22, 0x22, 0x22, 0x22, 0x22, 0x17, 0x41, 0xA8, 0x32, 0x48,
    0x00, 0x00,
};

// 10--15
static const uint8_t WS_10_15[EPD_LUT_BYTES] = {
    0xAA, 0x48, 0x55, 0x44, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x55, 0x48, 0xAA, 0x88, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0xAA, 0x48, 0x55, 0x44, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x55, 0x48, 0xAA, 0x88, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x14, 0x1A, 0x0B, 0x06, 0x00, 0x21, 0x01, 0x21, 0x01, 0x02,
    0x18, 0x16, 0x05, 0x03, 0x00, 0x04, 0x00, 0x05, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x22, 0x22, 0x22, 0x22, 0x22, 0x17, 0x41, 0xA8, 0x32, 0x48,
    0x00, 0x00,
};

// 15--20
static const uint8_t WS_15_20[EPD_LUT_BYTES] = {
    0xA2, 0x48, 0x51, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x54, 0x48, 0xA8, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0xA2, 0x48, 0x51, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x54, 0x48, 0xA8, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x0D, 0x0D, 0x08, 0x05, 0x00, 0x0F, 0x01, 0x0F, 0x01, 0x04,
    0x0D, 0x0D, 0x05, 0x05, 0x00, 0x03, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
    0x22, 0x22, 0x22, 0x22, 0x22, 0x17, 0x41, 0xA8, 0x32, 0x48,
    0x00, 0x00,
};

// 20--80
static const uint8_t WS_20_80[EPD_LUT_BYTES] = {
    0xA0, 0x48, 0x54, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x50, 0x48, 0xA8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0xA0, 0x48, 0x54, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x50, 0x48, 0xA8, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x1A, 0x14, 0x00, 0x00, 0x00, 0x0D, 0x01, 0x0D, 0x01, 0x02,
    0x0A, 0x0A, 0x03, 0x00, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
    0x22, 0x22, 0x22, 0x22, 0x22, 0x17, 0x41, 0xA8, 0x32, 0x48,
    0x00, 0x00,
};

// 80--127  Fast
static const uint8_t WS_80_127[EPD_LUT_BYTES] = {
    0xA8, 0x00, 0x55, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x54, 0x00, 0xAA, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0xA8, 0x00, 0x55, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x54, 0x00, 0xAA, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x0C, 0x0D, 0x0B, 0x01, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x0A, 0x0A, 0x05, 0x0B, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01, 0x01,
    0x22, 0x22, 0x22, 0x22, 0x22, 0x17, 0x41, 0xA8, 0x32, 0x30,
    0x00, 0x00,
};

/* 4 级图片灰度生产波形（FreeInk X4 lut_factory_quality；110 字节：
 * 0..104 LUT，105 VGH，106..108 VSH1/VSH2/VSL，109 VCOM）。
 * 单次 0x22=0xCC 激活的绝对 4 级波形，50 帧，帧率 0x22。 */
static const uint8_t kWaveImageGray4[EPD_IMAGE_LUT_BYTES] = {
    0x00, 0x4A, 0x88, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x80, 0x62, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x88, 0x60, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0xA8, 0x44, 0x04, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x08, 0x0B, 0x02, 0x03, 0x00, 0x0C, 0x02, 0x07, 0x02, 0x00,
    0x01, 0x00, 0x02, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x01,
    0x22, 0x22, 0x22, 0x22, 0x22, 0x17, 0x41, 0xA8, 0x32, 0x30,
};

/* 控制器 RAM 顺序的帧缓冲。放静态区，保证 DMA 源在内部 SRAM。 */
static uint8_t s_ram[EPD_ARRAY] __attribute__((aligned(32)));
/* 整屏填充用的常量块。 */
static uint8_t s_fill[1024];

static bool s_platform_ready = false;
static bool s_ready = false;
static bool s_bus_stuck = false;    /* init 期间 BUSY 一直高：屏没响应 */
static bool s_dma_fail_logged = false;
static reader_mutex_t s_lock = NULL;
static epd_partial_busy_hook_t s_partial_busy_hook = NULL;

/* 面板当前是否带电。TextAA 用 0x22=0xCC 刷新，低两位不带 ANALOG_OFF|CLOCK_OFF，
 * 所以它自己不会下电；单色通路的 0xC7/0xFF 每次都自带下电。
 * 放在这里是因为图片灰度通路（prepare_custom_gray）也要读它。
 *
 * ── 下电策略（2026-12 改）──────────────────────────────────────────
 * 只有图片通路会下电，其余时候（阅读页、主菜单、文件列表、设置…）一律保持
 * 上电。原因：TextAA 每刷一次都下电的话，下一次刷新又要 0x22=0xC0 升压
 * （82ms），而 UI 交互是连续的（翻菜单、改设置、翻页），这个开销每次都要付。
 *
 * 图片是唯一例外，而且必须下电：灰度矩阵每一级都靠绝对剂量得到灰阶，它假定
 * 起点是"完全擦白"，而 prepare_custom_gray() 的硬件复位在带电状态下是热复位，
 * 拉不回 OTP 校准值。所以进图片通路时先下电、再复位，拿到干净的冷启动。
 * 图片波形本身用的 0xC7 也带 ANALOG_OFF|CLOCK_OFF，刷完自然是下电状态。 */
static bool s_power_on = false;

static void busy_probe(void);
/* 定义在 TextAA 段；图片通路在它前面就要用。 */
static void leave_textaa(bool need_old_plane);
/* 定义在 TextAA 段；图片通路的 prepare_custom_gray() 在硬件复位前要用。 */
static void epd_power_off(uint32_t settle_ms);

/* ===============================================================
 * 底层：例程 SPI_Write / EPD_W21_WriteCMD / WriteDATA / ReadDATA
 * =============================================================== */

static int spi_write(const uint8_t *data, uint32_t len)
{
    if (data == NULL || len == 0)
        return 0;

    if (len <= EPD_SPI_CHUNK)
        return (bk_spi_write_bytes(SPI_ID_1, data, len) == BK_OK) ? 0 : -1;

#if (CONFIG_SPI_DMA)
    /* 大块走 DMA（内部按 SPI_MAX_LENGTH 分块）。源长度保持 4 字节对齐。 */
    if ((len % 4u) == 0) {
        bk_err_t err = bk_spi_dma_write_bytes(SPI_ID_1, data, len);
        if (err == BK_OK)
            return 0;
        /* 灰度平面在 PSRAM 里，DMA 不支持时每个平面都会失败；
         * 只打一次，后面静默走 FIFO，避免日志淹没屏幕刷新。 */
        if (!s_dma_fail_logged) {
            PAL_LOGW(TAG, "DMA write(%u) failed: %d; falling back to FIFO "
                     "(further failures not logged)", (unsigned)len, err);
            s_dma_fail_logged = true;
        }
    }
#endif

    for (uint32_t off = 0; off < len; ) {
        uint32_t chunk = len - off;
        if (chunk > EPD_SPI_CHUNK)
            chunk = EPD_SPI_CHUNK;
        if (bk_spi_write_bytes(SPI_ID_1, data + off, chunk) != BK_OK) {
            PAL_LOGE(TAG, "SPI write failed at %u/%u", (unsigned)off, (unsigned)len);
            return -1;
        }
        off += chunk;
    }
    return 0;
}

/* ★ 输出高低只能用 bk_gpio_set_output_high/low()。
 *   不能调用 bk_gpio_set_value()：它把整个 gpio_num[i] 配置寄存器
 *   直接写成 0/1（gpio_ll.h:42），output_en/input_en/pull 全部被冲掉，
 *   引脚当场失效。这是 BK7258 这个 SDK 的坑。 */
static void EPD_W21_WriteCMD(uint8_t command)
{
    bk_gpio_set_output_low(PIN_EPD_DC);   /* D/C# 0 = command */
    if (spi_write(&command, 1) != 0)
        PAL_LOGE(TAG, "cmd 0x%02X failed", command);
    bk_gpio_set_output_high(PIN_EPD_DC);
}

static void EPD_W21_WriteDATA(uint8_t datas)
{
    bk_gpio_set_output_high(PIN_EPD_DC);   /* D/C# 1 = data */
    if (spi_write(&datas, 1) != 0)
        PAL_LOGE(TAG, "data 0x%02X failed", datas);
}

/* 例程逐个字节调用 EPD_W21_WriteDATA；这里合成一次传输，命令与数据流不变。 */
static void EPD_W21_WriteDATAS(const uint8_t *datas, uint32_t len)
{
    bk_gpio_set_output_high(PIN_EPD_DC);
    if (spi_write(datas, len) != 0)
        PAL_LOGE(TAG, "data block(%u) failed", (unsigned)len);
}

static uint8_t EPD_W21_ReadDATA(void)
{
    uint8_t value = 0;
    bk_gpio_set_output_high(PIN_EPD_DC);
    if (bk_spi_read_bytes(SPI_ID_1, &value, 1) != BK_OK) {
        PAL_LOGW(TAG, "SPI read failed");
        return 0;
    }
    return value;
}

/* 例程：while (BUSY == 1);
 *
 * ★ 先等最多 20ms 让屏把 BUSY 拉高。硬件 SPI 发一个 0x20 只要几微秒，
 *   立刻读会读到"还没开始"的低电平而直接返回；例程是软 SPI（一位一位
 *   翻转），发完命令时 BUSY 已经起来了，所以没有这一步。
 *   屏没接上时 BUSY 一直低，等满 20ms 后放行，不阻塞后续命令。
 *
 * step 只用于排查：每次等待都打一行，能看出停在哪条命令。
 * timeout_ms 供灰度波形使用：16 级灰度一次激活可能跑 40+ 帧。 */
static void Epaper_wait_busy(const char *step, uint32_t timeout_ms)
{
    uint32_t waited;
    int level = 0;

    for (waited = 0; waited < 20; waited++) {
        level = (int)bk_gpio_get_input(PIN_EPD_BUSY);
        if (level != 0)
            break;
        pal_delay_ms(1);
    }
    if (level == 0) {
        /* 正常路径上很常见：0x32 写 LUT 不触发激活，BUSY 一直是低。 */
        PAL_LOGD(TAG, "BUSY stayed low @ %s (idle / no response)", step);
        return;
    }

    PAL_LOGD(TAG, "BUSY high @ %s, waiting...", step);
    waited = 0;
    while (bk_gpio_get_input(PIN_EPD_BUSY) != 0) {
        if (waited >= timeout_ms) {
            PAL_LOGE(TAG, "BUSY STUCK HIGH for %u ms @ %s (panel not responding)",
                     (unsigned)waited, step);
            s_bus_stuck = true;
            return;
        }
        pal_delay_ms(EPD_BUSY_POLL_MS);
        waited += EPD_BUSY_POLL_MS;
    }
    PAL_LOGD(TAG, "BUSY released after %u ms @ %s", (unsigned)waited, step);
}

/* 只在面板已经在忙时等它结束。Epaper_wait_busy() 开头那 20ms 是给
 * "发完 0x20、屏还没把 BUSY 拉高"留的余量；确认"上一次激活是否已结束"
 * 用不上它，BUSY 是低就立刻返回，省掉每次 20ms 的死等。 */
static void Epaper_wait_if_busy(const char *step, uint32_t timeout_ms)
{
    if (bk_gpio_get_input(PIN_EPD_BUSY) == 0)
        return;
    Epaper_wait_busy(step, timeout_ms);
}

static void Epaper_READBUSY(const char *step)
{
    Epaper_wait_busy(step, EPD_BUSY_TIMEOUT_MS);
}

/* BUSY 引脚三态探测：区分“屏在驱动高电平”和“引脚根本没人管”。
 *   float/pd/pu 都跟随内部上下拉  -> 屏没驱动（没供电 / FPC 没插好 / 线断）
 *   pd=pu=1                        -> 被强上拉，屏可能一直在忙
 *   pd=pu=0                        -> 被拉死到地 */
static void busy_probe(void)
{
    gpio_config_t cfg = {0};
    int rf, rd, ru;

    cfg.io_mode = GPIO_INPUT_ENABLE;

    cfg.pull_mode = GPIO_PULL_DISABLE;
    bk_gpio_set_config(PIN_EPD_BUSY, &cfg);
    pal_delay_ms(2);
    rf = (int)bk_gpio_get_input(PIN_EPD_BUSY);

    cfg.pull_mode = GPIO_PULL_DOWN_EN;
    bk_gpio_set_config(PIN_EPD_BUSY, &cfg);
    pal_delay_ms(2);
    rd = (int)bk_gpio_get_input(PIN_EPD_BUSY);

    cfg.pull_mode = GPIO_PULL_UP_EN;
    bk_gpio_set_config(PIN_EPD_BUSY, &cfg);
    pal_delay_ms(2);
    ru = (int)bk_gpio_get_input(PIN_EPD_BUSY);

    PAL_LOGI(TAG, "BUSY GPIO%d: float=%d pulldown=%d pullup=%d",
             PIN_EPD_BUSY, rf, rd, ru);

    if (rd != ru)
        PAL_LOGW(TAG, "  -> follows internal pull: panel is NOT driving BUSY "
                      "(no power / FPC not seated / wire open)");
    else if (rd == 1)
        PAL_LOGW(TAG, "  -> held HIGH: panel busy, or external pull-up with panel idle");
    else
        PAL_LOGW(TAG, "  -> held LOW: shorted to ground, or panel never busy");

    cfg.pull_mode = GPIO_PULL_DOWN_EN;
    bk_gpio_set_config(PIN_EPD_BUSY, &cfg);
}

/* ===============================================================
 * 平台初始化（例程 setup() 里的 pinMode 部分）
 * =============================================================== */

/* ★ 配置前必须先 gpio_dev_unmap()。
 *
 * SDK 的 bk_gpio_set_config() 一进门就检查引脚的第二功能位
 * （gpio_ll_check_func_mode_enable，bit6）；只要这一位是 1，它打印
 * "gpio has map" 然后【整条配置直接丢弃】，连 io_mode 都不设。
 *
 * GPIO20/21 是 JTAG TCK/TMS 的第 0 组复用脚，GPIO22 是 LCD_R4，
 * 上电后这几位是 1 —— 不先 unmap，RST/DC/BUSY 就一直是复用功能，
 * 表现为：输出无效、输入读回恒 1、BUSY forever high。
 * gpio_dev_unmap() 会清掉 bit6（顺带打印 "gpio: N is used" 警告，正常）。 */
static void gpio_out_init(uint8_t pin)
{
    gpio_config_t cfg = {0};

    gpio_dev_unmap(pin);

    cfg.io_mode = GPIO_OUTPUT_ENABLE;
    cfg.pull_mode = GPIO_PULL_DISABLE;
    if (bk_gpio_set_config(pin, &cfg) != BK_OK)
        PAL_LOGE(TAG, "gpio_config(out) %d failed", pin);
}

static void gpio_in_init(uint8_t pin)
{
    gpio_config_t cfg = {0};

    gpio_dev_unmap(pin);

    cfg.io_mode = GPIO_INPUT_ENABLE;
    /* 例程是 pinMode(A14, INPUT)；这里加下拉，屏没接时读成空闲而不是随机浮空。 */
    cfg.pull_mode = GPIO_PULL_DOWN_EN;
    if (bk_gpio_set_config(pin, &cfg) != BK_OK)
        PAL_LOGE(TAG, "gpio_config(in) %d failed", pin);
}

static int spi_init(void)
{
    spi_config_t cfg = {0};

    cfg.role = SPI_ROLE_MASTER;
    cfg.bit_width = SPI_BIT_WIDTH_8BITS;
    cfg.polarity = SPI_POLARITY_LOW;    /* mode 0 */
    cfg.phase = SPI_PHASE_1ST_EDGE;
    cfg.wire_mode = SPI_4WIRE_MODE;
    cfg.bit_order = SPI_MSB_FIRST;
    cfg.baud_rate = EPD_SPI_BAUD_HZ;
#if (CONFIG_SPI_DMA)
    cfg.dma_mode = SPI_DMA_MODE_ENABLE;
    cfg.spi_tx_dma_width = DMA_DATA_WIDTH_8BITS;
    cfg.spi_rx_dma_width = DMA_DATA_WIDTH_8BITS;
#else
    cfg.dma_mode = SPI_DMA_MODE_DISABLE;
#endif

    bk_err_t ret = bk_spi_init(SPI_ID_1, &cfg);
    if (ret != BK_OK) {
        PAL_LOGE(TAG, "bk_spi_init(SPI1) failed: %d", ret);
        return -1;
    }
    return 0;
}

/* 输出高/低再读回，确认 RST/DC 这两根线在板子上真的是通的。 */
static void check_out_pin(const char *name, uint8_t pin)
{
    int lo, hi;

    bk_gpio_enable_input(pin);

    bk_gpio_set_output_low(pin);
    pal_delay_us(200);
    lo = (int)bk_gpio_get_input(pin);

    bk_gpio_set_output_high(pin);
    pal_delay_us(200);
    hi = (int)bk_gpio_get_input(pin);

    PAL_LOGI(TAG, "%s GPIO%d readback: low=%d high=%d %s",
             name, pin, lo, hi, (lo == 0 && hi == 1) ? "OK" : "FAIL");
}

static int platform_init(void)
{
    if (s_platform_ready)
        return 0;

    if (PIN_EPD_CS < 0 || PIN_EPD_DC < 0 || PIN_EPD_RST < 0 ||
        PIN_EPD_BUSY < 0 || PIN_EPD_SCLK < 0 || PIN_EPD_MOSI < 0) {
        PAL_LOGE(TAG, "EPD pins incomplete; edit board_pins.h");
        return -1;
    }

    gpio_out_init(PIN_EPD_RST);
    gpio_out_init(PIN_EPD_DC);
    gpio_in_init(PIN_EPD_BUSY);
    bk_gpio_set_output_high(PIN_EPD_RST);
    bk_gpio_set_output_high(PIN_EPD_DC);

    busy_probe();
    check_out_pin("RST", PIN_EPD_RST);
    check_out_pin("DC", PIN_EPD_DC);

    if (spi_init() != 0)
        return -1;

    if (s_lock == NULL) {
        s_lock = reader_mutex_create();
        if (s_lock == NULL)
            PAL_LOGW(TAG, "mutex create failed; refresh is not protected");
    }

    s_platform_ready = true;
    /* 按 SDK 的整除分频算出实际时钟，避免日志里写 20 实际跑 24.5。 */
    const uint32_t div = 98000000u / (2u * EPD_SPI_BAUD_HZ);
    const uint32_t actual_hz = 98000000u / (2u * (div ? div : 1u));
    PAL_LOGI(TAG, "SPI1 %u MHz (requested %d, div=%u), mode0, MSB first "
             "(RST=%d DC=%d BUSY=%d)",
             (unsigned)(actual_hz / 1000000u), EPD_SPI_BAUD_HZ / 1000000,
             (unsigned)div, PIN_EPD_RST, PIN_EPD_DC, PIN_EPD_BUSY);
    return 0;
}

static bool lock(void)
{
    if (s_lock == NULL)
        return true;
    return reader_mutex_lock(s_lock);
}

static void unlock(void)
{
    if (s_lock != NULL)
        reader_mutex_unlock(s_lock);
}

/* ===============================================================
 * 以下函数逐条对应例程，顺序与例程一致
 * =============================================================== */

/* -------------------- 整屏刷新初始化 -------------------- */

static void hw_init_common(void)
{
    bk_gpio_set_output_low(PIN_EPD_RST);
    pal_delay_ms(10);
    bk_gpio_set_output_high(PIN_EPD_RST);
    pal_delay_ms(10);

    Epaper_READBUSY("hwinit/pre-swreset");
    if (s_bus_stuck) {
        PAL_LOGE(TAG, "panel does not release BUSY after reset; aborting init");
        return;
    }

    EPD_W21_WriteCMD(0x12);     /* SWRESET */
    Epaper_READBUSY("hwinit/swreset");

    EPD_W21_WriteCMD(0x18);
    EPD_W21_WriteDATA(0x80);

    EPD_W21_WriteCMD(0x0C);
    EPD_W21_WriteDATA(0xAE);
    EPD_W21_WriteDATA(0xC7);
    EPD_W21_WriteDATA(0xC3);
    EPD_W21_WriteDATA(0xC0);
    EPD_W21_WriteDATA(0x80);

    EPD_W21_WriteCMD(0x01);     /* Driver output control */
    EPD_W21_WriteDATA((EPD_WIDTH - 1) % 256);
    EPD_W21_WriteDATA((EPD_WIDTH - 1) / 256);
    EPD_W21_WriteDATA(0x02);

    EPD_W21_WriteCMD(0x3C);     /* Border waveform */
    EPD_W21_WriteDATA(0x01);

    EPD_W21_WriteCMD(0x11);     /* Data entry mode */
    EPD_W21_WriteDATA(0x03);

    EPD_W21_WriteCMD(0x44);     /* RAM-X start/end */
    EPD_W21_WriteDATA(0x00);
    EPD_W21_WriteDATA(0x00);
    EPD_W21_WriteDATA((EPD_HEIGHT - 1) % 256);
    EPD_W21_WriteDATA((EPD_HEIGHT - 1) / 256);

    EPD_W21_WriteCMD(0x45);     /* RAM-Y start/end */
    EPD_W21_WriteDATA(0x00);
    EPD_W21_WriteDATA(0x00);
    EPD_W21_WriteDATA((EPD_WIDTH - 1) % 256);
    EPD_W21_WriteDATA((EPD_WIDTH - 1) / 256);

    EPD_W21_WriteCMD(0x4E);     /* RAM-X counter = 0 */
    EPD_W21_WriteDATA(0x00);
    EPD_W21_WriteDATA(0x00);
    EPD_W21_WriteCMD(0x4F);     /* RAM-Y counter = 0 */
    EPD_W21_WriteDATA(0x00);
    EPD_W21_WriteDATA(0x00);
    Epaper_READBUSY("hwinit/config");
}

void EPD_HW_Init(void)
{
    hw_init_common();
}

void EPD_HW_Init_Fast(void)
{
    hw_init_common();

    /* TEMP (1.5s) */
    EPD_W21_WriteCMD(0x1A);
    EPD_W21_WriteDATA(0x5A);

    EPD_W21_WriteCMD(0x22);
    EPD_W21_WriteDATA(0x91);
    EPD_W21_WriteCMD(0x20);
    Epaper_READBUSY("hwinit_fast/temp");
}

/* -------------------- LUT 与更新触发 -------------------- */

void Write_LUT(const uint8_t *waveform)
{
    EPD_W21_WriteCMD(0x32);
    EPD_W21_WriteDATAS(waveform, EPD_LUT_REG_BYTES);
    /* 写 LUT 不会触发激活，BUSY 一直是低。这里原来调 Epaper_READBUSY()，
     * 每次都要等满开头那 20ms 才放行（日志里 "BUSY stayed low @ write_lut"），
     * 一次 TextAA 刷新白等 20ms。改成"已经在忙才等"。 */
    Epaper_wait_if_busy("write_lut", EPD_BUSY_TIMEOUT_MS);
    waveform += EPD_LUT_REG_BYTES;

    EPD_W21_WriteCMD(0x03);
    EPD_W21_WriteDATA(*waveform++);

    EPD_W21_WriteCMD(0x04);
    EPD_W21_WriteDATA(*waveform++);
    EPD_W21_WriteDATA(*waveform++);
    EPD_W21_WriteDATA(*waveform++);

    EPD_W21_WriteCMD(0x2C);     /* VCOM */
    EPD_W21_WriteDATA(*waveform++);
}

int Read_temp(void)
{
    uint8_t temp1, temp2;
    int tempvalue;

    EPD_W21_WriteCMD(0x18);
    EPD_W21_WriteDATA(0x80);
    EPD_W21_WriteCMD(0x22);
    EPD_W21_WriteDATA(0xB1);
    EPD_W21_WriteCMD(0x20);
    Epaper_READBUSY("read_temp/0xB1");

    EPD_W21_WriteCMD(0x1B);
    temp1 = EPD_W21_ReadDATA();
    temp2 = EPD_W21_ReadDATA();

    tempvalue = ((int)temp1 << 8) | temp2;
    tempvalue = tempvalue >> 4;     /* 12 位有效数据 */
    tempvalue = tempvalue / 16;     /* 摄氏度 */

    /* 本板 EPD 没有 MISO（board_pins.h）：这两个字节不是屏内温度。
     * 0 和 >=128 都是数据线没人驱动的典型值，按 25°C 处理。 */
    if (tempvalue == 0 || tempvalue >= 128) {
        PAL_LOGW(TAG, "Read_temp: implausible value %d (no MISO); using %d C",
                 tempvalue, EPD_DEFAULT_TEMP_C);
        return EPD_DEFAULT_TEMP_C;
    }
    return tempvalue;
}

void Write_LUT_All(void)
{
    int temp = Read_temp();

    if (temp <= 5)
        Write_LUT(WS_0_5);
    else if (temp <= 10)
        Write_LUT(WS_5_10);
    else if (temp <= 15)
        Write_LUT(WS_10_15);
    else if (temp <= 20)
        Write_LUT(WS_15_20);
    else
        Write_LUT(WS_20_80);
}

void Write_LUT_Fast(void)
{
    Write_LUT(WS_80_127);
}

void EPD_Update(void)
{
    Write_LUT_All();

    EPD_W21_WriteCMD(0x22);     /* Display Update Control */
    EPD_W21_WriteDATA(0xC7);
    EPD_W21_WriteCMD(0x20);     /* Activate Display Update Sequence */
    Epaper_READBUSY("update");
}

void EPD_Update_Fast(void)
{
    Write_LUT_Fast();

    Epaper_READBUSY("update_fast/pre");
    EPD_W21_WriteCMD(0x22);
    EPD_W21_WriteDATA(0xC7);
    EPD_W21_WriteCMD(0x20);
    Epaper_READBUSY("update_fast");
}

void EPD_Part_Update(void)
{
    EPD_W21_WriteCMD(0x22);
    EPD_W21_WriteDATA(0xFF);
    EPD_W21_WriteCMD(0x20);
    if (s_partial_busy_hook != NULL)
        s_partial_busy_hook();
    Epaper_READBUSY("part_update");
}

/* -------------------- 数据写入与显示 -------------------- */

static void write_repeat(uint8_t value)
{
    uint32_t left = EPD_ARRAY;
    memset(s_fill, value, sizeof(s_fill));
    while (left > 0) {
        uint32_t n = (left < sizeof(s_fill)) ? left : (uint32_t)sizeof(s_fill);
        EPD_W21_WriteDATAS(s_fill, n);
        left -= n;
    }
}

void EPD_WhiteScreen_ALL(const uint8_t *datas)
{
    EPD_W21_WriteCMD(0x24);
    EPD_W21_WriteDATAS(datas, EPD_ARRAY);
    EPD_Update();
}

void EPD_WhiteScreen_White(void)
{
    EPD_W21_WriteCMD(0x24);
    write_repeat(0xFF);
    EPD_Update();
}

void EPD_WhiteScreen_Black(void)
{
    EPD_W21_WriteCMD(0x24);
    write_repeat(0x00);
    EPD_Update();
}

/* 局部刷新的基线：0x24 和 0x26 写同一幅图，再整屏更新。 */
void EPD_SetRAMValue_BaseMap(const uint8_t *datas)
{
    EPD_W21_WriteCMD(0x24);
    EPD_W21_WriteDATAS(datas, EPD_ARRAY);
    EPD_W21_WriteCMD(0x26);
    EPD_W21_WriteDATAS(datas, EPD_ARRAY);
    EPD_Update();
}

void EPD_SetRAMValue_BaseMap_Fast(const uint8_t *datas)
{
    EPD_W21_WriteCMD(0x24);
    EPD_W21_WriteDATAS(datas, EPD_ARRAY);
    EPD_W21_WriteCMD(0x26);
    EPD_W21_WriteDATAS(datas, EPD_ARRAY);
    EPD_Update_Fast();
}

/* -------------------- 局部刷新 -------------------- */

void EPD_Dis_Part(unsigned int x_start, unsigned int y_start,
                  const uint8_t *datas,
                  unsigned int PART_COLUMN, unsigned int PART_LINE)
{
    unsigned int x_end, y_end;

    x_start = x_start - x_start % 8;
    x_end = x_start + PART_LINE - 1;
    y_end = y_start + PART_COLUMN - 1;

    /* Reset */
    bk_gpio_set_output_low(PIN_EPD_RST);
    pal_delay_ms(10);
    bk_gpio_set_output_high(PIN_EPD_RST);
    pal_delay_ms(10);

    EPD_W21_WriteCMD(0x18);
    EPD_W21_WriteDATA(0x80);

    EPD_W21_WriteCMD(0x3C);
    EPD_W21_WriteDATA(0x80);

    EPD_W21_WriteCMD(0x44);
    EPD_W21_WriteDATA(x_start % 256);
    EPD_W21_WriteDATA(x_start / 256);
    EPD_W21_WriteDATA(x_end % 256);
    EPD_W21_WriteDATA(x_end / 256);

    EPD_W21_WriteCMD(0x45);
    EPD_W21_WriteDATA(y_start % 256);
    EPD_W21_WriteDATA(y_start / 256);
    EPD_W21_WriteDATA(y_end % 256);
    EPD_W21_WriteDATA(y_end / 256);

    EPD_W21_WriteCMD(0x4E);
    EPD_W21_WriteDATA(x_start % 256);
    EPD_W21_WriteDATA(x_start / 256);

    EPD_W21_WriteCMD(0x4F);
    EPD_W21_WriteDATA(y_start % 256);
    EPD_W21_WriteDATA(y_start / 256);

    EPD_W21_WriteCMD(0x24);
    EPD_W21_WriteDATAS(datas, PART_COLUMN * PART_LINE / 8);

    EPD_Part_Update();
}

void EPD_Dis_PartAll(const uint8_t *datas)
{
    /* Reset */
    bk_gpio_set_output_low(PIN_EPD_RST);
    pal_delay_ms(10);
    bk_gpio_set_output_high(PIN_EPD_RST);
    pal_delay_ms(10);

    EPD_W21_WriteCMD(0x18);
    EPD_W21_WriteDATA(0x80);

    EPD_W21_WriteCMD(0x3C);
    EPD_W21_WriteDATA(0x80);

    EPD_W21_WriteCMD(0x24);
    EPD_W21_WriteDATAS(datas, EPD_ARRAY);

    EPD_Part_Update();
}

void EPD_DeepSleep(void)
{
    EPD_W21_WriteCMD(0x10);
    EPD_W21_WriteDATA(0x01);
    pal_delay_ms(100);
}

/* ===============================================================
 * 逻辑帧 -> 控制器 RAM 顺序
 *
 * 逻辑帧：480 列 x 800 行，1bpp，MSB 在左，1=白。
 * 控制器：RAM-X = 逻辑 y（0..799，每 8 个 y 打包成一字节），
 *         RAM-Y = 逻辑 x（0..479），一行 100 字节。
 * 例程的 demo 图像本身就是这个顺序；本工程必须在入口转置。
 * =============================================================== */

static void epd_frame_to_ram(const uint8_t *frame, uint8_t *ram)
{
    const int src_stride = EPD_WIDTH / 8;   /* 60 字节/行 */

    for (int x = 0; x < EPD_WIDTH; x++) {
        const uint8_t mask = (uint8_t)(0x80u >> (x & 7));
        for (int y = 0; y < EPD_HEIGHT; y += 8) {
            uint8_t value = 0;
            for (int i = 0; i < 8; i++) {
                if (frame[(y + i) * src_stride + (x >> 3)] & mask)
                    value |= (uint8_t)(0x80u >> i);
            }
            *ram++ = value;
        }
    }
}

/* ===============================================================
 * 4/16 级灰度
 *
 * 数据约定：
 *   frame2bpp  480x800，2bpp，4 像素/字节，MSB 在前，0=黑 3=白。
 *   frame16     480x800，每像素 1 字节，0=黑 15=白。
 * 灰度的 RAM1/RAM2 平面与单色帧一样是控制器顺序：
 *   RAM-X = 逻辑 y（100 字节/行），RAM-Y = 逻辑 x。
 * =============================================================== */
/* 单色局刷基线：0x24/0x26 必须都是同一幅单色图。灰度刷新会破坏它，
 * 之后第一次 PARTIAL 自动升级成 FAST（见 epd_display）。 */
static bool s_mono_baseline_valid = false;

static uint8_t pack_phases(uint8_t a, uint8_t b, uint8_t c, uint8_t d)
{
    return (uint8_t)((a << 6) | (b << 4) | (c << 2) | d);
}

static void apply_lut_frame_rate(uint8_t lut[EPD_LUT_REG_BYTES])
{
    int i;
    for (i = 100; i < EPD_LUT_REG_BYTES; i++)
        lut[i] = EPD_GRAY_FRAME_RATE_CODE;
}

static void hardware_reset_pulse(void)
{
    bk_gpio_set_output_low(PIN_EPD_RST);
    pal_delay_ms(10);
    bk_gpio_set_output_high(PIN_EPD_RST);
    pal_delay_ms(10);
}

/* 自定义灰度波形的公共前置：每次激活前把控制器恢复到已知的完整状态。
 *
 * ── 为什么必须补全 ────────────────────────────────────────────────
 * 硬件复位之后控制器寄存器回到默认值，不是本工程配置好的那一组。原先这里
 * 只补 0x18 + 0x3C，缺了下面这些（对比厂商 EPD_HW_Init_4G() 与本工程
 * hw_init_common()）：
 *
 *   0x12 SWRESET   —— 复位后必须先软复位，等 BUSY
 *   0x0C booster   —— AE C7 C3 C0 80。升压电路（VGH/VGL）的驱动能力直接
 *                     决定剂量；缺了它矩阵每一级的绝对剂量都不准
 *   0x01 driver    —— 门数与扫描方向
 *   0x11 entry     —— RAM 写入方向。复位后回到默认值，与本工程期望的
 *                     X+/Y+ 不一定一致，会让整帧 48000 字节写错位置
 *
 * 0x44/0x45/0x4E/0x4F 由随后的 write_controller_window() 写。
 *
 * ── 与 hw_init_common() 的唯一差异：0x3C = 0x80 ────────────────────
 * 灰度波形期间边框不应跟着数据跳（否则每次激活边框都被驱动），固定在 VSS。 */
static void prepare_custom_gray(void)
{
    Epaper_wait_busy("gray/pre-reset", EPD_BUSY_TIMEOUT_MS);

    /* ★ 先下电，再做硬件复位。
     *
     * TextAA 现在刷完保持上电，所以进图片通路时面板多半是带电的。而
     * hardware_reset_pulse() 在带电状态下是"热复位"：RST 拉低只复位数字
     * 逻辑，模拟电源轨（VGH/VGL）和内部振荡器还在跑，OTP 里的电压校准值
     * 拉不回来。灰度矩阵每一级都靠绝对剂量算灰阶，剂量基准漂了整幅就会
     * 发脏/偏色。
     *
     * 下电（0x22=0x03 关 ANALOG+CLOCK）再复位，等价于冷启动，和原来"每次
     * TextAA 刷完都下电"时拿到的起点完全一致。这一步只在打开图片时发生，
     * 不在翻页路径上。 */
    if (s_power_on)
        epd_power_off(1);

    hardware_reset_pulse();
    /* 硬复位后电源轨状态不再可知，按"已下电"处理，让下一次 TextAA 刷新
     * 照常升压。图片通路本来就走 0xC7 自带下电。 */
    s_power_on = false;

    EPD_W21_WriteCMD(0x12);     /* SWRESET */
    Epaper_READBUSY("gray/swreset");

    EPD_W21_WriteCMD(0x18);
    EPD_W21_WriteDATA(0x80);

    EPD_W21_WriteCMD(0x0C);     /* Booster soft-start */
    EPD_W21_WriteDATA(0xAE);
    EPD_W21_WriteDATA(0xC7);
    EPD_W21_WriteDATA(0xC3);
    EPD_W21_WriteDATA(0xC0);
    EPD_W21_WriteDATA(0x80);

    EPD_W21_WriteCMD(0x01);     /* Driver output control */
    EPD_W21_WriteDATA((EPD_WIDTH - 1) % 256);
    EPD_W21_WriteDATA((EPD_WIDTH - 1) / 256);
    EPD_W21_WriteDATA(0x02);

    EPD_W21_WriteCMD(0x3C);     /* Border：灰度期间固定 VSS */
    EPD_W21_WriteDATA(0x80);

    EPD_W21_WriteCMD(0x11);     /* Data entry mode：X+/Y+ */
    EPD_W21_WriteDATA(0x03);
}

/* 自定义灰度只写 0x32 的 105 字节，不走例程 Write_LUT 的 0x03/0x04/0x2C。 */
static void load_custom_gray_lut(const uint8_t lut[EPD_LUT_REG_BYTES])
{
    EPD_W21_WriteCMD(0x32);
    EPD_W21_WriteDATAS(lut, EPD_LUT_REG_BYTES);
}

static void write_controller_window(int ram_x0, int ram_x1,
                                    int ram_y0, int ram_y1)
{
    uint8_t x_data[4];
    uint8_t y_data[4];

    if (ram_x0 < 0) ram_x0 = 0;
    if (ram_x1 > EPD_HEIGHT - 1) ram_x1 = EPD_HEIGHT - 1;
    if (ram_y0 < 0) ram_y0 = 0;
    if (ram_y1 > EPD_WIDTH - 1) ram_y1 = EPD_WIDTH - 1;
    if (ram_x1 < ram_x0 || ram_y1 < ram_y0)
        return;

    x_data[0] = (uint8_t)ram_x0;
    x_data[1] = (uint8_t)(ram_x0 >> 8);
    x_data[2] = (uint8_t)ram_x1;
    x_data[3] = (uint8_t)(ram_x1 >> 8);
    y_data[0] = (uint8_t)ram_y0;
    y_data[1] = (uint8_t)(ram_y0 >> 8);
    y_data[2] = (uint8_t)ram_y1;
    y_data[3] = (uint8_t)(ram_y1 >> 8);

    EPD_W21_WriteCMD(0x44);
    EPD_W21_WriteDATAS(x_data, 4);
    EPD_W21_WriteCMD(0x45);
    EPD_W21_WriteDATAS(y_data, 4);
    EPD_W21_WriteCMD(0x4E);
    EPD_W21_WriteDATAS(x_data, 2);
    EPD_W21_WriteCMD(0x4F);
    EPD_W21_WriteDATAS(y_data, 2);
}

static void write_gray_precomputed_plane(const uint8_t *plane, bool ram1_plane)
{
    write_controller_window(0, EPD_HEIGHT - 1, 0, EPD_WIDTH - 1);
    EPD_W21_WriteCMD(ram1_plane ? 0x24 : 0x26);
    /* 灰度平面在 PSRAM 里，SPI DMA 能否直接读 PSRAM 没有验证过；
     * 先中转进内部 SRAM 的 s_ram，走和单色整帧完全相同的、已验证
     * 可用的 DMA 路径。48KB memcpy 相对整屏波形可以忽略。 */
    memcpy(s_ram, plane, EPD_ARRAY);
    EPD_W21_WriteDATAS(s_ram, EPD_ARRAY);
}

/* 灰度显示与关断分开：0xCC 只驱动显示（不关电源），等 BUSY 完成后由
 * epd_power_off(200) 按 0x3C=0x80 -> 0x22=0x03 -> 0x20 单独关模拟电源和
 * 时钟。参考 Free-Ink Ssd1677Driver::displayGray 的绝对灰度路径：C7 把
 * 关断位和显示放在同一次激活里，可能让灰阶驱动不完整。
 *
 * power_off=false 用于 16 级多包刷新：包间保持供电，省掉每包 200ms 下电
 * 和下一包冷启动复位；由调用方在最后一包后统一下电。 */
static void trigger_custom_gray(const char *step, uint8_t option,
                                uint32_t timeout_ms, bool power_off)
{
    EPD_W21_WriteCMD(0x22);
    EPD_W21_WriteDATA(option);
    EPD_W21_WriteCMD(0x20);
    Epaper_wait_busy(step, timeout_ms);
    if (s_bus_stuck)
        return;
    if (power_off)
        epd_power_off(200);
    else
        s_power_on = true;
}

/* 定义在图片灰度段；epd_display_gray16 要用。 */
static void mono_fast_clear_white(void);

/* 写 110 字节绝对灰度波形：0..104 进 0x32，其余是 VGH/VSH1/VSH2/VSL/VCOM
 * （0x03/0x04/0x2C）。写 LUT/电压不触发激活，不等 BUSY。 */
static void load_gray_absolute_lut(const uint8_t lut[EPD_IMAGE_LUT_BYTES])
{
    EPD_W21_WriteCMD(0x32);
    EPD_W21_WriteDATAS(lut, EPD_LUT_REG_BYTES);
    EPD_W21_WriteCMD(0x03);
    EPD_W21_WriteDATA(lut[105]);
    EPD_W21_WriteCMD(0x04);
    EPD_W21_WriteDATA(lut[106]);
    EPD_W21_WriteDATA(lut[107]);
    EPD_W21_WriteDATA(lut[108]);
    EPD_W21_WriteCMD(0x2C);
    EPD_W21_WriteDATA(lut[109]);
}

/* 4 级灰度图片刷新：X4 factory 单次激活绝对灰度波形。
 * frame16: 0=黑 .. 15=白。整图一次 0x22=0xCC，不对多个灰度桶分别激活。 */
int epd_display_image_gray4(const uint8_t *frame16)
{
    const int row_bytes = EPD_HEIGHT / 8;
    uint8_t *planes;
    uint8_t *ram_bw;
    uint8_t *ram_red;
    uint32_t started;
    int x, y;
    int rc = 0;

    if (!s_ready || s_bus_stuck || frame16 == NULL)
        return -1;
    if (!lock())
        return -1;

    planes = (uint8_t *)pal_psram_malloc(2 * EPD_ARRAY);
    if (planes == NULL) {
        PAL_LOGE(TAG, "cannot allocate image gray planes");
        unlock();
        return -1;
    }
    ram_bw = planes;
    ram_red = planes + EPD_ARRAY;

    leave_textaa(false);
    s_mono_baseline_valid = false;

    prepare_custom_gray();
    load_gray_absolute_lut(kWaveImageGray4);

    memset(ram_bw, 0, EPD_ARRAY);
    memset(ram_red, 0, EPD_ARRAY);
    for (x = 0; x < EPD_WIDTH; x++) {
        for (y = 0; y < EPD_HEIGHT; y++) {
            uint8_t level = frame16[(size_t)y * EPD_WIDTH + x];
            int bucket, code;
            size_t off;
            uint8_t mask;

            if (level > 15)
                level = 15;
            bucket = level >> 2;
            code = 3 - bucket;   /* 0=白 1=浅灰 2=深灰 3=黑 */
            off = (size_t)x * row_bytes + (size_t)(y / 8);
            mask = (uint8_t)(0x80u >> (y % 8));
            if (code & 1)
                ram_bw[off] |= mask;
            if (code & 2)
                ram_red[off] |= mask;
        }
    }

    write_gray_precomputed_plane(ram_bw, true);
    write_gray_precomputed_plane(ram_red, false);
    /* CTRL1：清掉可能残留的 BYPASS_RED，恢复正常双平面扫描。 */
    EPD_W21_WriteCMD(0x21);
    EPD_W21_WriteDATA(0x00);

    started = pal_now_ms();
    trigger_custom_gray("image 4-gray", 0xcc, EPD_GRAY16_MAX_TIMEOUT_MS,
                        true);

    pal_psram_free(planes);
    if (!s_bus_stuck) {
        PAL_LOGI(TAG, "image 4-gray done in %u ms",
                 (unsigned)(pal_now_ms() - started));
    } else {
        rc = -1;
    }
    unlock();
    return rc;
}

/* ★ 16 级灰度图片通路前的 1bpp FAST 白屏（4 级 X4 单次激活波形自带
 *   擦除相位，不走这里）。
 *
 * ── 为什么需要 ────────────────────────────────────────────────────
 *
 * 灰度矩阵的每一级都靠绝对剂量序列得到灰阶，它假设起点是"完全擦白"。
 * 关掉 TextAA 时这个前提天然成立：进图片通路前最后一次刷新是 1bpp 局刷
 * （EPD_Dis_PartAll 走 OTP 波形），屏上只有纯白和纯黑。
 *
 * 开了 TextAA 之后屏上有真正的中间灰 —— "保持"编码让上一屏已是目标状态的
 * 像素完全不驱动，墨量取决于历史，各像素不一致。矩阵的 6 帧 lead-in 从"灰"
 * 起跑压不平，浅色区起点偏灰，净剂量算得对但起点错了，结果发脏/残影。
 *
 * 修法就是最直接的一条：进图片通路前先老老实实刷一次 1bpp FAST 白屏。
 * EPD_Update_Fast() 走厂方 WS_80_127 波形（0x24/0x26 都是白），屏上无论
 * 原来是黑、白还是中间灰，都被重置到同一个干净的白。
 *
 * ── 试过但无效的做法（不要重走）──────────────────────────────────
 *   - 手搓 LUT 的 40 帧自定义擦除（VSL 擦黑 / 净驱白），在自定义 LUT 上
 *     压不掉 TextAA 的中间灰；
 *   - 显式写 0x03/0x04/0x2C 模拟寄存器（原以为 VCOM 继承 0x14 是主因）；
 *   - 每次激活前单独 0x22=0xC0 上电（booster 爬坡期欠驱动）。
 * 上面三条都让寄存器"更正确"，但都没把墨从屏上赶走 —— 真正管用的是厂方
 * 1bpp 波形本身。 */
static void mono_fast_clear_white(void)
{
    write_controller_window(0, EPD_HEIGHT - 1, 0, EPD_WIDTH - 1);
    EPD_W21_WriteCMD(0x24);
    write_repeat(0xFF);
    write_controller_window(0, EPD_HEIGHT - 1, 0, EPD_WIDTH - 1);
    EPD_W21_WriteCMD(0x26);
    write_repeat(0xFF);
    EPD_Update_Fast();
    /* EPD_Update_Fast() 用 0x22=0xC7，自带 ANALOG_OFF|CLOCK_OFF：这一步之后
     * 面板已经下电。必须记下来，否则随后的 prepare_custom_gray() 会以为还
     * 带着电、再发一次多余的下电命令（多等一个 BUSY 轮询周期）。 */
    s_power_on = false;
}

static void sort_u8(uint8_t *values, int count)
{
    int i, j;
    for (i = 1; i < count; i++) {
        const uint8_t value = values[i];
        j = i - 1;
        while (j >= 0 && values[j] > value) {
            values[j + 1] = values[j];
            --j;
        }
        values[j + 1] = value;
    }
}

/* 校准矩阵 16 级灰度：最多 3 个灰阶共享一次激活，整图可能需要
 * 多次激活，非常慢（只用于照片）。 */
int epd_display_gray16(const uint8_t *frame16)
{
    static const uint8_t kVsh1Codes[4][4] = {
        {0x4b, 0x4b, 0x4b, 0x4b},
        {0x4b, 0x4b, 0x4b, 0x4b},
        {0x4b, 0x4b, 0x4b, 0x4b},
        {0x4b, 0x4b, 0x4b, 0x4b},
    };
    static const uint8_t kVslCodes[4][4] = {
        {0x32, 0x32, 0x32, 0x32},
        {0x32, 0x32, 0x32, 0x32},
        {0x32, 0x32, 0x32, 0x32},
        {0x32, 0x32, 0x32, 0x32},
    };
    static const uint8_t kBlackFrames[4][4] = {
        {40, 40, 40, 40},
        {40, 39, 38, 37},
        {36, 35, 34, 33},
        {32, 31, 30, 29},
    };
    static const uint8_t kWhiteFrames[4][4] = {
        {0, 1, 2, 3},
        {4, 5, 6, 7},
        {8, 9, 10, 11},
        {13, 15, 21, 40},
    };
    const int kLevelsPerActivation = 3;
    const int row_bytes = EPD_HEIGHT / 8;
    const size_t pixel_count = (size_t)EPD_WIDTH * EPD_HEIGHT;
    bool present[16] = {false};
    uint32_t counts[16] = {0};
    int levels[16];
    int level_count = 0;
    int activation_count = 1;
    uint8_t *planes;
    uint8_t *ram1;
    uint8_t *ram2;
    int gray;
    int first;
    int rc = 0;
    uint32_t started;

    if (!s_ready || s_bus_stuck || frame16 == NULL)
        return -1;
    if (!lock())
        return -1;
    started = pal_now_ms();

    for (size_t i = 0; i < pixel_count; i++) {
        const uint8_t level = frame16[i];
        if (level < 16) {
            present[level] = true;
            ++counts[level];
        }
    }
    /* 浅色先刷、深色后刷，保留校准例程的刷新顺序。 */
    for (gray = 15; gray >= 0; --gray)
        if (present[gray])
            levels[level_count++] = gray;

    {
        char level_map[17];
        for (gray = 0; gray < 16; gray++)
            level_map[gray] = present[gray] ? '#' : '.';
        level_map[16] = '\0';
        PAL_LOGI(TAG, "16-gray levels 0..15 (#=present): %s", level_map);
    }

    planes = (uint8_t *)pal_psram_malloc(2 * EPD_ARRAY);
    if (planes == NULL) {
        PAL_LOGE(TAG, "cannot allocate 16-gray planes");
        unlock();
        return -1;
    }
    ram1 = planes;
    ram2 = planes + EPD_ARRAY;

    /* 先作废 TextAA 的面板/电荷历史，再开始任何控制器复位或擦屏。
     * 此后每一步都可能改变面板状态；不能等清屏完成后才宣布旧历史失效。 */
    leave_textaa(false);
    s_mono_baseline_valid = false;

    /* 矩阵剂量前先走一次 1bpp FAST 白屏，建立绝对波形起点。 */
    mono_fast_clear_white();
    if (s_bus_stuck) {
        pal_psram_free(planes);
        unlock();
        return -1;
    }

    if (level_count > 0) {
        /* 整图只冷启动一次；后续包保持供电并复用寄存器配置，只重写 LUT、
         * 双平面并重新触发。 */
        prepare_custom_gray();
        EPD_W21_WriteCMD(0x21);
        EPD_W21_WriteDATA(0x00);
    }

    for (first = 0; first < level_count && !s_bus_stuck;) {
        int count = level_count - first;
        uint32_t pack_pixels = 0;
        uint8_t cell_black[3] = {0, 0, 0};
        uint8_t cell_white[3] = {0, 0, 0};
        uint8_t group_of[16];
        uint8_t sorted_black[3];
        uint8_t sorted_white[3];
        uint8_t kind[8];
        uint8_t slot_frames[8];
        uint8_t cumulative[8];
        int slot_count = 0;
        int phases_used;
        uint8_t lut[EPD_LUT_REG_BYTES];
        int i, group, phase;

        if (count > kLevelsPerActivation) count = kLevelsPerActivation;
        /* 最深的一级总是单独激活：多组并发时最深色容易留在白色。 */
        if (count == level_count - first && count > 1) --count;

        for (i = 0; i < count; i++)
            pack_pixels += counts[levels[first + i]];
        /* 一次驱动超过半屏时逐级裁掉最深的，重新打包到后续激活。 */
        while (count > 1 && pack_pixels > pixel_count / 2) {
            pack_pixels -= counts[levels[first + count - 1]];
            --count;
        }
        ++activation_count;

        for (i = 0; i < 16; i++) group_of[i] = 3;
        for (i = 0; i < count; i++) {
            const int level = levels[first + i];
            cell_black[i] = kBlackFrames[level / 4][level % 4];
            cell_white[i] = kWhiteFrames[level / 4][level % 4];
            group_of[level] = (uint8_t)i;
            sorted_black[i] = cell_black[i];
            sorted_white[i] = cell_white[i];
        }
        sort_u8(sorted_black, count);
        sort_u8(sorted_white, count);

        /* 共享子相位时间线：Lead(6 帧 VSL) -> 上升的黑帧片段 -> 白帧片段，
         * 每格取自己剂量对应的前缀。0=hold 1=VSH1 2=VSL。 */
        kind[slot_count] = 0; slot_frames[slot_count] = 6;
        cumulative[slot_count] = 6; ++slot_count;
        for (i = 0; i < count; i++) {
            const uint8_t previous = i == 0 ? 0 : sorted_black[i - 1];
            if (sorted_black[i] != previous) {
                kind[slot_count] = 1;
                slot_frames[slot_count] = (uint8_t)(sorted_black[i] - previous);
                cumulative[slot_count] = sorted_black[i];
                ++slot_count;
            }
        }
        for (i = 0; i < count; i++) {
            const uint8_t previous = i == 0 ? 0 : sorted_white[i - 1];
            if (sorted_white[i] != previous) {
                kind[slot_count] = 2;
                slot_frames[slot_count] = (uint8_t)(sorted_white[i] - previous);
                cumulative[slot_count] = sorted_white[i];
                ++slot_count;
            }
        }

        phases_used = (slot_count + 3) / 4;
        memset(lut, 0, sizeof(lut));
        for (group = 0; group < 4; group++) {
            for (phase = 0; phase < phases_used; phase++) {
                uint8_t selectors[4] = {0, 0, 0, 0};
                int sub;
                for (sub = 0; sub < 4; sub++) {
                    const int slot = phase * 4 + sub;
                    if (slot >= slot_count)
                        break;
                    if (group >= count)
                        continue;
                    if (kind[slot] == 0) {
                        selectors[sub] = 2;
                    } else if (kind[slot] == 1) {
                        selectors[sub] = cumulative[slot] <= cell_black[group] ? 1 : 0;
                    } else {
                        selectors[sub] = cumulative[slot] <= cell_white[group] ? 2 : 0;
                    }
                }
                lut[group * 10 + phase] =
                    pack_phases(selectors[0], selectors[1],
                                selectors[2], selectors[3]);
            }
        }
        for (phase = 0; phase < phases_used; phase++) {
            int sub;
            for (sub = 0; sub < 4; sub++) {
                const int slot = phase * 4 + sub;
                lut[50 + 5 * phase + sub] =
                    (uint8_t)(slot < slot_count ? slot_frames[slot] : 1);
            }
            lut[54 + 5 * phase] = 0;  /* 该相位只跑一次 */
        }
        lut[40] = pack_phases(0, 0, 0, 0);  /* VCOM 保持 DCVCOM */
        apply_lut_frame_rate(lut);

        /* 传输平面的位编码：LUT0=(0,0) LUT1=(1,0) LUT2=(0,1) LUT3=(1,1)。 */
        memset(ram1, 0xff, EPD_ARRAY);
        memset(ram2, 0xff, EPD_ARRAY);
        for (int x = 0; x < EPD_WIDTH; x++) {
            for (int y = 0; y < EPD_HEIGHT; y++) {
                const uint8_t level = frame16[(size_t)y * EPD_WIDTH + x];
                uint8_t g;
                size_t off;
                uint8_t mask;
                if (level > 15)
                    continue;
                g = group_of[level];
                if (g == 3)
                    continue;
                off = (size_t)x * row_bytes + (size_t)(y / 8);
                mask = (uint8_t)(0x80 >> (y % 8));
                if (g != 1) ram1[off] &= (uint8_t)(~mask);
                if (g != 2) ram2[off] &= (uint8_t)(~mask);
            }
        }

        {
            const int voltage_gray = count > 0 ? levels[first] : 0;
            const uint8_t source[3] = {
                kVsh1Codes[voltage_gray / 4][voltage_gray % 4], 0xa8,
                kVslCodes[voltage_gray / 4][voltage_gray % 4]};

            EPD_W21_WriteCMD(0x04);
            EPD_W21_WriteDATAS(source, 3);
            load_custom_gray_lut(lut);
            write_gray_precomputed_plane(ram1, true);
            write_gray_precomputed_plane(ram2, false);
            trigger_custom_gray("16-gray pack", 0xcc,
                                EPD_GRAY16_MAX_TIMEOUT_MS, false);
        }

        PAL_LOGI(TAG, "16-gray pack: %d level(s), first=%d", count, levels[first]);
        first += count;
    }

    if (level_count > 0 && !s_bus_stuck)
        epd_power_off(200);
    pal_psram_free(planes);
    if (s_bus_stuck) rc = -1;
    if (rc == 0)
        PAL_LOGI(TAG, "16-gray (%d level(s), %d activation(s)) done in %u ms",
                 level_count, activation_count,
                 (unsigned)(pal_now_ms() - started));
    unlock();
    return rc;
}

/* ===============================================================
 * TextAA（文字抗锯齿：阅读页 + UI）
 *
 * 唯一的文字抗锯齿路径。3 个可见灰阶（黑/一个灰/白），靠"保持"编码
 * 跳过未变化的像素，4 帧波形 + 逐像素电荷跟踪防残影。
 *
 * 激活序列照 Free-Ink Ssd1677Driver::displayGray 的 _textAa 分支：
 *   powerOn -> 写 high 到 0x24、low 到 0x26 -> 载入文字 LUT
 *   -> 0x3C=0xC0 -> 0x21=0 -> 0x22=0xCC -> 0x20
 *
 * LUT 是 Free-Ink 从 OEM 固件 26110201 逆向的 kX4ProTextSsd1677。
 * 行含义按波形内容确定（test_text_aa.cpp 用剂量验证）：
 *   row0 = 黑（VSL 为主）
 *   row1 = 保持（几乎不驱动）
 *   row2 = 灰（VSL/VSH1 抵消）
 *   row3 = 白（VSH1 为主）
 * =============================================================== */

/* 文字 AA 专用 LUT（Free-Ink X4ProTextAaLuts.h kX4ProTextSsd1677，110 字节）。
 * 帧率 0x33，比图片灰度的 0x8f 慢——文字波形不赶时间。 */
static const uint8_t WS_TEXT_AA[EPD_LUT_BYTES] = {
    /* row0 白 */
    0x15, 0x54, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    /* row1 保持 */
    0x00, 0x80, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    /* row2 灰 */
    0xA9, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    /* row3 黑 */
    0x0A, 0xAA, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    /* L4 VCOM */
    0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
    /* TP/RP */
    0x03, 0x01, 0x02, 0x02, 0x00,
    0x02, 0x08, 0x02, 0x08, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x00,
    0x00, 0x00, 0x00, 0x00, 0x01,
    /* 帧率 0x33 */
    0x33, 0x33, 0x33, 0x33, 0x33,
    /* VGH, VSH1, VSH2, VSL, VCOM */
    0x17, 0x41, 0xA8, 0x32, 0x14,
    0x00, 0x00,
};

static textaa_t s_textaa;
static bool s_textaa_ready = false;
/* TextAA 刷完之后，控制器 0x26 里是 low 平面（灰/保持编码），不是"屏上真实
 * 图像"。下一个靠 0x26 做差分的波形（局刷）必须先把它重建回来。 */
static bool s_textaa_restore_owed = false;

/* TextAA 的两个输入平面（控制器 RAM 顺序，各 48000 字节）。
 * 原来每次刷新都 pal_psram_malloc 两个再 free，实测翻页里这一段要 60ms 上下
 * （分配 + PSRAM 上逐像素写）。改成随 TextAA 一起常驻：开启时分配，关闭时释放。 */
static uint8_t *s_textaa_bw = NULL;
static uint8_t *s_textaa_mask = NULL;

static void epd_power_off(uint32_t settle_ms);

/* 离开 TextAA：任何非 TextAA 波形刷屏后，textaa 记下的 ink[]/charge[] 就
 * 过期了，必须在下次 TextAA 刷新前作废（否则它会按过期的"上一屏"决定
 * 哪些像素可以保持不驱动 —— 直接表现为残影）。
 *
 * need_old_plane=true 时还要先把 ink 写回 0x26（照 Free-Ink 的
 * restoreTextAaBaseline）：ink 是"墨"（= ~上一屏的 high），0x26 要的是
 * "图"，所以取反。FULL/FAST/图片通路自己重写两个平面，不需要这一步。
 *
 * 调用方必须已持锁。 */
/* 显式下电：0x3C=0x80 -> 0x22=0x03 -> 0x20，等 1ms 再等 BUSY。
 *
 * 0x22 的 bit1/bit0 是 ANALOG_OFF | CLOCK_OFF：关模拟电源轨（VGH/VGL）和
 * 内部振荡器。纯命令，不碰 GPIO —— 本板 EPD 只有 SPI + DC/RST/BUSY 六根脚，
 * 没有面板电源使能脚（board_pins.h），3.3V 常供，下电只能靠控制器内部关轨。
 *
 * 照 Free-Ink Ssd1677Driver::powerOffController()。
 *
 * ── 等待时间：1ms ──────────────────────────────────────────────────
 * Free-Ink 的 200ms 是 X4 Pro 的量产实测下电时间；但它给 picco 板走的是
 * `powerOffController(bus, 1)`，注释写明"idle shutdown uses BUSY, with one
 * tick for command propagation" —— 固定延时只是为了给命令一点传播时间，真正
 * 的下电完成由随后的 waitBusy() 判断。本工程本来就每步都轮询 BUSY，所以
 * 用 1ms：每次 TextAA 刷新少等约 200ms。
 *
 * ── 为什么 TextAA 需要它 ────────────────────────────────────────────
 * 单色通路用的 0xC7 / 0xFF 都带 ANALOG_OFF|CLOCK_OFF，刷新后自动下电；
 * TextAA 用的 0xCC 低两位是 00，是唯一一条刷新后还带电的通路。
 *
 * ── 现在由谁调用 ────────────────────────────────────────────────────
 * 只有图片通路（prepare_custom_gray）。TextAA 刷完**不再**下电 —— 保持上电
 * 让下一次刷新跳过 82ms 升压，详见 s_power_on 的注释。
 *
 * 带电状态下的顾虑（图片通路必须处理）：
 *   - prepare_custom_gray() 的硬件复位在带电时是"热复位"，拉不回 OTP 校准值，
 *     所以那里先下电再复位；
 *   - 断电后 FPC 上任何扰动都会把残余电荷推到像素上（碰线浮现脏色）。
 */
static void epd_power_off(uint32_t settle_ms)
{
    EPD_W21_WriteCMD(0x3C);
    EPD_W21_WriteDATA(0x80);   /* 边框固定 VCOM，不跟着 LUT 跳 */
    EPD_W21_WriteCMD(0x22);
    EPD_W21_WriteDATA(0x03);   /* ANALOG_OFF | CLOCK_OFF */
    EPD_W21_WriteCMD(0x20);
    pal_delay_ms(settle_ms);   /* 命令传播 / 关电稳定时间，随后再等 BUSY */
    Epaper_wait_busy("power_off", EPD_BUSY_TIMEOUT_MS);
    s_power_on = false;
}

static void leave_textaa(bool need_old_plane)
{
    const bool owed = s_textaa_restore_owed;
    s_textaa_restore_owed = false;

    if (owed && need_old_plane && s_textaa_ready) {
        const uint8_t *ink = textaa_ink(&s_textaa);

        write_controller_window(0, EPD_HEIGHT - 1, 0, EPD_WIDTH - 1);
        EPD_W21_WriteCMD(0x26);
        /* ink 在 PSRAM，SPI DMA 能否直读 PSRAM 没验证过：按 1024 字节
         * 分块取反进内部 SRAM 的 s_fill，走和单色整帧相同的已验证路径。 */
        for (uint32_t off = 0; off < EPD_ARRAY; off += sizeof(s_fill)) {
            const uint32_t n = (EPD_ARRAY - off < sizeof(s_fill))
                                   ? (EPD_ARRAY - off)
                                   : (uint32_t)sizeof(s_fill);
            for (uint32_t i = 0; i < n; ++i)
                s_fill[i] = (uint8_t)~ink[off + i];
            EPD_W21_WriteDATAS(s_fill, n);
        }
        PAL_LOGI(TAG, "text aa baseline restored to 0x26");
    }

    if (s_textaa_ready)
        textaa_invalidate(&s_textaa);
}

/* 一次性上屏（调用方已持锁）。bw/mask 已是控制器 RAM 顺序的两个输入。 */
static int textaa_display_locked(const uint8_t *bw, const uint8_t *mask)
{
    int rc = 0;
    const uint32_t t_start = pal_now_ms();
    uint32_t t_poweron = 0;

    if (!s_textaa_ready) {
        PAL_LOGE(TAG, "text aa not allocated");
        return -1;
    }

    /* 灰掩码喂进 low/high 两个平面（stage 期望整幅、y 连续）。
     *
     * ★ 行数是【平面行数】EPD_WIDTH(480)，不是逻辑帧行数 EPD_HEIGHT(800)：
     *   平面是控制器 RAM 顺序，wb = EPD_HEIGHT/8 = 100 字节/行，
     *   EPD_ARRAY = 48000 = 100 x 480，所以平面只有 480 行。
     *   textaa_init() 传的 h 也是这个 480，两边必须一致。 */
    textaa_begin(&s_textaa, bw);
    textaa_stage(&s_textaa, 0, mask, 0, EPD_WIDTH);
    textaa_stage(&s_textaa, 1, mask, 0, EPD_WIDTH);
    if (!textaa_compose(&s_textaa)) {
        PAL_LOGE(TAG, "text aa compose failed (rows %u/%u, failed=%d)",
                 (unsigned)s_textaa.rows[0], (unsigned)s_textaa.rows[1],
                 (int)s_textaa.failed);
        textaa_invalidate(&s_textaa);
        return -1;
    }

    s_mono_baseline_valid = false;

    /* 上电：只有面板确实下过电才升压（约 82ms）。
     *
     * TextAA 刷完保持上电（s_power_on 保持 true），所以连续翻页、翻菜单都能
     * 跳过这一步。唯一会把它置 false 的是图片通路：prepare_custom_gray() 先
     * 下电再复位，图片刷完也自然下电，下一次回到文字界面才需要重新升压。 */
    if (!s_power_on) {
        EPD_W21_WriteCMD(0x22);
        EPD_W21_WriteDATA(0xC0);   /* CLOCK_ON | ANALOG_ON */
        EPD_W21_WriteCMD(0x20);
        Epaper_wait_busy("textaa/poweron", EPD_BUSY_TIMEOUT_MS);
        if (s_bus_stuck) {
            textaa_invalidate(&s_textaa);
            return -1;
        }
        s_power_on = true;
        t_poweron = pal_now_ms() - t_start;
    }

    /* high -> 0x24，low -> 0x26（照 Free-Ink 的写入顺序）。 */
    write_controller_window(0, EPD_HEIGHT - 1, 0, EPD_WIDTH - 1);
    memcpy(s_ram, textaa_high(&s_textaa), EPD_ARRAY);
    EPD_W21_WriteCMD(0x24);
    EPD_W21_WriteDATAS(s_ram, EPD_ARRAY);
    memcpy(s_ram, textaa_low(&s_textaa), EPD_ARRAY);
    EPD_W21_WriteCMD(0x26);
    EPD_W21_WriteDATAS(s_ram, EPD_ARRAY);

    /* 载入文字 LUT，不静音任何行。
     *
     * Free-Ink 的 loadLut(bus, _textLut, _textAa.holdsGray() ? 1 : -1) 只在
     * holdsGray() 为真时静音 row1（保持行），那是 EEGO 面板的 setHoldGray
     * 特殊模式。X4 默认 false -> silentRow = -1 -> 全部行正常加载。
     *
     * 我之前无条件把前 10 字节清零（= row0），既静音错了行，又让"保持"
     * 编码的像素完全不驱动 —— 首帧没有 history 时灰像素本该驱动，却因为
     * 落到保持行而没动，表现为字空心。 */
    Write_LUT(WS_TEXT_AA);

    /* 边界 hold at VCOM；0x21 = CTRL1_NORMAL，两个平面都参与。 */
    EPD_W21_WriteCMD(0x3C);
    EPD_W21_WriteDATA(0xC0);
    EPD_W21_WriteCMD(0x21);
    EPD_W21_WriteDATA(0x00);
    EPD_W21_WriteCMD(0x22);
    EPD_W21_WriteDATA(0xCC);   /* CLOCK_ON|ANALOG_ON|MODE_SELECT|DISPLAY_START */
    EPD_W21_WriteCMD(0x20);

    /* 电荷历史在波形跑的同时更新（两个平面已在控制器 RAM 里）。
     * code = LUT 行索引 = (low<<1)|high；参数顺序 {黑, 保持, 灰, 白}
     * 对应 LUT 行 0/1/2/3。 */
    textaa_finish(&s_textaa,
                  textaa_dose(WS_TEXT_AA, 0),   /* black  行0 */
                  textaa_dose(WS_TEXT_AA, 1),   /* hold   行1 */
                  textaa_dose(WS_TEXT_AA, 2),   /* gray   行2 */
                  textaa_dose(WS_TEXT_AA, 3));  /* white  行3 */
    Epaper_wait_busy("textaa/refresh", EPD_BUSY_TIMEOUT_MS);

    if (s_bus_stuck) {
        textaa_invalidate(&s_textaa);
        rc = -1;
    } else {
        /* ★ 下电策略（2026-12 改）：TextAA 刷完不再下电。
         *
         * 0x22=0xCC 的低两位是 00，不带 ANALOG_OFF|CLOCK_OFF，所以刷完面板
         * 本来就带电 —— 之前是显式补一次下电把它关掉，等于每刷一次 UI 就
         * 上下电一次，下一次刷新又要 82ms 升压。现在保持上电，s_power_on
         * 保持 true，后续刷新直接跳过升压。
         *
         * 唯一的下电点是图片通路（见 prepare_custom_gray）：灰度矩阵需要冷
         * 启动，那里会先下电再硬件复位。所以"打开图片之后才自动下电"。
         *
         * 控制器 RAM 保留（0x22=0xCC 不是 0x10 深睡），局刷的 0x26 基线不受
         * 影响；长时间带电不影响电荷追踪（median 稳定、无残影，实测）。 */
        s_power_on = true;

        /* 屏上现在是 TextAA 画面：0x26 里是 low 平面，局刷前必须重建。 */
        s_textaa_restore_owed = true;
        /* 一行汇总，替代原来每次刷新 4~5 行 BUSY 日志（串口 115200，
         * 每行本身也要几毫秒）。poweron 是 0x22=0xC0 那一步的耗时，
         * 正常 80~100ms；波形耗时 = total - poweron - 平面写入。 */
        PAL_LOGI(TAG, "text aa refresh done: total=%ums poweron=%ums median=%d",
                 (unsigned)(pal_now_ms() - t_start), (unsigned)t_poweron,
                 s_textaa.median);
    }

    return rc;
}

/* 两个输入平面随 TextAA 常驻（调用方已持锁）。分配在 epd_textaa_enable()。 */
static int textaa_inputs_ready(void)
{
    return (s_textaa_bw != NULL && s_textaa_mask != NULL) ? 0 : -1;
}

/* ===============================================================
 * 应用层入口
 * =============================================================== */

/* TextAA：分配/释放 13 个平面的 PSRAM（480x800 需 624 KB）。
 * 只在设置里开启 TextAA 时分配，避免白占内存。 */
int epd_textaa_enable(bool enabled)
{
    if (!lock())
        return -1;
    if (enabled) {
        if (s_textaa_ready) {
            unlock();
            return 0;
        }
        const size_t bytes = (size_t)EPD_ARRAY * TEXTAA_PLANES;
        uint8_t *storage = (uint8_t *)pal_psram_malloc(bytes);
        if (storage == NULL) {
            PAL_LOGE(TAG, "cannot allocate text aa planes (%u bytes)",
                     (unsigned)bytes);
            unlock();
            return -1;
        }
        /* 两个输入平面也一次分配好，之后每次刷新复用：翻页时不再 malloc/free
         * 96KB（实测这一段占一次 TextAA 刷新的 60ms 左右）。 */
        s_textaa_bw = (uint8_t *)pal_psram_malloc(EPD_ARRAY);
        s_textaa_mask = (uint8_t *)pal_psram_malloc(EPD_ARRAY);
        if (s_textaa_bw == NULL || s_textaa_mask == NULL) {
            PAL_LOGE(TAG, "cannot allocate text aa inputs (%u bytes each)",
                     (unsigned)EPD_ARRAY);
            if (s_textaa_bw != NULL) pal_psram_free(s_textaa_bw);
            if (s_textaa_mask != NULL) pal_psram_free(s_textaa_mask);
            s_textaa_bw = s_textaa_mask = NULL;
            pal_psram_free(storage);
            unlock();
            return -1;
        }
        textaa_init(&s_textaa, storage, EPD_HEIGHT / 8, EPD_WIDTH);
        s_textaa_ready = true;
        PAL_LOGI(TAG, "text aa enabled (%u + 2x%u bytes)",
                 (unsigned)bytes, (unsigned)EPD_ARRAY);
        unlock();
        return 0;
    }
    if (s_textaa_ready) {
        /* 释放 TextAA 缓冲前先恢复其欠写的 0x26 单色旧帧。
         * 这与后续局刷离开 TextAA 时的基线修复一致。 */
        leave_textaa(true);
        pal_psram_free(s_textaa.storage);
        memset(&s_textaa, 0, sizeof(s_textaa));
        s_textaa_ready = false;
        s_textaa_restore_owed = false;
        if (s_textaa_bw != NULL) pal_psram_free(s_textaa_bw);
        if (s_textaa_mask != NULL) pal_psram_free(s_textaa_mask);
        s_textaa_bw = s_textaa_mask = NULL;
        PAL_LOGI(TAG, "text aa disabled");
    }
    unlock();
    return 0;
}

/* TextAA 上屏（阅读页：2bpp 绝对灰度帧）。
 * 失败返回 -1，调用方应回退到 epd_display() 单色整屏。 */
int epd_display_textaa(const uint8_t *frame2bpp)
{
    int result;

    if (!s_ready || s_bus_stuck || frame2bpp == NULL)
        return -1;
    if (!lock())
        return -1;
    if (textaa_inputs_ready() != 0) {
        PAL_LOGE(TAG, "text aa inputs not allocated");
        unlock();
        return -1;
    }
    textaa_build_inputs(frame2bpp, EPD_WIDTH, EPD_HEIGHT, s_textaa_bw, s_textaa_mask);
    result = textaa_display_locked(s_textaa_bw, s_textaa_mask);
    unlock();
    return result;
}

/* TextAA 上屏（UI：1bpp 图形层 + 2bpp 文字灰阶层）。
 * 失败返回 -1，调用方应回退到 epd_display() 单色整屏。 */
int epd_display_textaa_dual(const uint8_t *frame1bpp, const uint8_t *gray2bpp,
                            bool inverted)
{
    int result;

    if (!s_ready || s_bus_stuck || frame1bpp == NULL || gray2bpp == NULL)
        return -1;
    if (!lock())
        return -1;
    if (textaa_inputs_ready() != 0) {
        PAL_LOGE(TAG, "text aa inputs not allocated");
        unlock();
        return -1;
    }
    textaa_build_inputs_dual(frame1bpp, gray2bpp, EPD_WIDTH, EPD_HEIGHT,
                             inverted, s_textaa_bw, s_textaa_mask);
    result = textaa_display_locked(s_textaa_bw, s_textaa_mask);
    unlock();
    return result;
}

int epd_init(void)
{
    if (s_ready)
        return 0;
    if (platform_init() != 0)
        return -1;
    if (!lock())
        return -1;

    /* 上电只做硬件复位 + 配置，不刷屏。
     *
     * 例程 loop() 开场是 EPD_HW_Init -> WhiteScreen_White -> delay(1s) ->
     * EPD_HW_Init_Fast -> 写基线，一共闪三次（两次整屏 + 一次快刷）。
     * 本工程开机后紧接着就显示主菜单，所以这里只保留 EPD_HW_Init；
     * 首屏由 app 以 EPD_REFRESH_FAST 一次刷出（约 1.7s，只闪一次）。
     * FAST 波形用到的 LUT 由 EPD_Update_Fast() 自己写，不依赖
     * EPD_HW_Init_Fast()（它尾部 0x22=0x91 会额外触发一次刷屏）。 */
    s_bus_stuck = false;
    s_mono_baseline_valid = false;
    /* 硬复位后控制器 RAM 回到默认，TextAA 记的屏上状态全部作废；
     * 电源轨也随复位回到未知，按"已下电"处理。 */
    s_power_on = false;
    s_textaa_restore_owed = false;
    if (s_textaa_ready)
        textaa_invalidate(&s_textaa);
    EPD_HW_Init();
    if (s_bus_stuck) {
        unlock();
        return -1;
    }

    s_ready = true;
    unlock();
    PAL_LOGI(TAG, "ready");
    return 0;
}

int epd_is_ready(void)
{
    return (s_ready && !s_bus_stuck) ? 1 : 0;
}

void epd_set_partial_busy_hook(epd_partial_busy_hook_t hook)
{
    s_partial_busy_hook = hook;
}

/* 显式下电（应用层用）。目前只有一处需要：图片通路自己会在 prepare_custom_gray()
 * 里下电，TextAA 则一律保持上电，所以这个入口保留给调试/未来休眠使用。
 * 面板没带电时是空操作。 */
int epd_power_down(void)
{
    if (!s_ready || s_bus_stuck)
        return -1;
    if (!lock())
        return -1;
    if (s_power_on)
        epd_power_off(1);
    unlock();
    return 0;
}

int epd_display(const uint8_t *frame, epd_refresh_mode_t mode)
{
    if (!s_ready || s_bus_stuck || frame == NULL)
        return -1;
    if (!lock())
        return -1;

    /* 灰度刷新改写了 0x24/0x26，单色局刷基线已经不可信。此时把
     * PARTIAL 升级成 FAST：FAST 会把同一幅图同时写进两个平面，
     * 顺便重建基线（只多一次整屏波形）。 */
    if (mode == EPD_REFRESH_PARTIAL && !s_mono_baseline_valid) {
        PAL_LOGI(TAG, "no mono baseline (gray refresh); partial upgraded to fast");
        mode = EPD_REFRESH_FAST;
    }

    /* 离开 TextAA：ink[]/charge[] 记的是"屏上实际状态"，任何别的波形刷完
     * 就过期了。局刷（EPD_Dis_PartAll）靠 0x26 做差分，必须先把 ink 写回
     * 0x26；FULL/FAST 自己把同一幅图写进两个平面，不需要。 */
    leave_textaa(mode == EPD_REFRESH_PARTIAL);

    /* 灰度/窗口刷新会把 0x44/0x45 改成小窗口。单色整帧波形自己不做
     * 复位，必须先恢复全屏窗口，否则 48000 字节会写错位置。
     * PARTIAL 的 EPD_Dis_PartAll 会硬件复位，寄存器回到默认值。 */
    if (mode != EPD_REFRESH_PARTIAL)
        write_controller_window(0, EPD_HEIGHT - 1, 0, EPD_WIDTH - 1);

    epd_frame_to_ram(frame, s_ram);

    switch (mode) {
    case EPD_REFRESH_FULL:
        EPD_SetRAMValue_BaseMap(s_ram);         /* 0x24 + 0x26 + EPD_Update */
        break;
    case EPD_REFRESH_FAST:
        EPD_SetRAMValue_BaseMap_Fast(s_ram);    /* 0x24 + 0x26 + EPD_Update_Fast */
        break;
    case EPD_REFRESH_PARTIAL:
        EPD_Dis_PartAll(s_ram);                 /* 0x22 = 0xFF */
        break;
    default:
        unlock();
        return -1;
    }

    const bool failed = s_bus_stuck;
    if (!failed) {
        /* 0xC7 / 0xFF 都带 ANALOG_OFF|CLOCK_OFF，刷完是下电状态。 */
        s_power_on = false;
        if (mode != EPD_REFRESH_PARTIAL)
            s_mono_baseline_valid = true;
    }
    unlock();
    return failed ? -1 : 0;
}

int epd_clear(uint8_t value)
{
    if (!s_ready)
        return -1;
    if (!lock())
        return -1;

    leave_textaa(false);

    write_controller_window(0, EPD_HEIGHT - 1, 0, EPD_WIDTH - 1);
    if (value)
        EPD_WhiteScreen_White();
    else
        EPD_WhiteScreen_Black();
    /* 清屏只写 0x24，0x26 还是旧内容，不能当单色局刷基线。 */
    s_mono_baseline_valid = false;
    s_power_on = false;   /* 0xC7 自带 ANALOG_OFF|CLOCK_OFF */

    unlock();
    return 0;
}

void epd_sleep(void)
{
    if (!s_ready)
        return;
    if (!lock())
        return;

    /* 深睡后控制器 RAM 内容不可信，TextAA 的屏上记录一并作废。 */
    leave_textaa(false);
    EPD_DeepSleep();
    s_power_on = false;
    s_ready = false;
    unlock();
}

void epd_selftest(void)
{
    if (!s_ready)
        return;
    if (!lock())
        return;

    leave_textaa(false);

    write_controller_window(0, EPD_HEIGHT - 1, 0, EPD_WIDTH - 1);
    PAL_LOGI(TAG, "selftest: all white");
    EPD_WhiteScreen_White();
    pal_delay_ms(800);

    PAL_LOGI(TAG, "selftest: all black");
    EPD_WhiteScreen_Black();
    pal_delay_ms(800);

    PAL_LOGI(TAG, "selftest: white again");
    EPD_WhiteScreen_White();
    s_mono_baseline_valid = false;
    s_power_on = false;

    unlock();
}
