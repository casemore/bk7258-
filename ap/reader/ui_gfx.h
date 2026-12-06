#pragma once

// u8g2 -> READER 1bpp 帧缓冲适配层
//
// u8g2 自带一整套 1bpp 图形能力（圆角框、位图图标、圆/多边形、点阵图案），
// 但它只往自己的 tile buffer 里画。这里把它接到本工程已有的 1bpp Frame 上，
// 让 u8g2 的图形与现有的 Noto 文字渲染共存。
//
// 为什么不直接让 u8g2 画进 Frame：
//   * Frame 的约定是 1=白 0=黑，且受 display::inverted() 影响（见
//     ui_renderer.cpp 的 pixel()）；u8g2 的约定是 bit=1 表示"画了"。
//     两套约定直接混用会在反显时出错。
//   * 两边的位布局不同：u8g2 的 vertical_top_lsb 是"一个字节 = 同一 x 的
//     连续 8 个 y"，Frame 是"一个字节 = 同一 y 的连续 8 个 x、MSB 在左"。
//     所以 flush 必须逐位转置，不能 memcpy。详见 ui_gfx.cpp 的 gfx_flush_to()。
//
// 文字不走 u8g2：u8g2 的字体是私有 RLE 位图格式，与 reader_font.h 的
// Noto 字库（1bpp/2bpp 双模 + glyph metrics）不兼容，且自带 CJK 字库只有
// 12px 点阵。因此这里只借 u8g2 的图形，画字仍用 ui_renderer 的 draw_utf8。

#include <cstdint>

#include "pal/pal_err.h"
#include "ui_renderer.h"

namespace reader::ui {

// u8g2 实例的内存需求：480x800 全缓冲模式。
// tile_width = 480/8 = 60 字节，tile_height = 800/8 = 100 行。
// 全缓冲（_f）模式一次画完整屏再搬运，不分页，图形可以跨行绘制。
constexpr int kGfxWidth = 480;
constexpr int kGfxHeight = 800;
constexpr int kGfxTileWidth = kGfxWidth / 8;    // 60
constexpr int kGfxTileHeight = kGfxHeight / 8;  // 100
// u8g2 全缓冲的 tile 缓冲大小：tile_width * tile_buf_height * 8 字节。
// tile_buf_height 取整屏 100 行时即整幅 1bpp 图 = 48000 字节。
constexpr int kGfxBufferBytes = kGfxTileWidth * kGfxTileHeight * 8;

// 初始化 u8g2（纯内存后端，不碰任何硬件）。返回 false 表示初始化失败。
// 重复调用是安全的（内部只初始化一次）。
bool gfx_init();

// u8g2 是否已成功初始化。
bool gfx_ready();

// 清空 u8g2 的绘图缓冲（画之前调用）。
void gfx_clear();

// 画一个圆角矩形边框。r 为圆角半径。
void gfx_rframe(int x, int y, int w, int h, int r);

// 画一个实心圆角矩形。
void gfx_rbox(int x, int y, int w, int h, int r);

// 画一个实心矩形。
void gfx_box(int x, int y, int w, int h);

// 画一个矩形边框。
void gfx_frame(int x, int y, int w, int h);

// 画一条水平线（w 个像素）。
void gfx_hline(int x, int y, int w);

// 画一条垂直线（h 个像素）。
void gfx_vline(int x, int y, int h);

// 画一条任意方向的直线。
void gfx_line(int x0, int y0, int x1, int y1);

// 画一个圆（半径 r）。
void gfx_circle(int cx, int cy, int r, bool filled);

// 画 XBM 位图图标。bitmap 按行存储，每行 (w+7)/8 字节。
//
// 位序是 **LSB 在左**（u8g2_DrawXBMP 走 u8g2_DrawHXBMP，mask 从 1 起步）。
// 注意这与 u8g2_DrawBitmap 相反（后者 MSB 在左），也与你熟悉的 XBM
// 工具默认输出相反——转换图标数据时要按 LSB 在左重排，否则图标会左右镜像。
//
// 这是菜单图标的来源：图标以位图形式内嵌在代码里，不占字体。
void gfx_xbmp(int x, int y, int w, int h, const uint8_t* bitmap);

// 画点阵图案填充的矩形（棋盘格），用于"次要/禁用"视觉层级。
// step 为格距（>=2），默认 2 像素一格。
void gfx_dither(int x, int y, int w, int h, int step = 2);

// 把 u8g2 缓冲里已画好的图形叠到 Frame 上。
//
// 合成规则：u8g2 里 bit=1 的像素在 Frame 里变成"黑"，其余保持 Frame
// 原有内容——所以可以在同一个 Frame 上先画 u8g2 图形、再画 Noto 文字，
// 两边互不覆盖。inverted 状态下由 Frame 的 pixel() 语义统一处理，这里
// 只负责"哪里该是黑"。
//
// 背景为白（clear 之后）时效果与直接作画一致；只在局部作画时，调用方
// 应先 clear 整个 Frame。
void gfx_flush_to(Frame frame);

}  // namespace reader::ui
