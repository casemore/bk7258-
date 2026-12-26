// READER TextAA —— 4 编码 + 电荷跟踪的实现
//
// 逐条对齐 Free-Ink SDK 的 X4ProTextAa：
//   compose()  X4ProTextAa.h:129-155
//   finish()   X4ProTextAa.h:156-239
//   textDose() Ssd1677Driver.cpp:1125-1139
// 语义由 tests/test_text_aa.cpp 对照参考实现验证。

#include "text_aa.h"

#include <string.h>

void textaa_init(textaa_t *t, uint8_t *storage, uint16_t width_bytes, uint16_t height)
{
    memset(t, 0, sizeof(*t));
    t->storage = storage;
    t->wb = width_bytes;
    t->h = height;
    t->size = (uint32_t)width_bytes * height;
    t->charge_tracking = true;
}

void textaa_init_compact(textaa_t *t, uint8_t *storage, uint16_t width_bytes, uint16_t height)
{
    textaa_init(t, storage, width_bytes, height);
    t->compact = true;
    t->charge_tracking = false;
}

void textaa_set_charge_tracking(textaa_t *t, bool enabled)
{
    if (t == NULL || t->compact) return;
    t->charge_tracking = enabled;
    if (!enabled) {
        t->charge_valid = false;
        t->median = 0;
        if (t->storage != NULL && t->size > 0) {
            memset(textaa_charge(t), 0, (size_t)t->size * 8);
            memset(textaa_hot(t), 0, t->size);
        }
    }
}

void textaa_invalidate(textaa_t *t)
{
    t->active = false;
    t->on_panel = false;
    t->history = false;
    t->charge_valid = false;
    t->failed = false;
    t->median = 0;
    t->rows[0] = t->rows[1] = 0;
}

void textaa_begin(textaa_t *t, const uint8_t *bw)
{
    t->active = (t->storage != NULL && bw != NULL);
    t->rows[0] = t->rows[1] = 0;
    t->failed = false;
    if (t->active)
        memcpy(textaa_base(t), bw, t->size);
}

void textaa_stage(textaa_t *t, unsigned plane, const uint8_t *data,
                  uint16_t y, uint16_t rows)
{
    if (t->storage == NULL || plane > 1)
        return;
    /* 未 begin() 就直接喂数据：视作新一轮，计数归零。 */
    if (!t->active && plane == 0 && y == 0) {
        t->rows[0] = t->rows[1] = 0;
        t->failed = false;
    }
    if (data == NULL || rows == 0 || y != t->rows[plane] ||
        y >= t->h || rows > (uint16_t)(t->h - y)) {
        t->failed = true;
        return;
    }
    memcpy(textaa_low(t) + (size_t)plane * t->size + (size_t)y * t->wb,
           data, (size_t)rows * t->wb);
    t->rows[plane] = (uint16_t)(t->rows[plane] + rows);
}

bool textaa_planes_complete(const textaa_t *t)
{
    return !t->failed && t->rows[0] == t->h && t->rows[1] == t->h;
}

static bool compose(textaa_t *t, const uint8_t *base, const uint8_t *mask)
{
    if (!t->active || t->failed || t->rows[0] != t->h || t->rows[1] != t->h)
        return false;

    uint8_t *lo = textaa_low(t);
    uint8_t *hi = textaa_high(t);
    const uint8_t *ink = textaa_ink(t);
    const uint8_t *hot = t->charge_tracking && t->charge_valid ? textaa_hot(t) : NULL;

    for (uint32_t i = 0; i < t->size; ++i) {
        /* 输入：lo/hi 是"该像素是不是灰"的掩码（两个平面各一份）。 */
        const uint8_t gray = mask != NULL ? mask[i] : (uint8_t)(lo[i] | hi[i]);
        /* 基线里不属于灰的部分就是白。 */
        const uint8_t white = (uint8_t)(base[i] & ~gray);
        /* 上一屏已经是白、这次还是白 -> 可以保持不动。 */
        uint8_t hold = t->history ? (uint8_t)(white & ~ink[i]) : 0;
        /* 电荷过载的像素不能保持，强制驱动一次把电荷放掉。 */
        if (hot != NULL)
            hold &= (uint8_t)~hot[i];

        /* 目标编码 (high, low)：00 黑 / 01 灰 / 10 保持 / 11 白
         *   黑    low=0 high=0
         *   灰    low=1 high=0
         *   保持  low=0 high=1
         *   白    low=1 high=1
         *
         * ★ 不取反。SSD1677 选 LUT 行用的是 (RED<<1)|BW，也就是
         *   (low<<1)|high —— 不是 (high<<1)|low：
         *     黑   (0,0) -> 行 0
         *     保持 (1,0) -> 行 1
         *     灰   (0,1) -> 行 2
         *     白   (1,1) -> 行 3
         *   文字 LUT kX4ProTextSsd1677 的行序正是 0=黑/1=保持/2=灰/3=白，
         *   与 Free-Ink 的 finish(textDose(0), textDose(2), textDose(1),
         *   textDose(3)) = finish(black, gray, hold, white) 一致。
         *
         *   我之前在这里按位取反，是因为把行索引当成了 (high<<1)|low。
         *   那样黑->行3(白)、白->行0(黑)、灰->行1(保持)：黑白反了，
         *   灰落到"保持"行不驱动 —— 正是"黑底白字 + 字空心"的原因。 */
        lo[i] = (uint8_t)((gray & 0xff) | (white & ~hold));
        hi[i] = white;
    }
    return true;
}

