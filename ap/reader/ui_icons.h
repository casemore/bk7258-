#pragma once

// 主菜单图标（1bpp 位图，24x24）。
//
// 位序：**LSB 在左**（u8g2_DrawXBMP 的约定，见 ui_gfx.h 的 gfx_xbmp）。
// 每行 3 字节（24/8），共 24 行 = 72 字节/图标。
// 画的时候由 ui_renderer 放在行首，图标尺寸与行高匹配。
//
// 图标是手工绘制的极简线条风格：墨水屏 1bpp 下线条比填充更清晰，
// 也不会在局部刷新里留下大块残影。

#include <cstdint>

namespace reader::ui::icons {

constexpr int kIconSize = 24;
constexpr int kIconStride = kIconSize / 8;  // 3 字节/行

// 文件浏览器：打开的书。
extern const uint8_t kBook[kIconSize * kIconStride];

// WiFi 文件管理：信号弧线。
extern const uint8_t kWifi[kIconSize * kIconStride];

// 蓝牙文件接收：蓝牙符号。
extern const uint8_t kBluetooth[kIconSize * kIconStride];

// 设置：齿轮。
extern const uint8_t kSettings[kIconSize * kIconStride];

// 关于：圆圈里的 i。
extern const uint8_t kAbout[kIconSize * kIconStride];

}  // namespace reader::ui::icons
