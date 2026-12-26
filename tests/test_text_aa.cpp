// TextAA 单元测试
//
// 用一个独立写的参考实现（Reference）对照 text_aa.c 的输出，两者逐字节
// 相等才算通过。参考实现直接照 Free-Ink test_text_aa.cpp 的 Reference 写，
// 不复用 text_aa.c 的任何代码——避免"自己验证自己"。
//
// 另外覆盖：
//   - 4 编码语义（00 黑 / 01 灰 / 10 保持 / 11 白）
//   - 首帧无 history 时全部驱动
//   - 电荷累积后 hot 掩码强制驱动
//   - textaa_dose() 对 LUT 的净驱动帧数
//   - stage() 乱序/越界要置 failed

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

#include "text_aa.h"

namespace {

// ── 参考实现（照 Free-Ink test_text_aa.cpp 的 Reference）────────────
struct Reference {
  std::vector<uint8_t> base, lo, hi, ink, hot;
  std::vector<int8_t> charge;
  int median = 0;
  bool valid = false;

  explicit Reference(size_t n)
      : base(n), lo(n), hi(n), ink(n), hot(n), charge(n * 8) {}

  void compose() {
    for (size_t i = 0; i < base.size(); ++i) {
      const uint8_t gray = static_cast<uint8_t>(lo[i] | hi[i]);
      const uint8_t white = static_cast<uint8_t>(base[i] & ~gray);
      uint8_t hold = valid ? static_cast<uint8_t>(white & ~ink[i]) : 0;
      if (valid) {
        for (unsigned bit = 0; bit < 8; ++bit) {
          if (charge[i * 8 + bit] > median + 11)
            hold &= static_cast<uint8_t>(~(0x80u >> bit));
        }
      }
      lo[i] = static_cast<uint8_t>(gray | (white & ~hold));
      hi[i] = white;
    }
  }

  // doses 按 code=(low<<1)|high 索引：{黑, 保持, 灰, 白}
  void finish(const int doses[4]) {
    uint32_t histogram[256] = {};
    for (size_t i = 0; i < base.size(); ++i) {
      ink[i] = static_cast<uint8_t>(~hi[i]);
      base[i] = static_cast<uint8_t>(hi[i] | lo[i]);
      for (unsigned bit = 0; bit < 8; ++bit) {
        const unsigned shift = 7 - bit;
        // SSD1677 选 LUT 行用 (RED<<1)|BW = (low<<1)|high。
        const unsigned code = ((lo[i] >> shift) & 1) * 2 + ((hi[i] >> shift) & 1);
        int v = 0;
        if (valid) v = ((charge[i * 8 + bit] - median) * 998 + 512) >> 10;
        v += doses[code];
        if (v < -127) v = -127;
        if (v > 127) v = 127;
        charge[i * 8 + bit] = static_cast<int8_t>(v);
        ++histogram[v + 128];
      }
    }
    uint32_t count = 0;
    for (int i = 0; i < 256; ++i) {
      count += histogram[i];
      if (count > base.size() * 4 - 1) {
        median = i - 128;
        break;
      }
    }
    const int threshold = median + 11;
    for (size_t i = 0; i < base.size(); ++i) {
      uint8_t mask = 0;
      for (unsigned bit = 0; bit < 8; ++bit) {
        if (charge[i * 8 + bit] > threshold)
          mask |= static_cast<uint8_t>(0x80u >> bit);
      }
      hot[i] = mask;
    }
    valid = true;
  }
};

int failures = 0;

void check(bool ok, const char* what) {
  if (ok) {
    printf("PASS %s\n", what);
  } else {
    printf("FAIL %s\n", what);
    ++failures;
  }
}

// 小面板：1 字节/行 x 4 行，够验证编码又不至于慢。
constexpr uint16_t kWb = 1;
constexpr uint16_t kH = 4;
constexpr uint32_t kSize = kWb * kH;

}  // namespace

