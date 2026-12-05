// READER 触摸驱动实现
//
// 依赖 Beken 的 tp 驱动：
//   bk_tp_driver_init(&config)       启动驱动线程并自动探测面板
//   bk_tp_read_info_callback(tp_data_t*)  由驱动线程回调（弱符号，这里实现）
//
// 回调在驱动自己的线程里执行，因此只往队列里塞数据，不做任何耗时操作。

#include "touch_driver.h"

#include <driver/tp.h>
#include <driver/tp_types.h>
#include <tp_sensor_devices.h>

#include "board_pins.h"
#include "pal/pal_log.h"
#include "pal/pal_rtos.h"
#include "pal/pal_time.h"

#define TAG "reader.touch"

namespace reader::touch {
// 驱动回调（C 链接）需要访问这些状态，因此用具名内部命名空间而非匿名命名空间。
namespace detail {

struct RawEvent {
  uint16_t x;
  uint16_t y;
  uint8_t down; /* 1 = down/move, 0 = up */
  uint32_t ms;
};

reader_queue_t g_queue = nullptr;
bool g_ready = false;
const char* g_panel = "none";
int g_screen_w = 480;
int g_screen_h = 800;

}  // namespace detail

using detail::RawEvent;
using detail::g_queue;
using detail::g_ready;
using detail::g_panel;
using detail::g_screen_w;
using detail::g_screen_h;

bool driver_ready() { return g_ready; }

const char* driver_panel_name() { return g_panel; }

Point driver_map(Point raw) {
  /* 面板坐标系由 tp 驱动按 ppi 配置初始化，正常情况下已经是屏幕坐标。
   * 如果实机发现方向反了，在这里加镜像（见 README 的触摸标定小节）。 */
  Point out;
  out.x = raw.x;
  out.y = raw.y;
  if (out.x < 0) out.x = 0;
  if (out.y < 0) out.y = 0;
  if (out.x >= g_screen_w) out.x = g_screen_w - 1;
  if (out.y >= g_screen_h) out.y = g_screen_h - 1;
  return out;
}

bool driver_poll(bool* out_down, Point* out_point, uint32_t* out_ms) {
  if (g_queue == nullptr) return false;

  RawEvent event;
  if (!reader_queue_recv(g_queue, &event, PAL_NO_WAIT)) return false;

  if (out_down != nullptr) *out_down = event.down != 0;
  if (out_ms != nullptr) *out_ms = event.ms;
  if (out_point != nullptr) {
    Point raw;
    raw.x = event.x;
    raw.y = event.y;
    *out_point = driver_map(raw);
  }
  return true;
}

reader_err_t driver_init(int screen_width, int screen_height) {
  if (g_ready) return READER_OK;

  g_screen_w = screen_width;
  g_screen_h = screen_height;

  /* 触摸引脚必须在 board_pins.h 里定案；未配置就明确拒绝，
   * 不要带着 SDK 默认的 GPIO6/9/38 去抢别人的脚。 */
  if (PIN_TP_INT < 0 || PIN_TP_RST < 0) {
    PAL_LOGW(TAG, "touch pins not configured (INT=%d RST=%d); edit board_pins.h",
             PIN_TP_INT, PIN_TP_RST);
    return READER_ERR_NOT_SUPPORTED;
  }

  /* 深度必须 ≤ PAL_QUEUE_MAX_DEPTH（pal_rtos.c:17，当前为 8）。
   * 这里曾被写成 16，queue_create 会静默拒绝（只打一行 bad args），
   * 于是触摸整体不可用 —— 与触摸 IC 通不通无关。
   * 8 个事件足够：驱动回调入队很快，消费端 5ms 一轮。 */
  g_queue = reader_queue_create(PAL_QUEUE_MAX_DEPTH, sizeof(RawEvent));
  if (g_queue == nullptr) {
    PAL_LOGE(TAG, "cannot create touch event queue");
    return READER_ERR_NO_MEM;
  }

  tp_config_t config = {};
  uint32_t ppi = (uint32_t)screen_width;
  ppi <<= 16;
  ppi |= (uint32_t)screen_height;
  config.ppi = static_cast<media_ppi_t>(ppi);
  config.int_type = TP_INT_TYPE_FALLING_EDGE;
  config.refresh_rate = 20; /* 20ms 一次读取 */
  config.tp_num = TP_SUPPORT_MAX_NUM;

  /* reader 独立初始化触摸，需要先注册 SDK 编译启用的传感器表。 */
  tp_sensor_devices_init();
  const bk_err_t result = bk_tp_driver_init(&config);
  if (result != BK_OK) {
    PAL_LOGE(TAG, "bk_tp_driver_init failed: %d", result);
    reader_queue_delete(g_queue);
    g_queue = nullptr;
    return READER_FAIL;
  }

  const tp_device_t* device = bk_tp_get_device();
  g_panel = (device != nullptr && device->name != nullptr) ? device->name : "unknown";

  g_ready = true;
  PAL_LOGI(TAG, "touch panel %s ready (%dx%d)", g_panel, screen_width, screen_height);
  return READER_OK;
}

void driver_deinit(void) {
  if (!g_ready) return;

  bk_tp_driver_deinit();
  if (g_queue != nullptr) {
    reader_queue_delete(g_queue);
    g_queue = nullptr;
  }
  g_ready = false;
}

}  // namespace reader::touch

// ─────────────────────────────────────────────────────────────
// 驱动回调：SDK 里是 __bk_weak 的，这里给出强符号实现。
// 运行在 tp 驱动线程上下文，只做入队。
// ─────────────────────────────────────────────────────────────
extern "C" void bk_tp_read_info_callback(tp_data_t *tp_data) {
  if (tp_data == nullptr || reader::touch::detail::g_queue == nullptr) return;

  reader::touch::detail::RawEvent event;
  event.x = tp_data->x_coordinate;
  event.y = tp_data->y_coordinate;
  event.down = (tp_data->event == TP_EVENT_TYPE_UP) ? 0 : 1;
  event.ms = (uint32_t)(tp_data->timestamp);

  reader_queue_send(reader::touch::detail::g_queue, &event, 0);
}
