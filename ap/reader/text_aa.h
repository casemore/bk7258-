// READER TextAA —— 阅读页文字抗锯齿的 4 编码 + 电荷跟踪
//
// 移植自 Free-Ink SDK 的 X4ProTextAa（libs/display/FreeInkDisplay/src/driver/
// X4ProTextAa.h），算法逐条对齐，语义由 tests/test_text_aa.cpp 对照
// Free-Ink 的 test_text_aa.cpp 参考实现验证。
//
// ── 它解决什么问题 ────────────────────────────────────────────────
// 墨水屏翻页时，"上一屏已经是白、这一屏还是白"的像素本不该再驱动，但
// 简单波形会把它们一起重刷，累积电荷导致残影。TextAA 用 4 个编码把
// "目标状态"和"要不要驱动"合成一对平面位：
//
//   (high, low) = 00 黑     —— 驱动到黑
//                = 01 灰     —— 驱动到那个唯一的抗锯齿灰
//                = 10 保持   —— 上一屏已是目标状态，不驱动
//                = 11 白     —— 驱动到白
//
// 注意只有 3 个可见灰阶（黑/一个灰/白），不是 4 级灰度。这是它与
// epd_display_gray4 那套 4 级 LUT 的根本区别：后者每像素都要驱动到
// 目标灰阶，前者靠"保持"编码跳过未变化的像素。
//
// ── 电荷跟踪 ────────────────────────────────────────────────────
// 每像素 1 字节 charge[]，记录它被净驱动了多少帧（黑为正、白为负）。
// 每次 finish() 后：
//   1. 按本帧每个像素的编码加上该编码的净驱动帧数（doses[]）；
//   2. 求全场中位数 _median，把所有电荷减去它做归一（否则长期累积会
//      整体偏移，无法判断"谁比平均更脏"）；
//   3. charge > _median + 11 的像素标记为 hot —— 下一次 compose() 里
//      即使它"保持"也会被强制驱动，把攒下的电荷放掉。
//
// 这是防残影的核心：没有它，翻几十页后保持编码的像素会越来越脏。
//
// ── 存储布局 ────────────────────────────────────────────────────
// 一块连续缓冲，按 1bpp 平面大小 size 分成 13 段：
//   [0]      base    当前 B/W 基线（灰像素在这里当白）
//   [1]      low     compose() 的输出，送到 0x26
//   [2]      high    compose() 的输出，送到 0x24
//   [3]      ink     上一屏实际显示的"墨"（= ~上一屏的 high）
//   [4..11]  charge  每像素 1 字节，共 size*8 字节（8 像素/字节 × size 字节）
//   [12]     hot     每像素 1 bit 的过载掩码
//
// 480x800 面板 size = 48000，总计 48000 * 13 = 624 KB，放 PSRAM。

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 平面段数：base/low/high/ink + charge(8 段) + hot = 13。 */
#define TEXTAA_PLANES (13)

typedef struct {
    uint8_t *storage;   /* PSRAM，size * TEXTAA_PLANES 字节；未分配时为 NULL */
    uint32_t size;      /* 一个 1bpp 平面的字节数（widthBytes * height） */
    uint16_t wb;        /* 每行字节数 */
    uint16_t h;         /* 行数 */
    uint16_t rows[2];   /* stage() 已收到的行数，plane 0/1 各一 */
    int median;         /* 电荷中位数，finish() 里更新 */
    bool active;        /* begin() 之后、finish() 之前 */
    bool on_panel;      /* 屏上已有本模块刷出的内容 */
    bool history;       /* 已有上一屏记录（ink 有效） */
    bool charge_valid;  /* charge[] 有效（首帧之后才有效） */
    bool failed;        /* stage() 收到乱序/越界数据 */
} textaa_t;

/* 各段的字节偏移。 */
static inline uint8_t *textaa_base(textaa_t *t) { return t->storage; }
static inline uint8_t *textaa_low(textaa_t *t) { return t->storage + t->size; }
static inline uint8_t *textaa_high(textaa_t *t) { return t->storage + (size_t)t->size * 2; }
static inline uint8_t *textaa_ink(textaa_t *t) { return t->storage + (size_t)t->size * 3; }
static inline int8_t *textaa_charge(textaa_t *t) {
    return (int8_t *)(t->storage + (size_t)t->size * 4);
}
static inline uint8_t *textaa_hot(textaa_t *t) { return t->storage + (size_t)t->size * 12; }

/* 分配/释放。storage 由调用方提供（PSRAM），本模块不碰分配器。 */
void textaa_init(textaa_t *t, uint8_t *storage, uint16_t width_bytes, uint16_t height);
void textaa_invalidate(textaa_t *t);

/* 开始一次整页合成：bw 是本帧的 B/W 基线（1=白），拷进 base。 */
void textaa_begin(textaa_t *t, const uint8_t *bw);

/* 分批喂入灰掩码的两个平面。plane 0 = low，plane 1 = high。
 * 必须是 1bpp 掩码：该像素"是不是那个抗锯齿灰"。
 * y 必须等于该 plane 已收到的行数，否则置 failed。 */
void textaa_stage(textaa_t *t, unsigned plane, const uint8_t *data,
                  uint16_t y, uint16_t rows);

/* 两个平面都收满且未失败时返回 true。 */
bool textaa_planes_complete(const textaa_t *t);

/* 把 base + 灰掩码 + 上一屏记录合成为 4 编码，写进 low()/high()。
 * 返回 false 表示数据不全或失败，调用方应放弃本次刷新。 */
bool textaa_compose(textaa_t *t);

/* 波形跑完后更新电荷历史并标记 on_panel。
 * 剂量按 LUT 行索引 code = (low<<1)|high 传：
 *   black_dose -> code 0（行 0）
 *   hold_dose  -> code 1（行 1）
 *   gray_dose  -> code 2（行 2）
 *   white_dose -> code 3（行 3）
 * 值是该行的净驱动帧数（textaa_dose 的符号约定：VSH1 正、VSL 负）。 */
void textaa_finish(textaa_t *t, int black_dose, int hold_dose,
                   int gray_dose, int white_dose);

/* 净驱动帧数：把 LUT 某一行的 10 个 group 展开，VSH1 记正、VSL 记负。
 * 与 Free-Ink 的 textDose() 逐条对应。lut 需含 105 字节的 VS+TP/RP 段。 */
int textaa_dose(const uint8_t *lut, unsigned row);

#ifdef __cplusplus
}
#endif