bool textaa_compose(textaa_t *t)
{
    return compose(t, textaa_base(t), NULL);
}

bool textaa_compose_inputs(textaa_t *t)
{
    if (t->storage == NULL) return false;
    return textaa_compose_from(t, textaa_base(t), textaa_low(t));
}

bool textaa_compose_from(textaa_t *t, const uint8_t *bw, const uint8_t *mask)
{
    if (t->storage == NULL || bw == NULL || mask == NULL) return false;
    t->active = true;
    t->failed = false;
    t->rows[0] = t->rows[1] = t->h;
    return compose(t, bw, mask);
}

/* 剂量按 LUT 行索引 code = (low<<1)|high 传入：
 *   black_dose -> code 0（行 0）
 *   hold_dose  -> code 1（行 1）
 *   gray_dose  -> code 2（行 2）
 *   white_dose -> code 3（行 3） */
void textaa_finish(textaa_t *t, int black_dose, int hold_dose,
                   int gray_dose, int white_dose)
{
    uint8_t *base = textaa_base(t);
    uint8_t *lo = textaa_low(t);
    uint8_t *hi = textaa_high(t);
    uint8_t *ink = textaa_ink(t);

    if (!t->charge_tracking) {
        /* 关闭电荷追踪：只更新下一帧“保持”判断需要的 ink/base，不碰 charge/hot。 */
        for (uint32_t i = 0; i < t->size; ++i) {
            const uint8_t l = lo[i];
            const uint8_t h = hi[i];
            ink[i] = (uint8_t)~h;
            base[i] = (uint8_t)(h | l);
        }
        t->active = false;
        t->history = true;
        t->charge_valid = false;
        t->on_panel = true;
        return;
    }

    int8_t *charge = textaa_charge(t);
    uint8_t *hot = textaa_hot(t);
    /* doses 按 LUT 行索引 code = (low<<1)|high 排列：
     *   code 0 = 行 0 = 黑
     *   code 1 = 行 1 = 保持
     *   code 2 = 行 2 = 灰
     *   code 3 = 行 3 = 白
     * 所以调用方必须按 {黑, 保持, 灰, 白} 的顺序传。 */
    const int doses[4] = {black_dose, hold_dose, gray_dose, white_dose};
    uint32_t histogram[256];
    memset(histogram, 0, sizeof(histogram));

    /* nextCharge：先按中位数归一，再加上本帧该编码的剂量。
     * 归一用 (previous - median) * 998 / 1024，四舍五入——与 OEM 固件
     * 26110201 (0x421877f6: +512, >>10) 一致。 */
    const int median = t->median;
    const bool charge_valid = t->charge_valid;
    uint32_t count = 0;

    for (uint32_t i = 0; i < t->size; ++i) {
        const uint8_t l = lo[i];
        const uint8_t h = hi[i];

        /* ink 记下"这一屏实际显示的墨"：~high。黑/白/灰都由它区分，
         * 下一帧的 hold 判断靠它。base 里把灰当白存，与 ink 配合可以
         * 在后续窗口刷新里区分"灰"和"纯白"。 */
        ink[i] = (uint8_t)~h;
        base[i] = (uint8_t)(h | l);

        /* 空白和纯笔画常常整字节 8 个像素状态相同：一次性处理，
         * 连直方图权重一起加 8。 */
        if ((l == 0 || l == 0xff) && (h == 0 || h == 0xff)) {
            uint8_t previous = 0;
            if (charge_valid)
                previous = (uint8_t)charge[i * 8];
            bool uniform = true;
            if (charge_valid) {
                for (unsigned bit = 1; bit < 8; ++bit) {
                    if ((uint8_t)charge[i * 8 + bit] != previous) {
                        uniform = false;
                        break;
                    }
                }
            }
            if (uniform) {
                /* code = LUT 行索引 = (RED<<1)|BW = (low<<1)|high。
                 * 整字节统一时取 bit0 即可（8 个像素同码）。 */
                const unsigned code = (unsigned)((l & 2) | (h & 1));
                int v = 0;
                if (charge_valid)
                    v = ((int)(int8_t)previous - median) * 998 + 512;
                v = (v >> 10) + doses[code];
                if (v < -127) v = -127;
                if (v > 127) v = 127;
                memset(charge + i * 8, (int)(int8_t)v, 8);
                histogram[v + 128] += 8;
                continue;
            }
        }

        for (unsigned bit = 0; bit < 8; ++bit) {
            const unsigned shift = 7 - bit;
            /* code = LUT 行索引 = (RED<<1)|BW = (low<<1)|high */
            const unsigned code = (unsigned)(((l >> shift) & 1) * 2 + ((h >> shift) & 1));
            const int previous = charge_valid ? (int)charge[i * 8 + bit] : 0;
            int v = 0;
            if (charge_valid)
                v = (previous - median) * 998 + 512;
            v = (v >> 10) + doses[code];
            if (v < -127) v = -127;
            if (v > 127) v = 127;
            charge[i * 8 + bit] = (int8_t)v;
            ++histogram[v + 128];
        }
    }

    /* 中位数：直方图累加到一半（size*8 像素的一半）时的那个值。 */
    for (int i = 0; i < 256; ++i) {
        count += histogram[i];
        if (count > (uint32_t)t->size * 4 - 1) {
            t->median = i - 128;
            break;
        }
    }

    /* hot 掩码：charge > median + 11 的像素。
     * 阈值 11 = ceil(10 * 1024 / 998)，OEM 固件的 stock threshold。 */
    const int threshold = t->median + 11;
    for (uint32_t i = 0; i < t->size; ++i) {
        uint8_t mask = 0;
        for (unsigned bit = 0; bit < 8; ++bit) {
            if ((int)charge[i * 8 + bit] > threshold)
                mask |= (uint8_t)(0x80u >> bit);
        }
        hot[i] = mask;
    }

    t->active = false;
    t->history = true;
    t->charge_valid = true;
    t->on_panel = true;
}