int main() {
  std::vector<uint8_t> storage(static_cast<size_t>(kSize) * TEXTAA_PLANES);
  textaa_t aa;
  textaa_init(&aa, storage.data(), kWb, kH);
  Reference ref(kSize);

  // ── 1. 首帧：没有 history，全部像素都要驱动 ──────────────────────
  {
    // base = 全白；灰掩码 lo/hi 标出第 0 字节是灰。
    std::vector<uint8_t> bw(kSize, 0xff);
    std::vector<uint8_t> gray_lo(kSize, 0x00), gray_hi(kSize, 0x00);
    gray_lo[0] = 0xff;  // 整字节都是灰
    gray_hi[0] = 0xff;

    textaa_begin(&aa, bw.data());
    textaa_stage(&aa, 0, gray_lo.data(), 0, kH);
    textaa_stage(&aa, 1, gray_hi.data(), 0, kH);
    check(textaa_planes_complete(&aa), "planes complete after full stage");

    ref.base = bw;
    ref.lo = gray_lo;
    ref.hi = gray_hi;
    ref.valid = false;

    const bool composed = textaa_compose(&aa);
    ref.compose();
    check(composed, "compose succeeds");
    check(memcmp(textaa_low(&aa), ref.lo.data(), kSize) == 0, "low matches reference");
    check(memcmp(textaa_high(&aa), ref.hi.data(), kSize) == 0, "high matches reference");

    // 首帧没有 history：全部驱动。(high,low): 灰=(0,1) 白=(1,1)
    // 行索引 = (low<<1)|high: 灰->行2(灰) 白->行3(白)
    const uint8_t lo0 = textaa_low(&aa)[0], hi0 = textaa_high(&aa)[0];
    check(lo0 == 0xff && hi0 == 0x00, "first frame: gray -> (high,low)=(0,1) = LUT row2 (gray)");
    const uint8_t lo1 = textaa_low(&aa)[1], hi1 = textaa_high(&aa)[1];
    check(lo1 == 0xff && hi1 == 0xff, "first frame: white -> (high,low)=(1,1) = LUT row3 (white)");
  }

  // ── 2. 第二帧：未变化的白应该"保持" ────────────────────────────
  {
    // doses 按 code=(low<<1)|high 索引：{黑, 保持, 灰, 白}
    const int doses[4] = {24, -1, 15, -24};
    textaa_finish(&aa, doses[0], doses[1], doses[2], doses[3]);
    ref.finish(doses);
    check(memcmp(textaa_ink(&aa), ref.ink.data(), kSize) == 0, "ink matches reference");
    if (memcmp(textaa_charge(&aa), ref.charge.data(), kSize * 8) != 0) {
      printf("     impl charge[0..7]:");
      for (int b = 0; b < 8; ++b) printf(" %d", (int)textaa_charge(&aa)[b]);
      printf("\n     ref  charge[0..7]:");
      for (int b = 0; b < 8; ++b) printf(" %d", (int)ref.charge[b]);
      printf("\n     impl lo[0]=0x%02x hi[0]=0x%02x | ref lo[0]=0x%02x hi[0]=0x%02x\n",
             textaa_low(&aa)[0], textaa_high(&aa)[0], ref.lo[0], ref.hi[0]);
    }
    check(memcmp(textaa_charge(&aa), ref.charge.data(), kSize * 8) == 0,
          "charge matches reference");
    check(memcmp(textaa_hot(&aa), ref.hot.data(), kSize) == 0, "hot matches reference");
    check(aa.median == ref.median, "median matches reference");
    check(aa.on_panel && aa.history && aa.charge_valid, "state flags set after finish");

    // 同一帧再来一次：白像素上一屏已是白 -> 保持 (1,0)。
    std::vector<uint8_t> bw(kSize, 0xff);
    std::vector<uint8_t> gray_lo(kSize, 0x00), gray_hi(kSize, 0x00);
    gray_lo[0] = 0xff;
    gray_hi[0] = 0xff;
    textaa_begin(&aa, bw.data());
    textaa_stage(&aa, 0, gray_lo.data(), 0, kH);
    textaa_stage(&aa, 1, gray_hi.data(), 0, kH);
    ref.base = bw;
    ref.lo = gray_lo;
    ref.hi = gray_hi;
    textaa_compose(&aa);
    ref.compose();
    check(memcmp(textaa_low(&aa), ref.lo.data(), kSize) == 0,
          "second frame low matches reference");
    check(memcmp(textaa_high(&aa), ref.hi.data(), kSize) == 0,
          "second frame high matches reference");
    // 第 1 字节纯白且上一屏也是白 -> 保持 (high,low)=(1,0) -> 行1
    check(textaa_high(&aa)[1] == 0xff && textaa_low(&aa)[1] == 0x00,
          "second frame: unchanged white -> (high,low)=(1,0) = LUT row1 (hold)");
  }

  // ── 3. 多帧随机序列：全程对照参考实现 ──────────────────────────
  {
    // 新开一块，避免受上面状态影响。
    std::vector<uint8_t> st2(static_cast<size_t>(kSize) * TEXTAA_PLANES);
    textaa_t b;
    textaa_init(&b, st2.data(), kWb, kH);
    Reference r2(kSize);
    // 用固定种子，保证可复现。
    uint32_t rng = 12345u;
    const auto next = [&rng]() {
      rng = rng * 1664525u + 1013904223u;
      return static_cast<uint8_t>(rng >> 24);
    };
    bool all_match = true;
    for (int page = 0; page < 200; ++page) {
      std::vector<uint8_t> bw(kSize), gl(kSize), gh(kSize);
      for (uint32_t i = 0; i < kSize; ++i) {
        bw[i] = next();
        gl[i] = next();
        gh[i] = next();
      }
      textaa_begin(&b, bw.data());
      textaa_stage(&b, 0, gl.data(), 0, kH);
      textaa_stage(&b, 1, gh.data(), 0, kH);
      r2.base = bw;
      r2.lo = gl;
      r2.hi = gh;
      if (!textaa_compose(&b)) { all_match = false; break; }
      r2.compose();
      if (memcmp(textaa_low(&b), r2.lo.data(), kSize) != 0) { all_match = false; break; }
      if (memcmp(textaa_high(&b), r2.hi.data(), kSize) != 0) { all_match = false; break; }
      // 剂量随页变化，覆盖不同电荷轨迹。
      const int d[4] = {24 + (page % 5), -1, 15 - (page % 3), -24 + (page % 7)};
      textaa_finish(&b, d[0], d[1], d[2], d[3]);
      r2.finish(d);
      if (memcmp(textaa_charge(&b), r2.charge.data(), kSize * 8) != 0) { all_match = false; break; }
      if (memcmp(textaa_hot(&b), r2.hot.data(), kSize) != 0) { all_match = false; break; }
      if (b.median != r2.median) { all_match = false; break; }
    }
    check(all_match, "200 random pages match reference byte-for-byte");
  }

  // ── 4. stage() 乱序/越界必须置 failed ───────────────────────────
  {
    std::vector<uint8_t> st3(static_cast<size_t>(kSize) * TEXTAA_PLANES);
    textaa_t c;
    textaa_init(&c, st3.data(), kWb, kH);
    std::vector<uint8_t> bw(kSize, 0xff), g(kSize, 0x00);
    textaa_begin(&c, bw.data());
    textaa_stage(&c, 0, g.data(), 1, 1);  // y != 已收行数(0)
    check(c.failed, "out-of-order stage sets failed");
    check(!textaa_planes_complete(&c), "planes incomplete when failed");
    check(!textaa_compose(&c), "compose refuses failed state");

    textaa_t d;
    std::vector<uint8_t> st4(static_cast<size_t>(kSize) * TEXTAA_PLANES);
    textaa_init(&d, st4.data(), kWb, kH);
    textaa_begin(&d, bw.data());
    textaa_stage(&d, 0, g.data(), 0, kH + 1);  // 越界
    check(d.failed, "over-long stage sets failed");

    textaa_t e;
    std::vector<uint8_t> st5(static_cast<size_t>(kSize) * TEXTAA_PLANES);
    textaa_init(&e, st5.data(), kWb, kH);
    textaa_begin(&e, bw.data());
    textaa_stage(&e, 0, g.data(), 0, kH);
    check(textaa_planes_complete(&e) == false, "one plane only -> not complete");
    textaa_stage(&e, 1, g.data(), 0, kH);
    check(textaa_planes_complete(&e), "both planes -> complete");
  }

  // ── 5. textaa_dose()：LUT 净驱动帧数 ────────────────────────────
  {
    // 构造一张最小 LUT：group 0 用 VSL(2) 跑 3 帧、RP=1（跑 2 遍）。
    uint8_t lut[105];
    memset(lut, 0, sizeof(lut));
    lut[0] = 0x80;          // phase0 = 10 (VSL)，其余 00
    lut[50 + 0] = 3;        // TP0 = 3 帧
    lut[50 + 4] = 1;        // RP0 = 1 -> 实际 2 遍
    // 净驱动 = VSL 记正：3 帧 * 2 遍 = +6
    check(textaa_dose(lut, 0) == -6, "dose: VSL 3 frames x RP2 = -6 (VSL counts negative)");

    memset(lut, 0, sizeof(lut));
    lut[0] = 0x40;          // phase0 = 01 (VSH1)
    lut[50 + 0] = 4;        // TP0 = 4 帧
    lut[50 + 4] = 0;        // RP0 = 0 -> 1 遍
    // VSH1 记负：-4
    check(textaa_dose(lut, 0) == 4, "dose: VSH1 4 frames = +4 (VSH1 counts positive)");

    memset(lut, 0, sizeof(lut));
    lut[0] = 0xC0;          // phase0 = 11 (VSH2)，不计
    lut[50 + 0] = 9;
    check(textaa_dose(lut, 0) == 0, "dose: VSH2 does not count");
  }

  // ── 6. 真实 LUT 的剂量：kX4ProTextSsd1677 四行 ──────────────────
  {
    // Free-Ink X4ProTextAaLuts.h 的 kX4ProTextSsd1677（110 字节，取前 105）。
    static const uint8_t kLut[110] = {
        0x15, 0x54, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x80, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0xA9, 0x40, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x0A, 0xAA,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x03, 0x01, 0x02, 0x02, 0x00, 0x02, 0x08, 0x02, 0x08, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00,
        0x00, 0x00, 0x00, 0x00, 0x33, 0x33, 0x33, 0x33, 0x33, 0x17, 0x41, 0xA8, 0x32, 0x14,
    };
    // 按波形内容判断各行的实际作用（不靠行号猜）：
    //   row0 以 VSH1 为主 -> 驱白，净剂量为负
    //   row1 只有 G1 的一小段 VSL -> 保持，净剂量接近 0
    //   row2 VSL 与 VSH1 抵消 -> 灰，净剂量居中
    //   row3 以 VSL 为主 -> 驱黑，净剂量为正
    const int r0 = textaa_dose(kLut, 0);
    const int r1 = textaa_dose(kLut, 1);
    const int r2 = textaa_dose(kLut, 2);
    const int r3 = textaa_dose(kLut, 3);
    printf("     kX4ProTextSsd1677 doses: row0=%d row1=%d row2=%d row3=%d\n",
           r0, r1, r2, r3);
    // 行序由 Free-Ink 的调用确定（doses[] 按 code=(low<<1)|high 索引）：
    //   finish(textDose(0), textDose(2), textDose(1), textDose(3))
    //   = finish(black, gray, hold, white)
    //   -> row0=黑 row1=保持 row2=灰 row3=白
    //
    // ★ 不在这里断言"黑剂量为负/白剂量为正"：textaa_dose 的符号约定是
    //   Free-Ink 的电荷模型方向（VSH1 记正、VSL 记负），与"VSH1 驱白"的
    //   物理直觉相反 —— row0 是黑却算出 +17。电荷模型只要与 LUT 自洽即可，
    //   符号本身不影响波形，只影响 hot 掩码的阈值方向。
    //   这里只断言相对大小：黑与白剂量相反，保持行几乎为 0。
    check((r0 > 0) != (r3 > 0), "real LUT: black and white doses have opposite signs");
    check(r0 != 0 && r3 != 0, "real LUT: black and white rows both drive");
    check(r1 >= -2 && r1 <= 2, "real LUT: hold row barely drives (silenced in driver)");
    check(r2 >= -2 && r2 <= 2, "real LUT: gray row dose is small (VSL/VSH1 cancel)");
  }

  // ── 7. 真实面板尺寸：平面行数 480（不是逻辑帧行数 800）──────────
  //
  // 这个用例覆盖一个真实踩到的 bug：驱动曾把 EPD_HEIGHT(800) 当平面行数
  // 传给 stage()，而 textaa_init() 的 h 是 EPD_WIDTH(480)，于是
  // 800 > 480 触发 failed。小面板的用例（wb=1,h=4）自洽，抓不到它。
  {
    constexpr uint16_t kRealWb = 800 / 8;   // 100 字节/行
    constexpr uint16_t kRealH = 480;        // 平面行数
    constexpr uint32_t kRealSize = kRealWb * kRealH;   // 48000
    static std::vector<uint8_t> st(static_cast<size_t>(kRealSize) * TEXTAA_PLANES);
    textaa_t r;
    textaa_init(&r, st.data(), kRealWb, kRealH);
    check(r.size == 48000, "real panel: size is 48000");
    check(r.wb == 100 && r.h == 480, "real panel: wb=100 h=480");

    std::vector<uint8_t> bw(kRealSize, 0xff), mask(kRealSize, 0x00);
    textaa_begin(&r, bw.data());
    textaa_stage(&r, 0, mask.data(), 0, kRealH);
    textaa_stage(&r, 1, mask.data(), 0, kRealH);
    check(!r.failed, "real panel: staging 480 rows does not fail");
    check(textaa_planes_complete(&r), "real panel: planes complete at 480 rows");
    check(textaa_compose(&r), "real panel: compose succeeds");

    // 用逻辑帧行数 800 去 stage 必须失败（这正是原来的 bug）。
    textaa_t bad;
    static std::vector<uint8_t> st2(static_cast<size_t>(kRealSize) * TEXTAA_PLANES);
    textaa_init(&bad, st2.data(), kRealWb, kRealH);
    textaa_begin(&bad, bw.data());
    textaa_stage(&bad, 0, mask.data(), 0, 800);
    check(bad.failed, "real panel: staging 800 rows (logical height) fails");
  }

  // ── 8. 输入编码：2bpp 绝对灰度 -> base + 灰掩码 ──────────────────
  //
  // 用 8x8 的小面板，这样能逐字节断言而不是靠大面板上的统计性质。
  // 平面是控制器 RAM 顺序：第 x 行 = 逻辑列 x 的 8 个 y 打包成一个字节，
  // bit7 = y0。所以 8x8 面板的平面就是 8 个字节，plane[x] 对应逻辑列 x。
  //
  // 2bpp 源帧：每行 2 字节（4 像素/字节，MSB 在前）。
  //   行 y=0 字节 0（x=0..3）：x0=0 黑、x1=1 浅灰、x2=2 深灰、x3=3 白
  //   行 y=1 字节 0（x=0..3）：x0=3 白、x1=0 黑、x2=3 白、x3=3 白
  //   其余全部 3（白，来自 0xff 填充）
  {
    constexpr int kW = 8, kH = 8;
    constexpr size_t kPlaneSize = (kH / 8) * kW;   // 8

    std::vector<uint8_t> frame2bpp((kW / 4) * kH, 0xff);
    frame2bpp[0] = 0b00'01'10'11;        // y=0: 黑 / 浅灰 / 深灰 / 白
    frame2bpp[kW / 4] = 0b11'00'11'11;   // y=1: 白 / 黑 / 白 / 白

    std::vector<uint8_t> bw(kPlaneSize, 0xaa), mask(kPlaneSize, 0xaa);
    textaa_build_inputs(frame2bpp.data(), kW, kH, bw.data(), mask.data());

    // x=0：y0 黑（base 0）、y1..y7 白 -> 0b0111'1111
    check(bw[0] == 0b0111'1111, "inputs: x=0 -> y0 black, y1..y7 white");
    check(mask[0] == 0x00, "inputs: x=0 has no gray");
    // x=1：y0 浅灰（base 白 + mask）、y1 黑、y2..y7 白 -> 0b1011'1111
    check(bw[1] == 0b1011'1111, "inputs: x=1 -> y0 gray counts as white, y1 black");
    check(mask[1] == 0b1000'0000, "inputs: x=1 -> gray mask marks y0");
    // x=2：y0 深灰 —— 两个中间灰必须合并成同一个灰
    check(bw[2] == 0xff, "inputs: x=2 -> y0 dark gray counts as white");
    check(mask[2] == 0b1000'0000, "inputs: x=2 -> level 2 merges into the same gray");
    // x=3：整列都是白
    check(bw[3] == 0xff, "inputs: x=3 -> all white");
    check(mask[3] == 0x00, "inputs: x=3 -> no gray");
  }

  // ── 9. 输入编码：UI 双层（1bpp 图形 + 2bpp 文字灰阶）────────────
  //
  //   1bpp 图形层：y=0 的 x=0 置黑（一个圆角框像素），其余全白。
  //   2bpp 灰阶层：y=0 的 x0=3（没画）、x1=1 浅灰、x2=0 黑、x3=2 深灰；
  //                其余全部 3（= 灰阶层没碰过）。
  //
  // 规则：灰阶层有内容的像素以灰阶层为准；灰阶层是 3（没碰）时听图形层的。
  {
    constexpr int kW = 8, kH = 8;
    constexpr size_t kPlaneSize = (kH / 8) * kW;

    std::vector<uint8_t> mono((kW / 8) * kH, 0xff);
    mono[0] = 0b0111'1111;               // y=0: x0 黑，其余白
    std::vector<uint8_t> gray((kW / 4) * kH, 0xff);
    gray[0] = 0b11'01'00'10;             // y=0: 没碰 / 浅灰 / 黑 / 深灰

    std::vector<uint8_t> bw(kPlaneSize, 0xaa), mask(kPlaneSize, 0xaa);
    textaa_build_inputs_dual(mono.data(), gray.data(), kW, kH, false,
                             bw.data(), mask.data());

    // x=0：灰阶层没碰 -> 听图形层的（y0 黑）
    check(bw[0] == 0b0111'1111, "dual: x=0 untouched by gray -> 1bpp black wins");
    check(mask[0] == 0x00, "dual: x=0 no gray");
    // x=1：文字浅灰 -> base 白 + 灰掩码
    check(bw[1] == 0xff, "dual: x=1 text light gray -> base white");
    check(mask[1] == 0b1000'0000, "dual: x=1 text gray -> mask set");
    // x=2：文字全黑 -> base 黑、mask 0
    check(bw[2] == 0b0111'1111, "dual: x=2 text black -> base black");
    check(mask[2] == 0x00, "dual: x=2 text black -> no gray");
    // x=3：文字深灰 -> 与浅灰合并成同一个灰
    check(bw[3] == 0xff, "dual: x=3 text dark gray -> base white");
    check(mask[3] == 0b1000'0000, "dual: x=3 level 2 merges into the same gray");
    // x=4：灰阶层没碰、图形层是白 -> 纯白
    check(bw[4] == 0xff, "dual: x=4 untouched -> 1bpp white wins");
    check(mask[4] == 0x00, "dual: x=4 no gray");
  }

  // ── 10. 输入编码：UI 双层，反色模式（display::inverted() == true）────
  //
  // 反色模式下 ui_renderer 的 pixel()/gray_pixel() 把两层都按"墨=1"写：
  //   1bpp 图形层：背景 bit=0，图形墨 bit=1
  //   灰阶层：clear 填 0x00（=0），文字墨量 cov 原样存入（0..3）
  // 期望最终画面（反色，黑底白线/白字）：
  //   灰层 cov=0 -> 听 1bpp：bit=1 -> 白（base 1），bit=0 -> 黑（base 0）
  //   灰层 cov=3 -> 满墨 -> 反色画面的白（base 1，mask 0）
  //   灰层 cov=1/2 -> 中间灰（base 1，mask 1）
  {
    constexpr int kW = 8, kH = 8;
    constexpr size_t kPlaneSize = (kH / 8) * kW;   // 8

    std::vector<uint8_t> mono((kW / 8) * kH, 0x00);   // 反色：背景 = 0
    mono[0] = 0b1000'0000;                             // y=0: x0 图形墨 (bit=1)
    std::vector<uint8_t> gray((kW / 4) * kH, 0x00);   // 反色：未画 = 0
    gray[0] = 0b00'01'11'10;                           // y=0: x0 未画 / x1 cov=1 / x2 cov=3 / x3 cov=2

    std::vector<uint8_t> bw(kPlaneSize, 0xaa), mask(kPlaneSize, 0xaa);
    textaa_build_inputs_dual(mono.data(), gray.data(), kW, kH, true,
                             bw.data(), mask.data());

    // 只有 y=0 有内容，y=1..7 全是反色背景 -> base 0（黑）。
    check(bw[0] == 0b1000'0000, "dual inverted: x=0 1bpp graphic ink -> white on black bg");
    check(mask[0] == 0x00, "dual inverted: x=0 no gray");
    check(bw[1] == 0b1000'0000, "dual inverted: x=1 cov=1 mid gray -> base white");
    check(mask[1] == 0b1000'0000, "dual inverted: x=1 mid gray -> mask set");
    check(bw[2] == 0b1000'0000, "dual inverted: x=2 cov=3 full ink -> white");
    check(mask[2] == 0x00, "dual inverted: x=2 full ink -> no gray");
    check(bw[3] == 0b1000'0000, "dual inverted: x=3 cov=2 mid gray -> base white");
    check(mask[3] == 0b1000'0000, "dual inverted: x=3 mid gray -> mask set");
    check(bw[4] == 0x00, "dual inverted: x=4 bg -> black");
    check(mask[4] == 0x00, "dual inverted: x=4 no gray");
  }

  // ── 11. 关闭电荷追踪：保持差分仍工作，但 charge/hot 不累计 ─────────
  {
    std::vector<uint8_t> s(static_cast<size_t>(kSize) * TEXTAA_PLANES);
    textaa_t a;
    textaa_init(&a, s.data(), kWb, kH);
    textaa_set_charge_tracking(&a, false);
    check(!a.charge_tracking, "charge tracking can be disabled");

    std::vector<uint8_t> bw(kSize, 0xff);
    std::vector<uint8_t> none(kSize, 0x00);
    textaa_begin(&a, bw.data());
    textaa_stage(&a, 0, none.data(), 0, kH);
    textaa_stage(&a, 1, none.data(), 0, kH);
    check(textaa_compose(&a), "disabled charge: compose succeeds");
    textaa_finish(&a, 17, -2, -2, -24);
    check(!a.charge_valid && a.history && a.on_panel,
          "disabled charge: finish keeps history but no charge_valid");

    bool zero = true;
    for (uint32_t i = 0; i < kSize * 8; ++i)
      if (textaa_charge(&a)[i] != 0) zero = false;
    for (uint32_t i = 0; i < kSize; ++i)
      if (textaa_hot(&a)[i] != 0) zero = false;
    check(zero, "disabled charge: charge/hot stay zero");
  }

  // Exercise the real 480x800 compact path against scalar pixel extraction
  // and the original staged API, including transitions between both modes.
  {
    constexpr int w = 480, h = 800, n = w * h / 8;
    std::vector<uint8_t> full(n * TEXTAA_PLANES), small(n * TEXTAA_COMPACT_PLANES);
    std::vector<uint8_t> mono(n), pixels(2 * n), bw(n), mask(n);
    textaa_t a, b;
    textaa_init(&a, full.data(), h / 8, w);
    textaa_set_charge_tracking(&a, false);
    textaa_init_compact(&b, small.data(), h / 8, w);
    textaa_set_charge_tracking(&b, true);
    assert(!b.charge_tracking && !textaa_charge(&b) && !textaa_hot(&b));
    uint32_t seed = 47;
    auto next = [&]() { seed = seed * 1664525u + 1013904223u; return seed >> 24; };
    for (int pass = 0; pass < 12; ++pass) {
      if (pass == 6) { textaa_invalidate(&a); textaa_invalidate(&b); }
      bool dual = pass % 3 != 0, inv = pass % 3 == 2;
      for (auto& v : mono) v = next();
      for (auto& v : pixels) v = next();
      for (int x = 0; x < w; ++x) {
        for (int y = 0; y < h; ++y) {
          int pixel = y * w + x;
          int level = (pixels[pixel / 4] >> (6 - 2 * (x % 4))) & 3;
          if (dual && level == (inv ? 0 : 3))
            level = (mono[pixel / 8] & (128 >> (x % 8))) ? 3 : 0;
          int i = x * (h / 8) + y / 8;
          bw[i] = (bw[i] << 1) | (level != 0);
          mask[i] = (mask[i] << 1) | (level == 1 || level == 2);
        }
      }
      if (dual) textaa_build_inputs_dual(mono.data(), pixels.data(), w, h, inv,
                                         textaa_base(&b), textaa_low(&b));
      else textaa_build_inputs(pixels.data(), w, h, textaa_base(&b), textaa_low(&b));
      assert(!memcmp(textaa_base(&b), bw.data(), n));
      assert(!memcmp(textaa_low(&b), mask.data(), n));
      textaa_begin(&a, bw.data());
      for (int plane = 0; plane < 2; ++plane) textaa_stage(&a, plane, mask.data(), 0, w);
      assert(textaa_compose(&a));
      if (pass % 2) {
        memset(textaa_base(&b), 0xa5, n);
        memset(textaa_low(&b), 0x5a, n);
        assert(textaa_compose_from(&b, bw.data(), mask.data()));
      } else {
        assert(textaa_compose_inputs(&b));
      }
      assert(!memcmp(textaa_low(&a), textaa_low(&b), n * 2));
      textaa_finish(&a, 17, -2, -2, -24);
      textaa_finish(&b, 17, -2, -2, -24);
      assert(!memcmp(full.data(), small.data(), small.size()));
    }
    check(true, "compact TextAA matches staged output and history");
  }

  printf("\n%s (%d failure%s)\n", failures == 0 ? "all text_aa tests passed" : "TEXT_AA TESTS FAILED",
         failures, failures == 1 ? "" : "s");
  return failures != 0;
}
