#include "battery.h"

#include <driver/adc.h>
#include <driver/adc_types.h>
#include <driver/gpio.h>

// ★ gpio_driver.h 没有 extern "C" 包裹，直接 include 会拿到 C++ 修饰过的
//   名字（epd_driver.c 是 .c 文件所以没事）。SDK 里的定义在
//   middleware/driver/bk7258_ap/gpio_driver.c，是 C 编译的，所以这里必须
//   自己按 C 链接声明，否则链接期 undefined reference。
extern "C" bk_err_t gpio_dev_unmap(gpio_id_t gpio_id);

#include "battery_math.h"
#include "board_pins.h"
#include "pal/pal_kv.h"
#include "pal/pal_log.h"
#include "pal/pal_rtos.h"
#include "pal/pal_time.h"

#define TAG "reader.bat"

namespace reader::battery {
namespace {

constexpr char kNamespace[] = "battery";
constexpr char kScaleKey[]  = "scale_permille";
constexpr char kOffsetKey[] = "offset_mv";

// GPIO1 <-> ADC13 是 soc/adc_map.h 里 ADC_DEV_MAP 写死的：
//     {ADC_13, GPIO_1, GPIO_DEV_ADC13},
// 通道号不能随便换。
constexpr adc_chan_t kChannel = ADC_13;

constexpr uint32_t kSamplePeriodMs = 30000;
constexpr uint32_t kTaskStack      = 4096;
constexpr int      kTaskPriority   = 3;      // 低于 touch_task(5)，不抢 UI
constexpr uint32_t kSettleMs       = 10;     // Q1 导通到分压稳定
constexpr uint32_t kReadTimeoutMs  = 1000;

// 显示值变化超过这个量才值得重绘一次屏幕；以下视为抖动。
// 电池缓慢放电时 30s 一次采样几乎总落在同一个桶里，所以不会变成
// "每 30s 闪一次屏"。
constexpr uint16_t kRedrawThresholdMv = 10;

bool     g_ready     = false;
bool     g_has_value = false;
uint16_t g_last_mv   = 0;
uint16_t g_shown_mv  = 0;   // 上次真正上屏的值，用于重绘阈值判断
int32_t  g_scale     = kDefaultScalePermille;
int32_t  g_offset    = kDefaultOffsetMv;
volatile bool g_redraw = false;

bool g_task_started = false;

// 显示串由 label() 按需格式化到这个缓冲。
//
// ★ 不把字符串存在"采样任务写、触摸任务读"的共享变量里：那样 snprintf 与
//   渲染可能并发，最坏情况读到半截字符串（闪一帧乱码）。现在共享的只有
//   g_last_mv / g_has_value 两个 16/8 位整数（ARM32 上对齐访问天然原子），
//   字符串只在触摸任务里生成，零竞争。
char g_label[12] = "--";

// board_pins.h 里的引脚是裸 int（C 头文件，也用给 C 源码）。本文件是 C++17、
// 且 SDK 全局带 -Werror 不带 -fpermissive，所以每次调用都要显式转成 gpio_id_t。
constexpr gpio_id_t kCtlPin = static_cast<gpio_id_t>(PIN_BAT_CTL);

/* ── BAT_CTL ────────────────────────────────────────────────────── */

// 关断：高阻。R2 把栅极拉回 BAT，Vgs = 0。
void ctl_high_z() {
  gpio_config_t cfg = {};

  // ★ 必须先 unmap。SDK 的 bk_gpio_set_config() 一进门就检查第二功能位
  //   （gpio_ll_check_func_mode_enable），只要这位是 1 就整条配置直接丢弃，
  //   连 io_mode 都不设。GPIO23 开机表里原本是 LCD_R3，见 epd_driver.c 里
  //   对同一个坑的说明。
  gpio_dev_unmap(kCtlPin);

  cfg.io_mode  = GPIO_IO_DISABLE;   // 高阻
  cfg.pull_mode = GPIO_PULL_DISABLE;
  if (bk_gpio_set_config(kCtlPin, &cfg) != BK_OK) {
    PAL_LOGW(TAG, "cannot set BAT_CTL(GPIO%d) to high-Z", PIN_BAT_CTL);
  }
}

// 导通：输出低（低有效）。
void ctl_enable() {
  gpio_config_t cfg = {};

  gpio_dev_unmap(kCtlPin);

  cfg.io_mode  = GPIO_OUTPUT_ENABLE;
  cfg.pull_mode = GPIO_PULL_DISABLE;
  if (bk_gpio_set_config(kCtlPin, &cfg) != BK_OK) {
    PAL_LOGW(TAG, "cannot set BAT_CTL(GPIO%d) as output", PIN_BAT_CTL);
    return;
  }
  bk_gpio_set_output_low(kCtlPin);
}

/* ── 标定值 ─────────────────────────────────────────────────────── */

// 两个键都存 int32 blob。缺失时保留默认值 —— 这不是错误，出厂就是默认。
//
// ★ size 是**输入输出**参数：pal_kv_get_blob() 把 *size 当缓冲区容量传给
//   bk_get_env_enhance()，返回后再写回实际长度。传 0 进去等于"读 0 字节"，
//   bk_get_env_enhance 返回 0，这里就被判成 NOT_FOUND —— 表现是标定值
//   明明写进去了，重启却回到默认。必须传 sizeof(value)。
void load_calibration() {
  int32_t value = 0;
  size_t size = sizeof(value);

  if (pal_kv_get_blob(kNamespace, kScaleKey, &value, &size) == READER_OK &&
      size == sizeof(value)) {
    // 防写错：分压比不可能小于 1.0（不可能是负分压）或大于 4.0。
    if (value >= 1000 && value <= 4000) {
      g_scale = value;
    } else {
      PAL_LOGW(TAG, "bad scale_permille=%d; using default", (int)value);
    }
  }

  value = 0;
  size = sizeof(value);
  if (pal_kv_get_blob(kNamespace, kOffsetKey, &value, &size) == READER_OK &&
      size == sizeof(value)) {
    if (value > -1000 && value < 1000) {
      g_offset = value;
    } else {
      PAL_LOGW(TAG, "bad offset_mv=%d; using default", (int)value);
    }
  }
}

/* ── 缓存与显示串 ───────────────────────────────────────────────── */

void publish(uint16_t battery_mv) {
  g_last_mv = battery_mv;
  g_has_value = is_valid(battery_mv);

  if (!g_has_value) {
    // 从"有效"掉到"无效"也要重绘一次，让屏上的旧数字变成 "--"。
    if (g_shown_mv != 0) {
      g_shown_mv = 0;
      g_redraw = true;
    }
    return;
  }

  // 只有数值变化够大才请求重绘：电池缓慢放电时 30s 一次采样几乎总落在
  // 同一个 10mV 桶里，所以不会变成"每 30s 闪一次屏"。
  const uint16_t diff = battery_mv > g_shown_mv ? battery_mv - g_shown_mv
                                                : g_shown_mv - battery_mv;
  if (g_shown_mv == 0 || diff >= kRedrawThresholdMv) {
    g_shown_mv = battery_mv;
    g_redraw = true;
  }
}

/* ── 后台任务 ───────────────────────────────────────────────────── */

void battery_task(void* arg) {
  (void)arg;

  for (;;) {
    pal_delay_ms(kSamplePeriodMs);
    sample_now();
  }
}

}  // namespace

reader_err_t init() {
  if (g_ready) return READER_OK;

  if (PIN_BAT_ADC < 0 || PIN_BAT_CTL < 0) {
    PAL_LOGW(TAG, "battery pins not configured (ADC=%d CTL=%d)",
             PIN_BAT_ADC, PIN_BAT_CTL);
    return READER_ERR_NOT_FOUND;
  }

  load_calibration();

  // 把读到的标定值打出来：现场"标定后重启失效"这类问题，
  // 一眼就能看出是没写进去、还是读的时候被判成默认值了。
  PAL_LOGI(TAG, "calibration loaded: scale=%d/1000 offset=%dmV",
           (int)g_scale, (int)g_offset);
  if (g_scale == kDefaultScalePermille && g_offset == kDefaultOffsetMv) {
    PAL_LOGI(TAG, "no calibration stored (factory default); "
                  "run `reader_bat <mV>` to calibrate");
  }

  // 先保证不耗电，再谈测量。
  ctl_high_z();

  // 把 GPIO1 永久映射到 ADC13。按 SDK 注释（saradc_example.c:130-133），
  // 这个映射"只做一次，之后该脚专职给 ADC"，因此不配对的 deinit。
  if (bk_adc_chan_init_gpio(kChannel) != BK_OK) {
    PAL_LOGW(TAG, "adc_chan_init_gpio(%d) failed", (int)kChannel);
    return READER_FAIL;
  }

  g_ready = true;
  PAL_LOGI(TAG, "ready: BAT_ADC=GPIO%d(ADC%d) BAT_CTL=GPIO%d scale=%d/1000 offset=%dmV",
           PIN_BAT_ADC, (int)kChannel, PIN_BAT_CTL, (int)g_scale, (int)g_offset);
  return READER_OK;
}

reader_err_t sample_now() {
  if (!g_ready) return READER_ERR_INVALID_STATE;

  adc_config_t cfg = {};
  cfg.chan          = kChannel;
  cfg.adc_mode      = ADC_CONTINUOUS_MODE;
  cfg.src_clk       = ADC_SCLK_XTAL_26M;
  cfg.clk           = 0x30A0C5;            // 与 saradc_example() 一致
  cfg.saturate_mode = ADC_SATURATE_MODE_3;
  cfg.steady_ctrl   = 7;
  cfg.adc_filter    = 0;
  cfg.sample_rate   = 0;
  cfg.is_open       = 0;
  cfg.vol_div       = ADC_VOL_DIV_NONE;    // 让 SDK 走该通道的默认档

  ctl_enable();
  pal_delay_ms(kSettleMs);

  uint16_t raw = 0;
  uint16_t pin_mv = 0;
  bool ok = false;

  if (bk_adc_acquire() == BK_OK) {
    if (bk_adc_init(kChannel) == BK_OK &&
        bk_adc_set_config(&cfg) == BK_OK &&
        bk_adc_enable_bypass_clalibration() == BK_OK &&
        bk_adc_start() == BK_OK) {
      // ★ 只读一次。
      //
      // 曾经在这里"丢掉第一笔再读第二笔"（怕 Q1 刚导通、前端没建立）。
      // 那是错的：CP 侧 adc_isr() 采满 32 个样本后先 set_semaphore，
      // 紧接着就调 bk_adc_stop()（cp/.../adc_driver.c:766-769），而
      // bk_adc_stop() 会 s_adc_buf.sample_cnt = 0 并关掉中断。所以第二次
      // bk_adc_read() 只会等满 1s 超时，然后读到被清零的缓冲 —— 读数偏低。
      //
      // 建立时间已经由下面的 kSettleMs 保证，不需要再丢样本。
      if (bk_adc_read(&raw, kReadTimeoutMs) == BK_OK) ok = true;
      bk_adc_stop();
    }
    bk_adc_deinit(kChannel);
    bk_adc_release();
  }

  // 无论成败都关断，绝不把分压器留在通路上（那是持续 21µA 的漏电）。
  ctl_high_z();

  if (!ok) {
    PAL_LOGW(TAG, "sample failed");
    return READER_FAIL;
  }

  // ★ AP 侧 bk_adc_data_calculate() 返回的就是**毫伏**：CP 的
  //   saradc_data_calculate_handler() 已经乘过 1000（saradc_server.c:272）。
  //   SDK 自带的 cli_adc.c:86-87 又乘一次 1000，那是它的 bug，不能照抄。
  pin_mv = bk_adc_data_calculate(raw, static_cast<UINT8>(kChannel));

  const uint16_t mv = to_battery_mv(pin_mv, g_scale, g_offset);

  PAL_LOGI(TAG, "raw=%u pin=%umV bat=%umV", raw, pin_mv, mv);

  // 引脚接近 2V 说明已经贴到 ADC 线性区上限，标定或分压比需要复核。
  if (pin_mv > 2000) {
    PAL_LOGW(TAG, "pin %umV near ADC full scale; check divider ratio", pin_mv);
  }

  publish(mv);
  return READER_OK;
}

bool last_mv(uint16_t* out) {
  if (out != nullptr) *out = g_last_mv;
  return g_has_value;
}

std::string_view label() {
  // 只在调用方（触摸任务）里格式化，见 g_label 处的说明。
  if (!g_has_value) return std::string_view("--");

  const int n = format_volts(g_label, sizeof(g_label), g_last_mv);
  if (n <= 0) return std::string_view("--");
  return std::string_view(g_label, static_cast<size_t>(n));
}

reader_err_t start_task() {
  if (g_task_started) return READER_OK;

  if (reader_task_create(battery_task, "reader_bat", kTaskStack, nullptr,
                         kTaskPriority) != 0) {
    PAL_LOGE(TAG, "cannot start battery task");
    return READER_FAIL;
  }

  g_task_started = true;
  return READER_OK;
}

bool take_redraw_request() {
  if (!g_redraw) return false;
  g_redraw = false;
  return true;
}

/* ── 现场标定 ───────────────────────────────────────────────────── */

reader_err_t calibrate_to(uint16_t actual_mv) {
  if (!g_ready) return READER_ERR_INVALID_STATE;
  if (!is_valid(actual_mv)) {
    PAL_LOGW(TAG, "calibrate: %umV out of range [%u, %u]",
             actual_mv, kMinValidMv, kMaxValidMv);
    return READER_ERR_INVALID_ARG;
  }

  // 先采一次拿到"当前显示的读数"（未经电池侧标定的引脚值）。
  if (sample_now() != READER_OK) return READER_FAIL;
  if (!g_has_value || g_last_mv == 0) {
    PAL_LOGW(TAG, "calibrate: no valid reading");
    return READER_FAIL;
  }

  const uint16_t shown = g_last_mv;

  // 新比例 = 旧比例 × 实际 / 显示。
  // 用 int64 中间量：2065 × 4120 ≈ 8.5e6，int32 也够，但留余量防将来放大。
  const int64_t next = (static_cast<int64_t>(g_scale) * actual_mv) / shown;
  if (next < 1000 || next > 4000) {
    PAL_LOGW(TAG, "calibrate: computed scale %d out of [1000,4000]; ignored",
             (int)next);
    return READER_ERR_INVALID_ARG;
  }

  g_scale = static_cast<int32_t>(next);
  g_offset = 0;

  // 落盘。pal_kv_set_blob() 内部会 commit（bk_save_env），所以成功返回
  // 就意味着已经进 flash。失败必须明确报出来 —— 静默失败会导致
  // "标定当时生效、重启回到默认"这种很难查的现象。
  const reader_err_t scale_result =
      pal_kv_set_blob(kNamespace, kScaleKey, &g_scale, sizeof(g_scale));
  const reader_err_t offset_result =
      pal_kv_set_blob(kNamespace, kOffsetKey, &g_offset, sizeof(g_offset));

  if (scale_result != READER_OK || offset_result != READER_OK) {
    PAL_LOGE(TAG, "calibrate: persist failed (scale=%d offset=%d); "
                  "value applies to this boot only",
             scale_result, offset_result);
    return READER_FAIL;
  }

  // 回读验证：确认刚写进去的值真的能读回来。EasyFlash 的 ENV 区很小，
  // 写满时会触发 GC，极端情况下新值可能没落地。
  {
    int32_t verify_scale = 0;
    size_t verify_size = sizeof(verify_scale);
    if (pal_kv_get_blob(kNamespace, kScaleKey, &verify_scale, &verify_size) != READER_OK ||
        verify_scale != g_scale) {
      PAL_LOGE(TAG, "calibrate: read-back mismatch (%d != %d)",
               (int)verify_scale, (int)g_scale);
      return READER_FAIL;
    }
  }

  PAL_LOGI(TAG, "calibrated: shown=%umV actual=%umV -> scale=%d/1000 offset=%d (persisted)",
           shown, actual_mv, (int)g_scale, (int)g_offset);

  // 用新系数立刻重采一次并刷新显示。
  g_shown_mv = 0;      // 强制下次比较认为"变了"
  sample_now();
  return READER_OK;
}

void get_calibration(int32_t* scale_permille, int32_t* offset_mv) {
  if (scale_permille != nullptr) *scale_permille = g_scale;
  if (offset_mv != nullptr) *offset_mv = g_offset;
}

reader_err_t reset_calibration() {
  g_scale = kDefaultScalePermille;
  g_offset = kDefaultOffsetMv;

  if (pal_kv_set_blob(kNamespace, kScaleKey, &g_scale, sizeof(g_scale)) != READER_OK ||
      pal_kv_set_blob(kNamespace, kOffsetKey, &g_offset, sizeof(g_offset)) != READER_OK) {
    PAL_LOGW(TAG, "reset_calibration: cannot persist");
    return READER_FAIL;
  }

  PAL_LOGI(TAG, "calibration reset to %d/1000, offset %d",
           (int)g_scale, (int)g_offset);
  g_shown_mv = 0;
  if (g_ready) sample_now();
  return READER_OK;
}

}  // namespace reader::battery