/* 逻辑帧坐标 (x, y) 在平面里的位置：平面按控制器 RAM 顺序存放，
 * RAM-X = 逻辑 y（8 个一组），RAM-Y = 逻辑 x。 */
static size_t plane_offset(int x, int y_block, int plane_row_bytes)
{
    return (size_t)x * plane_row_bytes + y_block;
}

/* 2 KiB 只读表。每个输入字节的四个像素各占一个字节的最低位，
 * 叠加 8 行就得到四个完整的控制器字节，不依赖 CPU 字节序。 */
typedef struct { uint32_t white, gray; } pixel_bits_t;
#define LANE(v, n) (((v) >> (6 - 2 * (n))) & 3u)
#define WHITE(v, n) ((uint32_t)(LANE(v, n) != 0) << (8 * (n)))
#define GRAY(v, n) ((uint32_t)(LANE(v, n) == 1 || LANE(v, n) == 2) << (8 * (n)))
#define FOUR(fn, v) (fn(v, 0) | fn(v, 1) | fn(v, 2) | fn(v, 3))
#define BITS(v) { FOUR(WHITE, v), FOUR(GRAY, v) }
#define GROUP(v) BITS(v), BITS((v)+1), BITS((v)+2), BITS((v)+3)
#define ROW(v) GROUP(v), GROUP((v)+4), GROUP((v)+8), GROUP((v)+12)
static const pixel_bits_t pixel_bits[256] = {
    ROW(0), ROW(16), ROW(32), ROW(48), ROW(64), ROW(80), ROW(96), ROW(112),
    ROW(128), ROW(144), ROW(160), ROW(176), ROW(192), ROW(208), ROW(224), ROW(240)
};
#undef ROW
#undef GROUP
#undef BITS
#undef FOUR
#undef GRAY
#undef WHITE
#undef LANE

void textaa_build_inputs(const uint8_t *frame2bpp, int width, int height,
                         uint8_t *bw, uint8_t *mask)
{
    const int stride = width / 4;
    const int plane_stride = height / 8;
    for (int block = 0; block < plane_stride; ++block) {
        const uint8_t *src = frame2bpp + (size_t)block * 8 * stride;
        for (int x = 0; x < stride; ++x) {
            uint32_t white = 0, gray = 0;
            for (int dy = 0; dy < 8; ++dy) {
                const pixel_bits_t bits = pixel_bits[src[dy * stride + x]];
                white = (white << 1) | bits.white;
                gray = (gray << 1) | bits.gray;
            }
            for (int lane = 0; lane < 4; ++lane) {
                const size_t offset = plane_offset(x * 4 + lane, block, plane_stride);
                bw[offset] = (uint8_t)(white >> (8 * lane));
                mask[offset] = (uint8_t)(gray >> (8 * lane));
            }
        }
    }
}

