// u8g2 -> READER 1bpp 帧缓冲适配层实现
//
// 详见 ui_gfx.h 的设计说明。

#include "ui_gfx.h"

#include <cstring>

#include "display_settings.h"
#include "pal/pal_mem.h"
#include "third_party/u8g2/u8g2.h"

namespace reader::ui {
namespace {

// u8g2 的纯内存后端。它不接任何硬件：u8x8_d_null_cb 对所有消息返回 0，
// u8x8_cad_empty 什么都不做。这样 u8g2 只负责"往 tile buffer 里画像素"，
// 搬运到 Frame 由 gfx_flush_to() 完成——整条链路可以在宿主机上单测。
u8g2_t g_u8g2;

// tile 缓冲（48000 字节）必须放 PSRAM，不能放静态 .bss。
//
// 内部 SRAM 只有约 116 KiB 且大部分是任务栈；索引构建时只剩约 69 KB，
// 还要放 64 KiB 的 bmp_advances（见 txt_reader.cpp 的 kInternalReserve）。
// 一个常驻的 48 KB 静态 SRAM 缓冲会把它挤爆，导致建索引时
// rtos_core0_create_thread() 失败。与 g_gray_frame 一样按需分配到 PSRAM。
uint8_t* g_tile_buffer = nullptr;
bool g_ready = false;

// u8g2 只用 u8x8_display_info_t 描述几何（它没有独立的 display_info 结构）。
// tile 尺寸必须是 8 的倍数：480/8=60、800/8=100，正好整除。
u8x8_display_info_t g_display_info;

// u8g2 的显示回调：所有消息都返回 0，不触碰硬件。
uint8_t null_display_cb(u8x8_t* u8x8, uint8_t msg, uint8_t arg_int, void* arg_ptr) {
  (void)u8x8;
  (void)msg;
  (void)arg_int;
  (void)arg_ptr;
  return 0;
}

uint8_t null_byte_cb(u8x8_t* u8x8, uint8_t msg, uint8_t arg_int, void* arg_ptr) {
  (void)u8x8;
  (void)msg;
  (void)arg_int;
  (void)arg_ptr;
  return 0;
}

uint8_t null_gpio_cb(u8x8_t* u8x8, uint8_t msg, uint8_t arg_int, void* arg_ptr) {
  (void)u8x8;
  (void)msg;
  (void)arg_int;
  (void)arg_ptr;
  return 0;
}

}  // namespace

bool gfx_init() {
  if (g_ready) return true;

  if (g_tile_buffer == nullptr) {
    g_tile_buffer = static_cast<uint8_t*>(pal_psram_malloc(kGfxBufferBytes));
    if (g_tile_buffer == nullptr) {
      // 分配失败就让调用方退回"不画 u8g2 图形"的路径：菜单仍然有文字，
      // 只是没有圆角框和图标。绝不能在这里崩掉整个界面。
      return false;
    }
  }

  std::memset(&g_display_info, 0, sizeof(g_display_info));
  g_display_info.tile_width = kGfxTileWidth;
  g_display_info.tile_height = kGfxTileHeight;
  g_display_info.pixel_width = kGfxWidth;
  g_display_info.pixel_height = kGfxHeight;
  // 无翻转/偏移：逻辑坐标就是屏幕坐标。
  g_display_info.default_x_offset = 0;
  g_display_info.flipmode_x_offset = 0;

  std::memset(&g_u8g2, 0, sizeof(g_u8g2));

  // u8x8_Setup() 会经 u8x8_SetupMemory() 从 display_cb 里取 display_info，
  // 而我们的 null 回调不持有任何几何信息。所以改用 SetupDefaults 打底，
  // 再手工装上 display_info 和四个回调——这正是 u8x8_Setup() 的内部步骤。
  u8x8_SetupDefaults(&g_u8g2.u8x8);
  g_u8g2.u8x8.display_info = &g_display_info;
  g_u8g2.u8x8.display_cb = null_display_cb;
  g_u8g2.u8x8.cad_cb = u8x8_cad_empty;
  g_u8g2.u8x8.byte_cb = null_byte_cb;
  g_u8g2.u8x8.gpio_and_delay_cb = null_gpio_cb;

  // 全缓冲：tile_buf_height 取整屏高度，一次画完再搬运，图形可跨行绘制。
  // ll_hvline 选 vertical_top_lsb：tile 内 8 行按 LSB=顶行排列，与 Frame
  // 的 MSB=左、逐行 60 字节布局对应（搬运时逐行 memcpy 即可）。
  u8g2_SetupBuffer(&g_u8g2, g_tile_buffer, kGfxTileHeight,
                   u8g2_ll_hvline_vertical_top_lsb, &u8g2_cb_r0);

  // u8g2 的 draw_color=1 表示"画黑"。我们只要"哪里画了"，颜色语义由
  // Frame 的 pixel()/inverted() 统一处理，所以这里固定用 1。
  u8g2_SetDrawColor(&g_u8g2, 1);
  u8g2_ClearBuffer(&g_u8g2);

  g_ready = true;
  return true;
}

bool gfx_ready() { return g_ready; }

void gfx_clear() {
  if (!g_ready) return;
  u8g2_ClearBuffer(&g_u8g2);
}

void gfx_rframe(int x, int y, int w, int h, int r) {
  if (!g_ready || w <= 0 || h <= 0) return;
  u8g2_DrawRFrame(&g_u8g2, x, y, w, h, r);
}

void gfx_rbox(int x, int y, int w, int h, int r) {
  if (!g_ready || w <= 0 || h <= 0) return;
  u8g2_DrawRBox(&g_u8g2, x, y, w, h, r);
}

void gfx_box(int x, int y, int w, int h) {
  if (!g_ready || w <= 0 || h <= 0) return;
  u8g2_DrawBox(&g_u8g2, x, y, w, h);
}

void gfx_frame(int x, int y, int w, int h) {
  if (!g_ready || w <= 0 || h <= 0) return;
  u8g2_DrawFrame(&g_u8g2, x, y, w, h);
}

void gfx_hline(int x, int y, int w) {
  if (!g_ready || w <= 0) return;
  u8g2_DrawHLine(&g_u8g2, x, y, w);
}

void gfx_vline(int x, int y, int h) {
  if (!g_ready || h <= 0) return;
  u8g2_DrawVLine(&g_u8g2, x, y, h);
}

void gfx_line(int x0, int y0, int x1, int y1) {
  if (!g_ready) return;
  u8g2_DrawLine(&g_u8g2, x0, y0, x1, y1);
}

void gfx_circle(int cx, int cy, int r, bool filled) {
  if (!g_ready || r <= 0) return;
  if (filled) {
    u8g2_DrawDisc(&g_u8g2, cx, cy, r, U8G2_DRAW_ALL);
  } else {
    u8g2_DrawCircle(&g_u8g2, cx, cy, r, U8G2_DRAW_ALL);
  }
}

void gfx_xbmp(int x, int y, int w, int h, const uint8_t* bitmap) {
  if (!g_ready || bitmap == nullptr || w <= 0 || h <= 0) return;
  u8g2_DrawXBMP(&g_u8g2, x, y, w, h, bitmap);
}

void gfx_dither(int x, int y, int w, int h, int step) {
  if (!g_ready || w <= 0 || h <= 0) return;
  if (step < 2) step = 2;
  // 棋盘格：逐点判断 (px+py) % step == 0。1bpp 下这是最省墨的"次要"层级，
  // 比整块涂黑轻得多，也不会像灰度那样在局部刷新里留下残影。
  for (int py = y; py < y + h; ++py) {
    for (int px = x; px < x + w; ++px) {
      if (((px - x) + (py - y)) % step == 0) {
        u8g2_DrawPixel(&g_u8g2, px, py);
      }
    }
  }
}

void gfx_flush_to(Frame frame) {
  if (!g_ready || frame.pixels == nullptr) return;
  // 几何不一致就什么都不做：宁可少画，也不要按错误的 stride 写坏帧缓冲。
  if (frame.width != kGfxWidth || frame.height != kGfxHeight) return;

  // 两边的位布局不同，必须逐位转置，不能 memcpy：
  //
  //   u8g2 (vertical_top_lsb)：tile 内一个字节 = 同一 x 的连续 8 个 y，
  //                            bit0 是其中最小的 y。
  //                            字节序：按 y 方向 8 行一组，组内每字节一个 x。
  //   Frame：                  一个字节 = 同一 y 的连续 8 个 x，MSB 是最小的 x。
  //
  // 所以 (x, y) 在 u8g2 里的位置是：
  //   byte = (y/8) * (tile_width*8) + x      （每组 8 行，占 tile_width*8 字节）
  //   bit  = y % 8
  // 在 Frame 里的位置是：
  //   byte = y * stride + x/8,  bit = 7 - (x % 8)
  //
  // 调试确认：DrawHLine(100,200,50) 在 u8g2 缓冲里落在 byte 12100、bit0，
  // 即 (x=100, y=200) —— 与上式一致。
  const bool inverted = display::inverted();
  for (int y = 0; y < kGfxHeight; ++y) {
    const uint8_t* tile_row = g_tile_buffer + (y / 8) * (kGfxTileWidth * 8);
    const uint8_t bit_mask = static_cast<uint8_t>(1u << (y % 8));
    uint8_t* dst_row = frame.pixels + y * frame.stride;
    for (int x = 0; x < kGfxWidth; ++x) {
      if ((tile_row[x] & bit_mask) == 0) continue;
      // Frame 约定：1=白 0=黑；inverted 时整体取反。
      // 要"变黑"：正常模式清位，反显模式置位。
      const uint8_t mask = static_cast<uint8_t>(0x80u >> (x % 8));
      if (inverted) {
        dst_row[x / 8] |= mask;
      } else {
        dst_row[x / 8] = static_cast<uint8_t>(dst_row[x / 8] & ~mask);
      }
    }
  }
}

}  // namespace reader::ui
