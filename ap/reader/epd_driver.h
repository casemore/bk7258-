// READER EPD 驱动接口
//
// 板厂例程 A32-GDEQ0426T82-T01C（SSD1677）的逐条移植：
//   GDEQ0426T82-T01C_Arduino.ino 里的命令序列、LUT、时序、函数划分
//   全部照抄，只换底层传输。
//
// 目标屏：GDEQ0426T82-T01C，原生 800x480，产品按竖屏 480x800 使用。
// 逻辑帧缓冲：480 列 x 800 行，1bpp，MSB 在左，1=白 0=黑。
//
// 与例程的差异（只有这五处）：
//   1. 软 SPI -> BK7258 SPI1。整帧 48000 字节必须走 DMA：
//      bk_spi_write_bytes 的 tx_trans_len 只有 12 bit（最多 4095）。
//   2. 例程 Read_temp() 用 SDA 回读屏内温度计；本板 EPD 没有 MISO
//      （board_pins.h），读回的不是屏温。读到 0 / >=128 时按
//      EPD_DEFAULT_TEMP_C（25°C）处理，即选 WS_20_80 档。
//   3. 例程的 demo 图像本身就是控制器 RAM 顺序；本工程的帧缓冲是
//      逻辑竖屏，所以 epd_display() 入口先做 8x8 转置。
//   4. Epaper_READBUSY() 先等最多 20ms 让屏把 BUSY 拉高（硬件 SPI 发
//      命令只要几微秒；例程是软 SPI，所以没有这一步），并加 10s 超时
//      防止屏没接时卡死。
//   5. 例程 loop() 开场是清屏 + 快速初始化（会闪三次）；本工程 epd_init()
//      只做 EPD_HW_Init()，首屏由应用以 EPD_REFRESH_FAST 刷一次。
//
// 下面 EPD_* 函数的 datas 参数一律是控制器 RAM 顺序：
//   RAM-X = 逻辑 y（0..799，8 像素/字节），RAM-Y = 逻辑 x（0..479），
//   共 100 字节/行 x 480 行 = 48000 字节，X 方向先走。

#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define EPD_WIDTH_PX        (480)
#define EPD_HEIGHT_PX       (800)
#define EPD_FRAME_BYTES     ((EPD_WIDTH_PX * EPD_HEIGHT_PX) / 8)   /* 48000 */
#define EPD_GRAY_BYTES      ((EPD_WIDTH_PX * EPD_HEIGHT_PX) / 4)   /* 96000, 2bpp */
#define EPD_GRAY16_BYTES    (EPD_WIDTH_PX * EPD_HEIGHT_PX)         /* 384000, 8bpp */

#define EPD_DEFAULT_TEMP_C  (25)

/* 对应例程的三个刷新入口：
 *   FULL    EPD_SetRAMValue_BaseMap      -> 按温度选 LUT + 0x22=0xC7
 *   FAST    EPD_SetRAMValue_BaseMap_Fast -> WS_80_127 + 0x22=0xC7
 *   PARTIAL EPD_Dis_PartAll              -> 0x22=0xFF（OTP 波形，不闪） */
typedef enum {
    EPD_REFRESH_FULL    = 0,
    EPD_REFRESH_FAST    = 1,
    EPD_REFRESH_PARTIAL = 2,
} epd_refresh_mode_t;

/* 应用层入口（app.cpp 使用）。
 *   epd_init()  上电走例程 loop() 开场：整屏初始化 -> 清屏 -> 1s ->
 *               快速初始化 -> 写基线（例程那步是 demo 图，这里换白屏）。
 *   epd_display()  frame 为 480x800 1bpp 逻辑帧（48000 字节），内部转置
 *               后调用对应的例程函数。返回 0 成功，-1 失败。 */
int epd_init(void);
int epd_is_ready(void);
int epd_display(const uint8_t *frame, epd_refresh_mode_t mode);

/* 局刷在 0x20 激活后、开始轮询 BUSY 前调用一次。
 * 应用用这段本来就在等屏的时间做下一页预渲染，不增加翻页可见延迟。 */
typedef void (*epd_partial_busy_hook_t)(void);
void epd_set_partial_busy_hook(epd_partial_busy_hook_t hook);

