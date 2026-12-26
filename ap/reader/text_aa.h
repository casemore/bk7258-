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
// 注意只有 3 个可见灰阶（黑/一个灰/白），不是 4 级灰度。这是它与图片通路
// 那套 4/16 级 LUT 的根本区别：后者每像素都要驱动到目标灰阶，前者靠
// "保持"编码跳过未变化的像素。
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
// 完整模式分成 13 段；紧凑模式只分配前 4 段。
//   [0]      base    当前 B/W 基线（灰像素在这里当白）
//   [1]      low     compose() 的输出，送到 0x26
//   [2]      high    compose() 的输出，送到 0x24
//   [3]      ink     上一屏实际显示的"墨"（= ~上一屏的 high）
//   [4..11]  charge  每像素 1 字节，共 size*8 字节（8 像素/字节 × size 字节）
//   [12]     hot     每像素 1 bit 的过载掩码
//
// 480x800 面板 size = 48000，完整模式用 624 KB，紧凑模式用 192 KB PSRAM。

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* 平面段数：base/low/high/ink + charge(8 段) + hot = 13。 */
#define TEXTAA_PLANES (13)
#define TEXTAA_COMPACT_PLANES (4)  /* base/low/high/ink only */

typedef struct {
    uint8_t *storage;   /* PSRAM，完整 13 平面或紧凑 4 平面；未分配时为 NULL */
    uint32_t size;      /* 一个 1bpp 平面的字节数（widthBytes * height） */
    uint16_t wb;        /* 每行字节数 */
    uint16_t h;         /* 行数 */
    uint16_t rows[2];   /* stage() 已收到的行数，plane 0/1 各一 */
    int median;         /* 电荷中位数，finish() 里更新 */
    bool active;        /* begin() 之后、finish() 之前 */
    bool on_panel;      /* 屏上已有本模块刷出的内容 */
    bool history;       /* 已有上一屏记录（ink 有效） */
    bool charge_valid;  /* charge[] 有效（首帧之后才有效） */
    bool compact;         /* 未分配 charge/hot，不能启用追踪 */
    bool charge_tracking; /* 是否启用 charge[]/median/hot 电荷追踪 */
    bool failed;        /* stage() 收到乱序/越界数据 */
} textaa_t;

/* 各段的字节偏移。 */
static inline uint8_t *textaa_base(textaa_t *t) { return t->storage; }
static inline uint8_t *textaa_low(textaa_t *t) { return t->storage + t->size; }
static inline uint8_t *textaa_high(textaa_t *t) { return t->storage + (size_t)t->size * 2; }
static inline uint8_t *textaa_ink(textaa_t *t) { return t->storage + (size_t)t->size * 3; }
static inline int8_t *textaa_charge(textaa_t *t) {
    return t->compact ? NULL : (int8_t *)(t->storage + (size_t)t->size * 4);
}
static inline uint8_t *textaa_hot(textaa_t *t) {
    return t->compact ? NULL : t->storage + (size_t)t->size * 12;
}

/* 分配/释放。storage 由调用方提供（PSRAM），本模块不碰分配器。 */
void textaa_init(textaa_t *t, uint8_t *storage, uint16_t width_bytes, uint16_t height);
void textaa_init_compact(textaa_t *t, uint8_t *storage, uint16_t width_bytes, uint16_t height);
void textaa_invalidate(textaa_t *t);

/* 开关逐像素电荷追踪（charge[]/median/hot）。
 * 关闭后 compose() 仍按 history/ink 做“保持”差分，但不再使用 hot 强制放电；
 * finish() 只更新 ink/base/history，不累计电荷。 */
void textaa_set_charge_tracking(textaa_t *t, bool enabled);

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

/* 整屏路径：build_inputs 直接写入 base/low 后调用，low 是唯一的灰掩码。 */
bool textaa_compose_inputs(textaa_t *t);
/* Read a precomputed base and gray mask without copying them into storage. */
bool textaa_compose_from(textaa_t *t, const uint8_t *bw, const uint8_t *mask);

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

/* ── 输入编码 ────────────────────────────────────────────────────
 *
 * compose() 要两个 1bpp 输入：base（B/W 基线，1=白）和灰掩码（该像素
 * "是不是那个抗锯齿灰"）。两者都必须是**控制器 RAM 顺序**：
 *   RAM-X = 逻辑 y（height 方向，每 8 个 y 打包一字节），
 *   RAM-Y = 逻辑 x；每行 height/8 字节，共 width 行。
 *
 * 调用方传入的帧是逻辑竖屏（width 列 x height 行）。width 必须是 8 的
 * 倍数、height 也必须是 8 的倍数（480x800 满足）。 */

/* 2bpp 绝对灰度帧（4 像素/字节，MSB 在前，0=黑 3=白）-> base + 灰掩码。
 *
 * 4 级输入收敛成 TextAA 的 3 级：两个中间灰（1 和 2）合并成那一个灰。
 * 旧 4 级字库因此仍能工作，只是质量不如 fontconv --render gray3 生成的
 * 原生 3 级字库。 */
void textaa_build_inputs(const uint8_t *frame2bpp, int width, int height,
                         uint8_t *bw, uint8_t *mask);

/* UI 双层 -> base + 灰掩码。
 *
 * inverted 必须与渲染这两层时的 display::inverted() 一致：
 *
 *   inverted == false（正常极性）
 *     frame1bpp  图形层：1=白 0=黑
 *     gray2bpp   文字灰阶层：3=没画到（听图形层），0=全黑，1/2=中间灰
 *
 *   inverted == true（反色极性；渲染层已把两层整体取反）
 *     frame1bpp  图形层：1=墨（最终画面为白）0=背景（最终画面为黑）
 *     gray2bpp   文字灰阶层：值就是文字墨量 cov（0=没画到/背景，
 *                1/2=中间灰，3=满墨）
 *     输出平面描述"反色后的最终画面"：背景黑 base 0、满墨白 base 1、
 *     中间灰 base 1 + mask 1。
 *
 * 两种极性统一为先算墨量 cov（正常 3-raw，反色 raw），再按极性出图。
 * 1bpp 层在两种极性下 bit=1 都表示"最终画面为白"，回退逻辑不分叉。 */
void textaa_build_inputs_dual(const uint8_t *frame1bpp, const uint8_t *gray2bpp,
                              int width, int height, bool inverted,
                              uint8_t *bw, uint8_t *mask);

#ifdef __cplusplus
}
#endif