void textaa_build_inputs_dual(const uint8_t *frame1bpp, const uint8_t *gray2bpp,
                              int width, int height, bool inverted,
                              uint8_t *bw, uint8_t *mask)
{
    const int gray_row_bytes = width / 4;
    const int mono_row_bytes = width / 8;
    const int plane_row_bytes = height / 8;

    for (int byte_x = 0; byte_x < gray_row_bytes; ++byte_x) {
        for (int y_block = 0; y_block < plane_row_bytes; ++y_block) {
            uint8_t white_bits[4] = {0, 0, 0, 0};
            uint8_t gray_bits[4] = {0, 0, 0, 0};

            for (int dy = 0; dy < 8; ++dy) {
                const int y = y_block * 8 + dy;
                const uint8_t packed =
                    gray2bpp[(size_t)y * gray_row_bytes + byte_x];
                const uint8_t output_bit = (uint8_t)(0x80u >> dy);
                for (int lane = 0; lane < 4; ++lane) {
                    const int x = byte_x * 4 + lane;
                    const uint8_t raw =
                        (uint8_t)((packed >> (6 - 2 * lane)) & 0x03);
                    /* 文字墨量 0..3：正常极性灰层存的是 3-cov（3=没画到），
                     * 反色极性（gray_pixel 再做一次 3-gray）存的就是 cov
                     * 本身（0=没画到/背景）。见 ui_renderer.cpp。 */
                    const uint8_t cov = inverted ? raw : (uint8_t)(3 - raw);
                    if (cov == 0) {
                        /* 灰层没碰这个像素：听 1bpp 图形层的。
                         * 两种极性下 1bpp bit=1 都表示"最终画面为白"：
                         * 正常 1=白；反色 1=墨=黑底上的白。 */
                        const uint8_t mono =
                            frame1bpp[(size_t)y * mono_row_bytes + (x >> 3)];
                        if ((mono & (uint8_t)(0x80u >> (x & 7))) != 0)
                            white_bits[lane] |= output_bit;
                    } else if (cov == 3) {
                        /* 满墨：正常极性是黑（base 0、mask 0，保持 0），
                         * 反色极性是黑底上的白（base 1）。 */
                        if (inverted)
                            white_bits[lane] |= output_bit;
                    } else {
                        /* 中间墨量：唯一那档灰，base 白 + 灰掩码。 */
                        white_bits[lane] |= output_bit;
                        gray_bits[lane] |= output_bit;
                    }
                }
            }
            for (int lane = 0; lane < 4; ++lane) {
                const size_t output =
                    plane_offset(byte_x * 4 + lane, y_block, plane_row_bytes);
                bw[output] = white_bits[lane];
                mask[output] = gray_bits[lane];
            }
        }
    }
}

int textaa_dose(const uint8_t *lut, unsigned row)
{
    /* 展开 LUT 第 row 行的 10 个 group：
     *   VS 段 lut[row*10 + group] 每 2 bit 是一个子相位的电平
     *     1 = VSH1（驱白）  2 = VSL（驱黑）  0 = VSS / 3 = VSH2（不计）
     *   TP/RP 段 lut[50 + group*5 + phase] 是该子相位的帧数，
     *   RP lut[50 + group*5 + 4] 是重复次数（实际跑 RP+1 遍）。
     *
     * 符号约定照 Free-Ink Ssd1677Driver::textDose()：
     *   dose += level == 1 ? frames : level == 2 ? -frames : 0;
     * 即 VSH1 记正、VSL 记负 —— 与"黑为正"的电荷语义相反，因为这是
     * OEM 固件的电荷模型方向，不是物理驱动方向。 */
    int dose = 0;
    for (unsigned group = 0; group < 10; ++group) {
        const uint8_t levels = lut[row * 10 + group];
        const int repeats = (int)lut[50 + group * 5 + 4] + 1;
        for (unsigned phase = 0; phase < 4; ++phase) {
            const unsigned level = (unsigned)((levels >> (6 - phase * 2)) & 3);
            const int frames = (int)lut[50 + group * 5 + phase] * repeats;
            if (level == 1)
                dose += frames;
            else if (level == 2)
                dose -= frames;
        }
    }
    return dose;
}