/* 显式给面板下电（0x22=0x03 关 ANALOG+CLOCK，约 138ms）。
 *
 * ── 下电策略（2026-12 改）──────────────────────────────────────────
 * TextAA 刷完**不再**下电：0x22=0xCC 本身不带 ANALOG_OFF|CLOCK_OFF，保持
 * 带电可以让下一次刷新跳过 82ms 的 0x22=0xC0 升压。UI 交互是连续的（翻菜单、
 * 改设置、翻页），这个开销每次都要付，所以一律保持上电。
 *
 * 唯一的自动下电点是图片通路：epd_display_image_gray4 / epd_display_gray16
 * 内部的 prepare_custom_gray() 会先下电再做硬件复位（灰度矩阵需要冷启动，
 * 热复位拉不回 OTP 校准值），图片波形本身用的 0xC7 也带 ANALOG_OFF|CLOCK_OFF。
 * 也就是说"打开图片之后才自动下电"。
 *
 * 本函数保留给调试和未来休眠使用；面板没带电时是空操作。 */
int epd_power_down(void);

/* ── 图片灰度（4 / 16 级）──────────────────────────────────────
 *
 * SSD1677 自定义波形实现：
 *   - 4 级：X4 factory 单次激活绝对灰度波形（lut_factory_quality），
 *     一次上屏；用于 24-bit BMP / JPEG 照片。frame16 每像素 1 字节，
 *     0=黑 15=白。
 *   - 16 级：最多 3 个灰阶共享一次激活，整图需要多次激活，很慢。
 *
 * 这些调用会把控制器的 1bpp 基线弄乱，之后第一次单色局刷会自动
 * 升级成 FAST 重建基线（驱动内部处理）。返回 0 成功，-1 失败。 */
int epd_display_image_gray4(const uint8_t *frame16);
int epd_display_gray16(const uint8_t *frame16);

/* ── TextAA（唯一的文字抗锯齿路径：阅读页 + UI）────────────────
 *
 * 只有 3 个可见灰阶（黑/一个灰/白），靠"保持"编码跳过未变化的像素，
 * 4 帧波形 + 逐像素电荷跟踪防残影。
 *
 * 4 级输入会收敛成 3 级：两个中间灰（1 和 2）合并成那一个灰阶。
 * fontconv --render gray3 生成的字库原生就是 3 级，质量最好。
 *
 * 需先 epd_textaa_enable(true) 分配 13 个平面（480x800 约 624 KB PSRAM）。 */
int epd_textaa_enable(bool enabled);

/* 阅读页：frame2bpp 为 480x800 2bpp（4 像素/字节，MSB 在前，0=黑 3=白）。 */
int epd_display_textaa(const uint8_t *frame2bpp);

/* UI：frame1bpp 为 1bpp 图形层，gray2bpp 为 2bpp 文字灰阶层。
 * inverted 传 display::inverted()：为 true 时两层的位/灰值已由渲染层整体
 * 取反（1bpp: 1=墨；灰层: 值为墨量），驱动层按反色极性合成 base/mask。 */
int epd_display_textaa_dual(const uint8_t *frame1bpp, const uint8_t *gray2bpp,
                            bool inverted);

/* 整屏填充：value 非 0 = 白，0 = 黑。内部走例程 EPD_WhiteScreen_*。 */
int epd_clear(uint8_t value);

/* 例程 EPD_DeepSleep()：0x10 + 0x01。之后必须重新 epd_init()。 */
void epd_sleep(void);

/* 白 -> 黑 -> 白，用于确认硬件链路。 */
void epd_selftest(void);

/* ================= 例程同名函数（照抄，勿改） ================= */

void EPD_HW_Init(void);
void EPD_HW_Init_Fast(void);

void EPD_WhiteScreen_ALL(const uint8_t *datas);
void EPD_WhiteScreen_White(void);
void EPD_WhiteScreen_Black(void);

void EPD_SetRAMValue_BaseMap(const uint8_t *datas);
void EPD_SetRAMValue_BaseMap_Fast(const uint8_t *datas);

/* 局部刷新：x_start 按 8 像素对齐，datas 为
 * PART_COLUMN * PART_LINE / 8 字节的 RAM 顺序区域数据。 */
void EPD_Dis_Part(unsigned int x_start, unsigned int y_start,
                  const uint8_t *datas,
                  unsigned int PART_COLUMN, unsigned int PART_LINE);
void EPD_Dis_PartAll(const uint8_t *datas);
void EPD_Part_Update(void);

void EPD_Update(void);
void EPD_Update_Fast(void);
void EPD_DeepSleep(void);

int Read_temp(void);
void Write_LUT(const uint8_t *waveform);
void Write_LUT_All(void);
void Write_LUT_Fast(void);

#ifdef __cplusplus
}
#endif
