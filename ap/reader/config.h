#pragma once

// READER 项目级配置常量
//
// 引脚定义已移到 board_pins.h（ESP 版把引脚和参数混在这个文件里）。
//
// 这里只放"与平台无关"的常量：屏幕几何、排版区域、输入时序、
// 索引文件格式、进度保存策略。

#include <cstdint>

// ============================================================
// Screen
// ============================================================
#define EPD_WIDTH           480
#define EPD_HEIGHT          800
#define EPD_BUFFER_SIZE     ((EPD_WIDTH * EPD_HEIGHT) / 8)  // 48000 bytes
#define TOUCH_BACK_BUTTON_X 16
#define TOUCH_BACK_BUTTON_Y (EPD_HEIGHT - 72)
#define TOUCH_BACK_BUTTON_W 128
#define TOUCH_BACK_BUTTON_H 56

// ============================================================
// SD card mount point（与 reader_sdcard.c 里保持一致）
// ============================================================
#define SD_MOUNT_POINT      "/sdcard"
// 系统保留目录（字库等），文件浏览不展示。
#define SD_SYSTEM_DIR       SD_MOUNT_POINT "/reader"
#define SD_FONT_DIR         SD_SYSTEM_DIR "/fonts"

// ============================================================
// Paths and directory limits
// ============================================================
#define MAX_PATH_LEN        1024
#define MAX_DIR_ENTRIES     4096
#define MAX_FILENAME_DISPLAY 48

// ============================================================
// Index file format
// ============================================================
#define IDX_READ_BLOCK_SIZE (512 * 1024)  // 512 KiB per PSRAM pipeline buffer
#define IDX_TEMP_SUFFIX     ".tmp"
#define IDX_EXT             ".ridx"
#define IDX_MAGIC           0x52455849   // "IXER" little-endian
#define IDX_VERSION         0x0001

// ============================================================
// Text layout
// ============================================================
#define LAYOUT_MARGIN_LEFT   24
#define LAYOUT_MARGIN_RIGHT  24
#define LAYOUT_MARGIN_TOP    64
#define LAYOUT_TEXT_WIDTH    (EPD_WIDTH - LAYOUT_MARGIN_LEFT - LAYOUT_MARGIN_RIGHT)
#define LAYOUT_DEFAULT_FONT_SIZE 32

// ============================================================
// Progress persistence
// ============================================================
// No sleep on this device, so "save before sleep" no longer exists.
// The debounce and the every-N-pages force-save are what protect progress
// when the user flips the physical power switch.
#define PROGRESS_SAVE_DELAY_MS 10000
#define PROGRESS_SAVE_EVERY_N_PAGES 20
#define PROGRESS_MAX_BOOKMARKS 64

// ============================================================
// Touch input（A5 阶段使用；本文件只定义时序常量）
// ============================================================
// Tap: 触摸时长上限与允许位移
#define TOUCH_TAP_MAX_MS        300
#define TOUCH_TAP_MAX_MOVE_PX   24
// Double tap: 两次 tap 之间的最大间隔。
// ★ 双击功能已取消（状态机里没有任何 DoubleClick 处理分支），Tap 现在
//   抬起即发出，不再等这个窗口。常量保留给将来恢复双击时使用。 */
#define TOUCH_DOUBLE_TAP_MS     300
// Long press: 按住多久算长按
#define TOUCH_LONGPRESS_MS      700
// Swipe: 判为滑动的最小位移与最大时长
#define TOUCH_SWIPE_MIN_PX      60
#define TOUCH_SWIPE_MAX_MS      600
// 章节跳转列表一页显示的行数（render/hit-test/page-swipe 共用）
#define CHAPTER_VISIBLE_ROWS    8

