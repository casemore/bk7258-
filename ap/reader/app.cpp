// READER 应用核心
//
//
// 本阶段的职责（A3）：
//   * 初始化字体/显示设置
//   * 挂载 SD 卡
//   * 把主菜单 / 文件浏览 / 关于 三个界面渲染进 1bpp 帧缓冲
//   * 用串口 CLI 注入输入事件驱动状态机（触摸在 A5 接入）
//
// 尚未接入：墨水屏驱动（A2）、阅读页正文与索引（A4）。
// 渲染结果目前只做校验和打印，等 A2 完成后直接送屏。

#include "app.h"

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "bk_private/bk_init.h"
#include "pal/pal_err.h"
#include "pal/pal_file.h"
#include "pal/pal_log.h"
#include "pal/pal_mem.h"
#include "pal/pal_rtos.h"
#include "pal/pal_time.h"

#include "bmp_decoder.h"
#include "battery.h"
#include "config.h"
#include "display_settings.h"
#include "epub/epub_cache.h"
#include "epub/epub_image.h"
#include "epub/epub_marker.h"
#include "epub/epub_meta.h"
#include "file_browser.h"
#include "font_settings.h"
#include "menu.h"
#include "reading_session.h"
#include "reader_font.h"
#include "reader_sdcard.h"
#include "reader_ui_bridge.h"
#include "ui_renderer.h"
#include "wifi_file_service.h"
#include "touch/gesture.h"
#include "touch/hit_test.h"
#include "touch/touch_driver.h"
#include "touch_probe.h"
#include "epd_driver.h"

#define TAG "reader.app"

namespace {

reader::ui::StateMachine g_ui;
reader::reading::Session g_session;

/* 阅读页灰度帧：480x800 / 4 = 96000 字节（2bpp，0=黑 3=白），
 * 懒分配到 PSRAM。字体加载失败时由回收钩子释放，之后按需重建。 */
uint8_t* g_gray_frame = nullptr;

/* UI 文字灰阶叠加层：480x800 / 4 = 96000 字节（2bpp）。
 *
 * UI 图形（圆角框/分隔线/图标/进度点）是纯黑白，留在 1bpp 的 g_frame 里；
 * 文字的灰阶信息单独画到这里。上屏时两层合成 TextAA 输入：
 *   base = g_frame（1bpp，含图形 + 阈值化文字）
 *   gray = 本层（文字的完整灰阶）
 * 只有 AA 开启时才分配。 */
uint8_t* g_ui_gray = nullptr;

/* 图片查看器当前显示的文件，避免每次按键都重解码同一张图。 */
std::string g_image_path;

/* 灰度/单色两套“已上屏”记录。只有一种模式有效：另一种上屏后前一套
 * 记录作废，否则内容没变会被误判成可以跳过刷新。
 * g_presented / g_presented_hash 定义在下面"上屏策略"段。 */
bool g_gray_presented = false;
uint32_t g_gray_presented_hash = 0;
extern bool g_presented;
extern uint32_t g_presented_hash;

/* reclaim_gray_buffers() 为了给大字体腾出连续块，释放过 TextAA 平面和
 * UI 灰阶层。字体加载完之后要按当前设置补回来。 */
bool g_aa_buffers_reclaimed = false;

reader_err_t ensure_gray_frame() {
  if (g_gray_frame != nullptr) return READER_OK;
  g_gray_frame = static_cast<uint8_t*>(pal_psram_malloc(EPD_GRAY_BYTES));
  if (g_gray_frame == nullptr) {
    PAL_LOGE(TAG, "cannot allocate %u-byte reader gray frame",
             static_cast<unsigned>(EPD_GRAY_BYTES));
    return READER_ERR_NO_MEM;
  }
  return READER_OK;
}

void release_gray_frame() {
  if (g_gray_frame != nullptr) {
    pal_psram_free(g_gray_frame);
    g_gray_frame = nullptr;
    PAL_LOGI(TAG, "released reader gray frame to reclaim PSRAM");
  }
  g_gray_presented = false;
}

reader_err_t ensure_ui_gray() {
  if (g_ui_gray != nullptr) return READER_OK;
  g_ui_gray = static_cast<uint8_t*>(pal_psram_malloc(EPD_GRAY_BYTES));
  if (g_ui_gray == nullptr) {
    PAL_LOGE(TAG, "cannot allocate %u-byte UI gray layer",
             static_cast<unsigned>(EPD_GRAY_BYTES));
    return READER_ERR_NO_MEM;
  }
  return READER_OK;
}

void release_ui_gray() {
  if (g_ui_gray != nullptr) {
    pal_psram_free(g_ui_gray);
    g_ui_gray = nullptr;
    PAL_LOGI(TAG, "released UI gray layer to reclaim PSRAM");
  }
}

/* AA 是否真的可用：设置开了，且两层缓冲都分配成功。
 * 分配失败时 apply_aa_setting() 会把设置关掉，这里只是二次确认。 */
bool aa_buffers_ready() {
  return reader::display::reader_gray_antialias() && g_ui_gray != nullptr;
}

/* 「灰度抗锯齿」= TextAA 开关。开启时分配 TextAA 的 13 个平面（624 KB）+
 * UI 灰阶层（96 KB），关闭时全部释放。分配失败则保持 AA 关闭（回退 1bpp
 * 单色），绝不影响阅读。 */
bool apply_aa_setting(bool enabled) {
  if (enabled) {
    if (epd_textaa_enable(true) != 0 || ensure_ui_gray() != READER_OK) {
      PAL_LOGE(TAG, "cannot allocate AA buffers; AA stays off");
      epd_textaa_enable(false);
      release_ui_gray();
      reader::display::set_reader_gray_antialias(false);
      return false;
    }
  } else {
    epd_textaa_enable(false);
    release_ui_gray();
  }
  g_presented = false;      /* 波形换了，屏上内容与缓存记录无关 */
  g_presented_hash = 0;
  g_gray_presented = false;
  g_gray_presented_hash = 0;
  return reader::display::set_reader_gray_antialias(enabled) == READER_OK;
}

/* 可安全回收的大块。给字体 PSRAM 分配失败时使用；不碰阅读会话/索引。
 *
 * ── 为什么必须无条件释放 TextAA 平面 + UI 灰阶层 ──────────────────
 *
 * FreeRTOS heap_4 只合并**相邻**空闲块，不会移动已分配的块。所以堆里的
 * 常驻块会把空闲空间切成几段，任何一个单块都可能装不下大字体位图 —— 即使
 * 空闲总量绰绰有余。实测：AP heap 14.93 MB，free 14.88 MB，但最大单块
 * < 8.75 MB，于是 8.75 / 9.09 / 10.74 MB 的字库全部 NO_MEM，而 5.33 MB
 * 的能加载。
 *
 * 卡在堆中间的就是这三个常驻块：TextAA 平面 624 KB + UI 灰阶层 96 KB
 * + u8g2 tile 48 KB = 768 KB（与 free 的差值 773 KB 精确吻合，差 5 KB
 * 是块头）。tile 缓冲是 u8g2 后端常驻的，动不了；另外两个是纯派生状态，
 * 释放后由 apply_pending_actions() 里的 apply_aa_setting() 重建。
 *
 * 字体切换发生在设置页（屏幕上是 UI 画面，不是阅读页），此刻释放 TextAA
 * 平面不会丢任何东西：textaa_invalidate() 本来就在每次非 TextAA 刷屏后
 * 作废它，下次刷新按"无 history"全屏驱动重建基线。 */
void reclaim_gray_buffers() {
  release_gray_frame();
  release_ui_gray();
  epd_textaa_enable(false);
  /* 记下来：字体加载完之后 apply_pending_actions() 要把 AA 缓冲补回来。 */
  g_aa_buffers_reclaimed = true;
}

uint32_t gray_frame_checksum() {
  uint32_t hash = 2166136261u;
  if (g_gray_frame == nullptr) return hash;
  for (size_t i = 0; i < EPD_GRAY_BYTES; ++i) {
    hash ^= g_gray_frame[i];
    hash *= 16777619u;
  }
  return hash;
}

/* 字体切换前释放阅读器工作集（索引 deque、章节目录、当前页缓存）。
 * 只由用户主动切字体触发：这时候停在设置页，关掉阅读会话是安全的。
 * 不能在 discover_sd_fonts() 的通用回收钩子里做——索引构建过程中也会
 * 调用它，关掉阅读器会把正在使用的文件和索引抽走。 */
void release_reader_working_set() {
  if (g_session.is_open()) {
    PAL_LOGI(TAG, "release reader working set before font switch");
    g_session.close();
  }
  reclaim_gray_buffers();
}

/* UI 就绪标志：reader_app_start() 渲染完首屏后才置位。
 * 输入可能来自触摸任务或 IPC 线程（CP 串口转发的 reader 命令），
 * 启动期间必须挡住，否则会和首屏刷新并发操作 g_ui / EPD。 */
bool g_ui_ready = false;

/* 1bpp 帧缓冲：480x800 / 8 = 48000 字节。放静态区，避免 PSRAM 碎片影响。
 * ESP 版用 std::array，这里保留同样的写法。 */
uint8_t g_frame[EPD_BUFFER_SIZE];
/* 预渲染的下一页 1bpp 帧；只在 Reader 纯文本页使用。 */
uint8_t g_prefetch_frame[EPD_BUFFER_SIZE];
bool g_prefetch_valid = false;
bool g_use_prefetch_frame = false;
uint32_t g_prefetch_page = 0;
std::string g_prefetch_text;

reader::ui::Frame frame_view() {
  return reader::ui::Frame{g_frame, EPD_WIDTH, EPD_HEIGHT, EPD_WIDTH / 8};
}

uint32_t frame_checksum() {
  /* FNV-1a：只用于日志确认"画面确实变了" */
  uint32_t hash = 2166136261u;
  for (size_t i = 0; i < sizeof(g_frame); ++i) {
    hash ^= g_frame[i];
    hash *= 16777619u;
  }
  return hash;
}

/* ── 上屏策略 ──────────────────────────────────────────────────
 *
 * 墨水屏的三种波形见 epd_driver.h：
 *   FULL     温度曲线整屏刷新，最慢但最干净；
 *   FAST     80~127 曲线整屏刷新；
 *   PARTIAL  局刷，最快且不闪。
 *
 * 策略：上电首屏只刷这一次 FAST（同时把 0x24/0x26 写成同一幅图，
 * 给后续局刷留下基线），之后换界面 / 翻页 / 改设置一律 PARTIAL，
 * 不再自动插入 FULL。残影由用户在阅读界面显式触发一次 FAST 清理
 * （见 apply_pending_actions）。帧内容没变时跳过刷新（比如在页边界
 * 上继续翻页）。
 */
/* 首屏用 FAST：epd_init() 不再清屏/预刷，开机只靠这一次快刷上电点亮。 */
epd_refresh_mode_t g_next_refresh = EPD_REFRESH_FAST;
uint32_t g_presented_hash = 0;
bool g_presented = false;

/* 触摸“点第 N 行”目前是靠连续注入 Down 事件实现的（见 tap_* 函数）。
 * 每注入一次都会重绘并上屏；墨水屏一次局部刷新要几百毫秒，点第 5 行
 * 就会连刷 5 次。批处理期间只渲染不上屏，最后的 Confirm 事件负责上屏。 */
int g_present_batch_depth = 0;

void begin_present_batch() { ++g_present_batch_depth; }
void end_present_batch() {
  if (g_present_batch_depth > 0) --g_present_batch_depth;
}

/* ── 端到端延迟测量 ───────────────────────────────────────────────
 *
 * 只看 "state X -> Y" 或 "text aa refresh done: total=Nms" 都会低估：
 *   - 前者从状态切换开始算，漏掉触摸识别和 dispatch 之前的一切；
 *   - 后者从 epd_display_textaa() 内部开始算，漏掉排版和读页。
 *
 * 正确的起点是**触摸事件产生的那一刻**（RawEvent.ms，由 tp 驱动在回调里
 * 打的时间戳），终点是**画面真正上屏之后**（present_* 返回）。
 * 中间的差值才是用户感知到的延迟。
 *
 * 这里在触摸任务里记下起点，由 present_frame()/present_gray() 在成功
 * 上屏后打印。一次输入只打一行，不刷屏。 */
uint32_t g_input_ms = 0;        /* 触发本次渲染的触摸事件时间戳；0 = 无 */
const char* g_input_action = nullptr;

const char* gesture_name(reader::touch::GestureType type) {
  switch (type) {
    case reader::touch::GestureType::Tap: return "tap";
    case reader::touch::GestureType::DoubleTap: return "double-tap";
    case reader::touch::GestureType::LongPress: return "long-press";
    case reader::touch::GestureType::Swipe: return "swipe";
    case reader::touch::GestureType::None: break;
  }
  return "none";
}

void begin_input_timing(const char* action, uint32_t event_ms) {
  g_input_ms = event_ms;
  g_input_action = action;
}

/* 上屏成功后调用。把从触摸到画面出现的总时间打出来。 */
void end_input_timing() {
  if (g_input_ms == 0) return;
  const uint32_t now = pal_now_ms();
  /* 触摸时间戳来自 tp 驱动的 tick，与 pal_now_ms() 同源（都是系统 ms），
   * 但驱动可能滞后，出现负数时按 0 处理而不是打印天文数字。 */
  const uint32_t total = (now >= g_input_ms) ? (now - g_input_ms) : 0;
  PAL_LOGI(TAG, "input->screen: %s total=%ums", g_input_action ? g_input_action : "?",
           (unsigned)total);
  g_input_ms = 0;
  g_input_action = nullptr;
}

void present_frame() {
  /* 批处理期间只渲染不上屏。这里**不能**清掉计时起点：tap_list_row() 之类
   * 的批量操作会先 begin_present_batch() 把中间几帧压住，然后
   * end_present_batch() 再发最后一次 dispatch —— 那次才是真正上屏的。
   * 清掉起点会让真正上屏的那一帧没有计时。直接返回即可。 */
  if (g_present_batch_depth > 0) return;
  if (!epd_is_ready()) return;

  const uint32_t hash = frame_checksum();
  epd_refresh_mode_t mode = g_next_refresh;
  g_next_refresh = EPD_REFRESH_PARTIAL;  /* 后续界面小改动默认走局部刷新 */

  /* 内容没变就跳过——但只对局刷成立：FAST 是用户显式清残影，即使画面
   * 一个像素都没变也必须真的刷一次，否则残影清不掉。
   * AA 开启时也一样：TextAA 靠电荷跟踪决定哪些像素不驱动，跳过一次就少
   * 一次放电荷的机会，所以同样只在 PARTIAL 下跳过。 */
  if (g_presented && hash == g_presented_hash && mode == EPD_REFRESH_PARTIAL) {
    PAL_LOGI(TAG, "frame unchanged; skipping EPD refresh");
    end_input_timing();   /* 没有实际刷屏，但这次输入到此结束 */
    return;
  }

  int ret;
  if (aa_buffers_ready()) {
    /* AA 开启：UI 文字也走 TextAA。1bpp 图形层 + 2bpp 文字灰阶层合成。 */
    ret = epd_display_textaa_dual(g_frame, g_ui_gray, reader::display::inverted());
    if (ret != 0) {
      PAL_LOGW(TAG, "text aa (ui) failed (%d); falling back to mono", ret);
      ret = epd_display(g_frame, mode);
    }
  } else {
    ret = epd_display(g_frame, mode);
  }
  if (ret != 0) {
    PAL_LOGE(TAG, "epd_display(mode=%d) failed: %d", static_cast<int>(mode), ret);
    end_input_timing();
    return;
  }

  g_presented = true;
  g_presented_hash = hash;
  g_gray_presented = false;  /* 灰度帧已不在屏上 */
  end_input_timing();
}

/* 阅读页上屏：TextAA 是唯一的文字抗锯齿路径（4 级灰度阅读路径已删除）。
 * 失败不静默吞掉——回退到 1bpp 单色整屏，保证用户至少能看清字。 */
void present_gray(bool cleanup) {
  if (!epd_is_ready() || g_gray_frame == nullptr) return;
  if (g_present_batch_depth > 0) return;
  (void)cleanup;  /* TextAA 只有整屏路径，电荷跟踪不能只刷窗口 */

  g_next_refresh = EPD_REFRESH_PARTIAL;

  const uint32_t hash = gray_frame_checksum();
  if (g_gray_presented && hash == g_gray_presented_hash) {
    PAL_LOGI(TAG, "gray frame unchanged; skipping EPD refresh");
    end_input_timing();
    return;
  }

  int ret = epd_display_textaa(g_gray_frame);
  if (ret != 0) {
    PAL_LOGE(TAG, "text aa refresh failed (%d); falling back to mono", ret);
    ret = epd_display(g_frame, EPD_REFRESH_FAST);
    if (ret != 0) {
      PAL_LOGE(TAG, "mono fallback failed: %d", ret);
      end_input_timing();
      return;
    }
  }
  g_gray_presented = true;
  g_gray_presented_hash = hash;
  g_presented = false;  /* 单色基线已失效，下一次单色刷新由驱动升级为 FAST */
  end_input_timing();
}

/* ── EPUB 缓存 / 插图 ─────────────────────────────────────────
 *
 * 打开 .epub 时把正文和插图解到 SD 的 .reader_cache 里，之后按普通文本
 * 阅读；图片页按设置走 4/16 级灰度帧，直接 epd_display_image_gray4() /
 * epd_display_gray16()。
 * frame16 384 KB 常驻 PSRAM：翻回上一张图不用重新解码，也不参与字体
 * 回收（回收钩子只清 2bpp 灰度帧和驱动 shadow）。
 */
uint8_t* g_frame16 = nullptr;
std::string g_epub_path;
reader::epub::CachePaths g_epub_cache;
reader::epub::CacheMeta g_epub_meta;
bool g_epub_meta_valid = false;
uint32_t g_epub_image_shown = 0xffffffffu;
int g_epub_image_levels = 16;
std::string g_epub_error;

reader_err_t ensure_frame16() {
  if (g_frame16 != nullptr) return READER_OK;
  g_frame16 = static_cast<uint8_t*>(pal_psram_malloc(EPD_GRAY16_BYTES));
  if (g_frame16 == nullptr) {
    PAL_LOGE(TAG, "cannot allocate %u-byte image frame16",
             static_cast<unsigned>(EPD_GRAY16_BYTES));
    return READER_ERR_NO_MEM;
  }
  PAL_LOGI(TAG, "image frame16 allocated: %u bytes",
           static_cast<unsigned>(EPD_GRAY16_BYTES));
  return READER_OK;
}

/* 按渲染时选定的量化级数（4/16）送上屏。 */
static int display_gray_frame(const uint8_t* frame16, int levels) {
  return levels == 16 ? epd_display_gray16(frame16)
                      : epd_display_image_gray4(frame16);
}

bool load_epub_meta() {
  if (g_epub_meta_valid) return true;
  pal_stat_t info{};
  if (pal_file_stat(g_epub_cache.meta.c_str(), &info) != READER_OK || info.is_dir ||
      info.size < 56 || info.size > reader::epub::kMaxXmlBytes) {
    return false;
  }
  auto* bytes = static_cast<uint8_t*>(pal_psram_malloc(static_cast<size_t>(info.size)));
  if (bytes == nullptr) return false;
  pal_file_t* file = pal_file_open_read(g_epub_cache.meta.c_str());
  const bool read_ok =
      file != nullptr &&
      pal_file_read_exact(file, bytes, static_cast<size_t>(info.size)) != 0;
  if (file != nullptr) pal_file_close(file);
  if (!read_ok) {
    pal_psram_free(bytes);
    return false;
  }
  const std::string_view view(reinterpret_cast<const char*>(bytes),
                              static_cast<size_t>(info.size));
  g_epub_meta_valid = reader::epub::decode_meta(view, g_epub_meta);
  pal_psram_free(bytes);
  if (!g_epub_meta_valid) PAL_LOGW(TAG, "cannot decode EPUB meta.bin");
  return g_epub_meta_valid;
}

std::string epub_image_path(uint32_t index, uint8_t& kind) {
  if (g_epub_meta_valid && index < g_epub_meta.images.size()) {
    const auto& image = g_epub_meta.images[index];
    kind = image.kind;
    std::string path = g_epub_cache.dir + "/";
    path.append(image.name.data(), image.name.size());
    return path;
  }
  kind = reader::epub::kImageJpeg;
  return g_epub_cache.dir + "/img_" + std::to_string(index) + ".jpg";
}

// 返回 true 表示这一页已经由灰度通路直接上屏，render_current 不需要再画。
bool show_epub_image_page(uint32_t index, bool force) {
  const reader_err_t frame_result = ensure_frame16();
  if (frame_result != READER_OK) return false;
  const int levels = reader::display::image_gray16() ? 16 : 4;

  if (g_epub_image_shown == index && g_epub_image_levels == levels && !force)
    return true;
  if (g_epub_image_shown == index && g_epub_image_levels == levels &&
      g_next_refresh == EPD_REFRESH_FAST) {
    // 同一张图只需重发一次整屏波形清残影，不必重新解码。
    if (!epd_is_ready() || display_gray_frame(g_frame16, levels) == 0) {
      g_next_refresh = EPD_REFRESH_PARTIAL;
      g_presented = false;
      g_gray_presented = false;
      return true;
    }
  }

  uint8_t kind = reader::epub::kImageJpeg;
  const std::string path = epub_image_path(index, kind);
  const reader_err_t result = reader::epub::render_image_file(
      path.c_str(), kind, g_frame16, EPD_WIDTH, EPD_HEIGHT, levels,
      reader::display::image_floyd_dither(), reader::display::image_gamma());
  if (result != READER_OK) {
    PAL_LOGW(TAG, "cannot render EPUB image %u (%s): %s",
             static_cast<unsigned>(index), path.c_str(), reader_err_name(result));
    g_epub_image_shown = 0xffffffffu;
    return false;
  }
  if (epd_is_ready()) {
    const int ret = display_gray_frame(g_frame16, levels);
    if (ret != 0) {
      PAL_LOGE(TAG, "EPUB image display failed: %d", ret);
      g_epub_image_shown = 0xffffffffu;
      return false;
    }
  }
  g_next_refresh = EPD_REFRESH_PARTIAL;
  g_presented = false;      /* 单色基线已失效 */
  g_gray_presented = false; /* 2bpp 帧不再在屏上 */
  g_epub_image_levels = levels;
  g_epub_image_shown = index;
  PAL_LOGI(TAG, "EPUB image %u shown (%s)", static_cast<unsigned>(index), path.c_str());
  return true;
}

const char* state_name(reader::ui::State state) {
  switch (state) {
    case reader::ui::State::MainMenu:    return "main-menu";
    case reader::ui::State::FileBrowser: return "file-browser";
    case reader::ui::State::Reader:      return "reader";
    case reader::ui::State::JumpMenu:    return "jump-menu";
    case reader::ui::State::ImageViewer: return "image-viewer";
    case reader::ui::State::WiFiFileMgr: return "wifi";
    case reader::ui::State::Settings:    return "settings";
    case reader::ui::State::About:       return "about";
    case reader::ui::State::Error:       return "error";
  }
  return "?";
}

std::vector<std::string_view> browser_names(reader::ui::StateMachine& ui) {
  std::vector<std::string_view> names;
  const auto& entries = ui.browser().entries();
  names.reserve(entries.size());
  for (const auto& entry : entries) names.push_back(entry.name);
  return names;
}

/* 立刻在屏上显示"索引建立中"，并同步刷出去。
 *
 * 关键是**在阻塞调用之前**完成上屏：TXT 首次打开要现场排版整本书
 * （大书几十秒），EPUB 首次打开要解压整本。如果等 dispatch() 走到
 * render_current() 才画，用户看到的顺序就变成"先卡住，再出现提示"——
 * 正是要修的那个 bug。
 *
 * 这里直接走 FAST 整屏（而不是等 g_next_refresh），因为它必须在任何
 * 后续工作开始前就已经在屏上。索引建完后 open_selected_book() 返回，
 * render_current() 会照常把正文画进帧缓冲并上屏，提示页自然被替换掉。 */
void show_busy_dialog() {
  const reader::ui::Frame frame = frame_view();
  /* AA 开启时 UI 文字也画在灰阶层上，否则提示页会缺字。
   * 这里保存并恢复原指针：本函数是在 render_current() 的 UiGrayScope
   * 作用域里被调用的，无条件置 nullptr 会让外层作用域析构时留下的状态
   * 与预期不符，AA 开启时正文文字会丢。 */
  reader::ui::GrayFrame ui_gray{g_ui_gray, EPD_WIDTH, EPD_HEIGHT, EPD_WIDTH / 4};
  reader::ui::GrayFrame* const previous = reader::ui::ui_gray_target();
  reader::ui::set_ui_gray_target(aa_buffers_ready() ? &ui_gray : nullptr);
  reader::ui::render_indexing_dialog(frame);
  reader::ui::set_ui_gray_target(previous);

  g_next_refresh = EPD_REFRESH_FAST;
  present_frame();
}

/* 判断这本书现在打开是否真的需要现场建索引。命中缓存时只是毫秒级的
 * 读盘，不该闪一下提示页（FAST 整屏要 1.7s，白刷一次比卡顿更难受）。
 *
 * 两个分支都要真的去查，不能"宁可多显示一次"：
 *   - EPUB：ensure_cache() 内部会做 inspect_cache()（stat + 采样哈希 +
 *     逐个校验缓存文件），这里先跑一遍同样的判断。代价是开书时多一次
 *     inspect，但它只是几次 stat 加读 meta.bin，比误刷一屏便宜得多。
 *   - TXT：.ridx 存在就直接读，解析失败会在 build_index() 内部重建；
 *     那种情况下提示页缺失属于极端情况（文件被换掉），可接受。 */
bool book_needs_indexing(const reader::browser::Entry& entry) {
  if (entry.kind == reader::browser::EntryKind::EpubFile) {
    reader::epub::CachePaths paths;
    if (reader::epub::cache_paths(entry.path, paths) != reader::epub::Status::Ok) {
      return true;   /* 连缓存目录都算不出来，多半真要重建 */
    }
    bool fresh = false;
    const reader::epub::Status status = reader::epub::inspect_cache(paths, fresh);
    /* inspect 返回非 Ok 表示源文件/IO 有问题，交给 ensure_cache() 去报错；
     * 这里按"需要处理"返回，让提示页盖住这段等待。 */
    if (status != reader::epub::Status::Ok) return true;
    return !fresh;
  }

  /* TXT：不能只看 .ridx 是否存在。文件存在但内容过期（文件被换过、字号/页边距
   * 改过、kPaginationVersion 提升过）时 build_index() 会重建，而这里若只看
   * stat，用户就会在没有任何提示的情况下等一次整本重排——实教28.txt 上就
   * 出现过：日志里 INVALID_CRC 重建了 992 页，屏上却没有提示页。
   *
   * index_is_fresh() 只读索引的 40 字节文件头，并自己探测源文件编码，所以
   * 代价是两次 open + 少量读，远小于误判后白刷一屏（FAST 整屏 1.7s），也远
   * 小于一次几十秒的静默重建。 */
  reader::text::Reader probe;
  if (probe.open(entry.path.c_str()) != READER_OK) {
    /* 连源文件都打不开：交给下面的 open 去报错，这里不显示提示页。 */
    return false;
  }
  const bool fresh = probe.index_is_fresh();
  probe.close();
  return !fresh;
}

/* 打开文件浏览里选中的 TXT / EPUB。失败返回 false，调用方画错误页。 */
bool open_selected_book(reader::ui::StateMachine& ui) {
  const reader::browser::Entry* entry = ui.browser().selected_entry();
  if (entry == nullptr) return false;
  const bool is_epub = entry->kind == reader::browser::EntryKind::EpubFile;
  if (!is_epub && entry->kind != reader::browser::EntryKind::TextFile) return false;

  /* name 是 UTF-8（用于日志/界面），path 是 FatFs 需要的 GBK 字节。 */
  PAL_LOGI(TAG, "opening %s", entry->name.c_str());
  g_epub_error.clear();

  /* 首次打开大书要现场排版（TXT）或解压整本（EPUB），都要几十秒。
   * 必须在阻塞调用**之前**把提示页刷出去，否则用户先看到的是卡住。 */
  if (book_needs_indexing(*entry)) show_busy_dialog();

  if (is_epub) {
    reader::epub::CacheInfo info;
    std::string detail;
    const reader::epub::Status cache_status =
        reader::epub::ensure_cache(entry->path.c_str(), info, detail);
    if (cache_status != reader::epub::Status::Ok) {
      g_epub_error = reader::epub::status_text(cache_status);
      if (!detail.empty()) {
        g_epub_error += " ";
        g_epub_error += detail;
      }
      PAL_LOGE(TAG, "EPUB cache failed: %s (%s)", g_epub_error.c_str(),
               entry->name.c_str());
      return false;
    }

    g_epub_path = entry->path;
    g_epub_cache = info.paths;
    g_epub_meta_valid = false;
    g_epub_image_shown = 0xffffffffu;
    load_epub_meta();

    reader::text::OpenOptions options;
    options.explicit_markers = true;
    /* 缓存刚重建时正文可能已变，旧偏移不可信，从第一页开始。 */
    const reader_err_t result =
        g_session.open(info.paths.text, options, entry->path, info.fresh);
    if (result != READER_OK) {
      g_epub_error = reader_err_name(result);
      PAL_LOGE(TAG, "cannot read EPUB cache: %s", g_epub_error.c_str());
      return false;
    }
  } else {
    /* 切回 TXT 时丢掉上一本 EPUB 的缓存状态。 */
    g_epub_path.clear();
    g_epub_cache = {};
    g_epub_meta_valid = false;
    g_epub_meta = {};
    g_epub_image_shown = 0xffffffffu;
    const reader_err_t result = g_session.open(entry->path);
    if (result != READER_OK) {
      g_epub_error = reader_err_name(result);
      PAL_LOGE(TAG, "open failed: %s", g_epub_error.c_str());
      return false;
    }
  }

  PAL_LOGI(TAG, "%u pages, %u chapters",
           (unsigned)g_session.page_count(),
           (unsigned)g_session.chapters().size());
  return true;
}

/* 解码并显示一张 BMP（1/2/24-bit）。
 *
 * 1-bit  -> 单色帧，FAST 整屏刷新。
 * 2-bit  -> 原生 4 级灰度帧，直接走阅读页的 4 级灰度波形。
 * 24-bit -> 按设置直接误差扩散到 4 或 16 级；4 级走 X4 单次激活波形，
 *           16 级走校准矩阵波形（慢，质量最好）。 */
reader_err_t show_bmp_image(const std::string& path) {
  pal_file_t* file = pal_file_open_read(path.c_str());
  if (file == nullptr) {
    PAL_LOGE(TAG, "cannot open BMP: %s", path.c_str());
    return READER_ERR_NOT_FOUND;
  }
  const int64_t size64 = pal_file_size(file);
  if (size64 <= 0 || size64 > (int64_t)8 * 1024 * 1024) {
    PAL_LOGE(TAG, "invalid BMP size: %lld bytes", (long long)size64);
    pal_file_close(file);
    return READER_ERR_INVALID_SIZE;
  }
  const size_t file_size = static_cast<size_t>(size64);
  uint8_t* data = static_cast<uint8_t*>(pal_psram_malloc(file_size));
  if (data == nullptr) {
    PAL_LOGE(TAG, "cannot allocate %u bytes for BMP", static_cast<unsigned>(file_size));
    pal_file_close(file);
    return READER_ERR_NO_MEM;
  }
  if (!pal_file_read_exact(file, data, file_size)) {
    PAL_LOGE(TAG, "short read from BMP: %s", path.c_str());
    pal_file_close(file);
    pal_psram_free(data);
    return READER_ERR_INVALID_SIZE;
  }
  pal_file_close(file);

  reader::bmp::ImageInfo info;
  reader_err_t err = reader::bmp::parse_header(data, file_size, info);
  if (err != READER_OK) {
    PAL_LOGE(TAG, "BMP parse failed: %s", reader_err_name(err));
    pal_psram_free(data);
    return err;
  }
  PAL_LOGI(TAG, "BMP %s: %dx%d %ubpp bottom_up=%d", path.c_str(),
           info.width, info.height, static_cast<unsigned>(info.bpp), info.bottom_up);

  if (info.bpp == 1) {
    reader::ui::clear(frame_view(), true);
    err = reader::bmp::render_1bit(data, file_size, info, g_frame,
                                   EPD_WIDTH, EPD_HEIGHT);
    if (err == READER_OK) {
      g_next_refresh = EPD_REFRESH_FAST;
      present_frame();
    }
  } else if (info.bpp == 2) {
    err = ensure_gray_frame();
    if (err == READER_OK) {
      err = reader::bmp::render_2bit(data, file_size, info, g_gray_frame,
                                     EPD_WIDTH, EPD_HEIGHT);
    }
    if (err == READER_OK) {
      /* 强制整屏灰度：图片和上一页文字没有任何可复用的基线。 */
      present_gray(true);
    }
  } else if (info.bpp == 24) {
    uint8_t* frame16 = static_cast<uint8_t*>(pal_psram_malloc(EPD_GRAY16_BYTES));
    if (frame16 == nullptr) {
      PAL_LOGE(TAG, "cannot allocate 16-gray frame buffer");
      pal_psram_free(data);
      return READER_ERR_NO_MEM;
    }
    const int levels = reader::display::image_gray16() ? 16 : 4;
    err = reader::bmp::render_24bit_gray(
        data, file_size, info, frame16, EPD_WIDTH, EPD_HEIGHT, levels,
        reader::display::image_floyd_dither(), reader::display::image_gamma());
    if (err == READER_OK) {
      const int ret = display_gray_frame(frame16, levels);
      err = (ret == 0) ? READER_OK : READER_FAIL;
    }
    pal_psram_free(frame16);
    /* 灰度图像与两个缓存帧都无关，下一次刷新必须真的执行。 */
    g_presented = false;
    g_gray_presented = false;
  } else {
    err = READER_ERR_NOT_SUPPORTED;
  }

  pal_psram_free(data);
  if (err != READER_OK) {
    PAL_LOGE(TAG, "cannot display BMP %s: %s", path.c_str(), reader_err_name(err));
  }
  return err;
}

bool is_image_entry(reader::browser::EntryKind kind) {
  return kind == reader::browser::EntryKind::BmpFile ||
         kind == reader::browser::EntryKind::JpegFile;
}

/* 解码并显示一张 JPEG。
 *
 * tjpgd 流式解码 + image_scale/dither 写进常驻 frame16；24-bit BMP 也走
 * 同一条按设置选 4/16 级的灰度出口。 */
reader_err_t show_jpeg_image(const std::string& path) {
  const reader_err_t frame_result = ensure_frame16();
  if (frame_result != READER_OK) return frame_result;

  const int levels = reader::display::image_gray16() ? 16 : 4;
  const reader_err_t err = reader::epub::render_image_file(
      path.c_str(), reader::epub::kImageJpeg, g_frame16, EPD_WIDTH, EPD_HEIGHT,
      levels, reader::display::image_floyd_dither(),
      reader::display::image_gamma());
  if (err != READER_OK) {
    PAL_LOGE(TAG, "cannot render JPEG %s: %s", path.c_str(),
             reader_err_name(err));
    return err;
  }
  if (epd_is_ready()) {
    const int ret = display_gray_frame(g_frame16, levels);
    if (ret != 0) {
      PAL_LOGE(TAG, "JPEG display failed: %d", ret);
      return READER_FAIL;
    }
  }
  /* 灰度图像与两个缓存帧都无关，下一次刷新必须真的执行。 */
  g_presented = false;
  g_gray_presented = false;
  g_next_refresh = EPD_REFRESH_PARTIAL;
  PAL_LOGI(TAG, "JPEG %s shown", path.c_str());
  return READER_OK;
}

reader_err_t show_image_file(const std::string& path,
                             reader::browser::EntryKind kind) {
  if (kind == reader::browser::EntryKind::JpegFile) return show_jpeg_image(path);
  return show_bmp_image(path);
}

void invalidate_prefetch() {
  g_prefetch_valid = false;
  g_use_prefetch_frame = false;
  g_prefetch_text.clear();
}

/* 空闲时预读并预渲染下一页。只处理 1bpp 纯文本页；灰度抗锯齿、
 * EPUB 插图页和边界页都跳过。这样下一次 +1 翻页可直接提交正文 +
 * 复用帧，省掉 read_page + layout + 画字的时间。 */
void prefetch_next_reader_page() {
  if (!g_ui_ready || g_present_batch_depth > 0 ||
      g_ui.state() != reader::ui::State::Reader || !g_session.is_open()) {
    return;
  }
  if (reader::display::reader_gray_antialias()) return;

  if (g_session.explicit_markers()) {
    uint32_t image_index = 0;
    if (reader::epub::page_image_index(g_session.text(), image_index)) {
      invalidate_prefetch();
      return;
    }
  }

  const uint32_t next = g_session.page() + 1;
  if (next >= g_session.page_count()) {
    invalidate_prefetch();
    return;
  }
  if (g_prefetch_valid && g_prefetch_page == next) return;

  const uint32_t prefetch_start = pal_now_ms();
  std::string next_text;
  if (g_session.preview_page(next, next_text) != READER_OK) return;

  if (g_session.explicit_markers()) {
    uint32_t image_index = 0;
    if (reader::epub::page_image_index(next_text, image_index)) {
      invalidate_prefetch();
      return;
    }
  }

  reader::ui::Frame prefetch{g_prefetch_frame, EPD_WIDTH, EPD_HEIGHT, EPD_WIDTH / 8};
  reader::ui::clear(prefetch);
  if (reader::ui::render_reader_page(prefetch, g_session.path(), next_text, next,
                                     g_session.page_count(),
                                     g_session.explicit_markers()) != READER_OK) {
    invalidate_prefetch();
    return;
  }

  g_prefetch_text = std::move(next_text);
  g_prefetch_page = next;
  g_prefetch_valid = true;
  PAL_LOGI(TAG, "prefetched reader page %u/%u in %u ms", (unsigned)(next + 1),
           (unsigned)g_session.page_count(),
           (unsigned)(pal_now_ms() - prefetch_start));
}

/* EPD 局刷在 BUSY 等待期间回调：把预渲染塞进这段本来空闲的 500ms。 */
extern "C" void reader_prefetch_busy_hook() {
  prefetch_next_reader_page();
}

/* render_current() 期间挂上 UI 灰阶层。无论从哪条路径返回（正常上屏、
 * 图片页直接上屏、渲染失败、状态没有渲染器…）都必须在析构时清掉，否则
 * ui_renderer.cpp 里的全局指针会指向已经出作用域的栈对象。 */
struct UiGrayScope {
  explicit UiGrayScope(reader::ui::GrayFrame* target) {
    reader::ui::set_ui_gray_target(target);
  }
  ~UiGrayScope() { reader::ui::set_ui_gray_target(nullptr); }
  UiGrayScope(const UiGrayScope&) = delete;
  UiGrayScope& operator=(const UiGrayScope&) = delete;
};

/* 把当前状态渲染进帧缓冲，打印校验和。 */
void render_current(reader::ui::StateMachine& ui) {
  if (g_use_prefetch_frame) {
    g_use_prefetch_frame = false;
    if (ui.state() == reader::ui::State::Reader && !aa_buffers_ready()) {
      /* 预渲染帧只有 1bpp 图形层，没有配对的灰阶层：AA 开启时不能直接提交
       * （prefetch_next_reader_page() 在 AA 开启时本来就不预渲染，这里只是
       * 防御设置中途切换的情况），退回正常渲染。 */
      std::memcpy(g_frame, g_prefetch_frame, sizeof(g_frame));
      present_frame();
      prefetch_next_reader_page();
      return;
    }
    invalidate_prefetch();
  }
  const reader::ui::Frame frame = frame_view();

  /* UI 灰阶层：AA 开启时文字额外画一份 2bpp 灰阶，图形仍只进 1bpp 层。
   * 必须在 clear() 之前挂上 —— clear() 要同步清两层。 */
  reader::ui::GrayFrame ui_gray{g_ui_gray, EPD_WIDTH, EPD_HEIGHT,
                                 EPD_WIDTH / 4};
  const UiGrayScope gray_scope(aa_buffers_ready() ? &ui_gray : nullptr);

  reader::ui::clear(frame);

  reader_err_t result = READER_OK;

  switch (ui.state()) {
    case reader::ui::State::MainMenu:
      result = reader::ui::render_main_menu(frame, static_cast<int>(ui.menu_item()),
                                            reader::battery::label());
      break;

    case reader::ui::State::FileBrowser: {
      std::vector<std::string_view> names;
      const auto& entries = ui.browser().entries();
      names.reserve(entries.size());
      for (const auto& entry : entries) names.push_back(entry.name);
      result = reader::ui::render_file_browser(frame, names, static_cast<int>(ui.browser().first()));
      break;
    }

    case reader::ui::State::Reader:
      if (!g_session.is_open()) {
        /* 文件浏览里选中书后需要先打开；打不开就画错误页（长按返回列表）。 */
        if (!open_selected_book(ui)) {
          reader::ui::clear(frame, true);
          reader::ui::draw_text(frame, 24, 56, "CANNOT OPEN BOOK");
          if (!g_epub_error.empty()) {
            reader::ui::draw_text(frame, 24, 110, g_epub_error);
          }
          g_next_refresh = EPD_REFRESH_FAST;
          break;
        }
      }
      {
        /* EPUB 缓存里的插图页是一个只有标记行的页：整页交给灰度通路。 */
        uint32_t image_index = 0;
        if (g_session.explicit_markers() &&
            reader::epub::page_image_index(g_session.text(), image_index)) {
          if (show_epub_image_page(image_index,
                                   g_next_refresh == EPD_REFRESH_FAST)) {
            return;  /* 已经直接上屏 */
          }
          reader::ui::clear(frame, true);
          reader::ui::draw_text(frame, 24, 56, "CANNOT SHOW IMAGE");
          std::string label = "img_" + std::to_string(image_index);
          reader::ui::draw_text(frame, 24, 110, label);
          g_next_refresh = EPD_REFRESH_FAST;
          break;
        }
        g_epub_image_shown = 0xffffffffu;
      }
      /* 阅读页走 2bpp TextAA 路径。1bpp 字库没有灰度覆盖，直接走单色。 */
      if (reader::display::reader_gray_antialias() &&
          reader::font::body_font_is_gray4()) {
        if (ensure_gray_frame() == READER_OK) {
          const reader::ui::GrayFrame gray_frame{g_gray_frame, EPD_WIDTH, EPD_HEIGHT,
                                                 EPD_WIDTH / 4};
          result = reader::ui::render_reader_page_gray4(
              gray_frame, g_session.path(), g_session.text(),
              static_cast<int>(g_session.page()),
              static_cast<int>(g_session.page_count()),
              g_session.explicit_markers());
          if (result == READER_OK) {
            PAL_LOGI(TAG, "rendered reader (textaa) page %u/%u",
                     static_cast<unsigned>(g_session.page()),
                     static_cast<unsigned>(g_session.page_count()));
            present_gray(false);
            return;
          }
          PAL_LOGW(TAG, "textaa render failed: %s; using mono page",
                   reader_err_name(result));
        }
      }
      result = reader::ui::render_reader_page(frame, g_session.path(),
                                              g_session.text(),
                                              static_cast<int>(g_session.page()),
                                              static_cast<int>(g_session.page_count()),
                                              g_session.explicit_markers());
      break;

    case reader::ui::State::JumpMenu: {
      const auto& chapters = g_session.chapters();
      std::vector<std::string_view> titles;
      titles.reserve(chapters.size());
      for (const auto& chapter : chapters) titles.push_back(chapter.title);
      result = reader::ui::render_jump_menu(frame, titles, ui.jump_selected(), ui.jump_first());
      break;
    }

    case reader::ui::State::Settings:
      result = reader::ui::render_settings_menu(
          frame, ui.settings_selected(),
          reader::font::current_face(), reader::font::current_size(),
          reader::display::inverted(), reader::display::show_progress_bar(),
          reader::display::show_separator(), reader::display::reader_gray_antialias(),
          reader::display::image_gray16(), reader::display::image_floyd_dither(),
          reader::display::image_gamma());
      break;

    case reader::ui::State::About:
      result = reader::ui::render_about_screen(
          frame, "BK7258 " __DATE__, reader_sdcard_capacity_bytes(),
          reader_sdcard_free_bytes());
      break;

    case reader::ui::State::WiFiFileMgr: {
      reader::wifi::ServiceStatus status;
      reader::wifi::service_status(&status);
      result = reader::ui::render_wifi_file_mgr(
          frame, status.ssid, status.password, status.ip,
          status.client_connected, status.message);
      break;
    }

    case reader::ui::State::ImageViewer: {
      /* 上下翻图：在文件浏览条目里找下一张 BMP/JPEG 并移动选中项。 */
      const int nav = ui.take_image_nav_delta();
      if (nav != 0) {
        const auto& entries = ui.browser().entries();
        const int count = static_cast<int>(entries.size());
        const int current = static_cast<int>(ui.browser().selected());
        int next = -1;
        for (int step = 1; step <= count; ++step) {
          const int index = (current + nav * step + count) % count;
          if (is_image_entry(entries[static_cast<size_t>(index)].kind)) {
            next = index;
            break;
          }
        }
        if (next >= 0) {
          while (static_cast<int>(ui.browser().selected()) != next) {
            if (next > static_cast<int>(ui.browser().selected()))
              ui.browser().select_next();
            else
              ui.browser().select_previous();
          }
          ui.browser().ensure_selected_visible(reader::touch::list_rows());
          PAL_LOGI(TAG, "image viewer nav -> %s", ui.selected_file()->path.c_str());
        }
      }

      const reader::browser::Entry* entry = ui.selected_file();
      if (entry == nullptr || !is_image_entry(entry->kind)) {
        result = reader::ui::render_file_browser(frame, browser_names(ui),
                                                 static_cast<int>(ui.browser().first()));
        break;
      }
      if (g_image_path == entry->path) {
        /* 同一张图已经在屏上（例如单击确认没改变任何状态），不要重解码。 */
        return;
      }
      const reader_err_t image_result = show_image_file(entry->path, entry->kind);
      if (image_result == READER_OK) {
        g_image_path = entry->path;
        return;
      }
      /* 显示失败：把原因画进帧缓冲，走单色 FAST。用 name（UTF-8），
       * 不要用 path（FatFs 的 GBK 字节，界面字体按 UTF-8 渲染）。 */
      reader::ui::clear(frame, true);
      reader::ui::draw_text(frame, 24, 56, "CANNOT OPEN IMAGE");
      reader::ui::draw_text(frame, 24, 110, entry->name);
      g_next_refresh = EPD_REFRESH_FAST;
      break;
    }

    default:
      /* 没有渲染器的界面保持上一帧，不要刷成空白。 */
      PAL_LOGI(TAG, "state %s has no renderer yet", state_name(ui.state()));
      return;
  }

  if (result != READER_OK) {
    PAL_LOGE(TAG, "render failed: %s", reader_err_name(result));
    return;
  }

  /* 这里原来还打一行 frame checksum，等于每页把 48KB 再哈希一遍。
   * present_frame() 内部已经算过同样的值，热路径上没必要重复。 */
  PAL_LOGD(TAG, "rendered %s", state_name(ui.state()));

  present_frame();
  if (ui.state() == reader::ui::State::Reader) {
    prefetch_next_reader_page();
  }
}

/* 状态机消费完输入后，把"待执行的阅读动作"落实到 Session 上。 */
void apply_pending_actions(reader::ui::StateMachine& ui) {
  /* 翻页：状态机只记录 delta，真正的读页在这里做。 */
  const int delta = ui.take_reader_page_delta();
  if (delta != 0) {
    bool used_prefetch = false;
    if (delta == 1 && g_prefetch_valid &&
        g_prefetch_page == g_session.page() + 1 &&
        g_session.commit_preview(g_prefetch_page, std::move(g_prefetch_text))) {
      g_prefetch_valid = false;
      g_use_prefetch_frame = true;
      used_prefetch = true;
      PAL_LOGI(TAG, "page %u/%u (prefetched)", (unsigned)g_session.page(),
               (unsigned)g_session.page_count());
      g_session.maybe_save_progress(pal_now_ms());
      g_next_refresh = EPD_REFRESH_PARTIAL;
    } else if (g_session.turn(delta)) {
      PAL_LOGI(TAG, "page %u/%u", (unsigned)g_session.page(),
               (unsigned)g_session.page_count());
      g_session.maybe_save_progress(pal_now_ms());
      /* 翻页常走局刷；残影由用户显式触发 FAST 清理。 */
      g_next_refresh = EPD_REFRESH_PARTIAL;
    } else {
      PAL_LOGI(TAG, "page turn at boundary (delta=%d)", delta);
    }
    if (!used_prefetch) invalidate_prefetch();
  }

  /* 跳转菜单里选中的章节。状态机里存的是**章节下标**，不是页码：
   * 真正的页码要由 Session 从章节表里换算（chapters()[i].page）。
   * 以前这里直接 go_to_page(下标)，等于"点第 N 章跳到第 N 页"，只有
   * 第一章碰巧正确，所以章节跳转看起来完全不能用。 */
  const int target = ui.take_jump_target_chapter();
  if (target >= 0 && g_session.is_open()) {
    invalidate_prefetch();
    if (g_session.go_to_chapter(static_cast<size_t>(target)) == READER_OK) {
      PAL_LOGI(TAG, "jumped to chapter %d -> page %u/%u", target,
               (unsigned)g_session.page(), (unsigned)g_session.page_count());
      g_session.maybe_save_progress(pal_now_ms());
      g_next_refresh = EPD_REFRESH_PARTIAL;
    } else {
      PAL_LOGW(TAG, "cannot jump to chapter %d (chapters=%u)", target,
               (unsigned)g_session.chapters().size());
    }
  }

  /* 确认键单击：阅读界面里显式清残影。用一次 FAST 整屏波形重刷当前页，
   * 把局刷累积的残影压下去（即便这一页内容没有变化也会真的刷）。 */
  if (ui.take_reader_fast_refresh()) {
    PAL_LOGI(TAG, "reader cleanup refresh requested");
    g_next_refresh = EPD_REFRESH_FAST;
  }

  if (ui.take_settings_changed() || g_aa_buffers_reclaimed) {
    PAL_LOGI(TAG, "display/font settings changed");
    invalidate_prefetch();
    /* 「灰度抗锯齿」在 menu.cpp 里只翻了持久化开关；TextAA 平面和 UI 灰阶层
     * 的分配/释放在这里跟上。字体切换已经在 on_input() 里做完了，所以这里
     * 拿到的是最终状态。
     *
     * g_aa_buffers_reclaimed：reclaim_gray_buffers() 为了让大字体拿到连续块
     * 释放过 AA 缓冲（设置没变也要补回来），否则 AA 会在字体切换后静默失效。 */
    g_aa_buffers_reclaimed = false;
    if (!apply_aa_setting(reader::display::reader_gray_antialias())) {
      PAL_LOGE(TAG, "cannot apply AA setting; staying on mono path");
    }
  }
}

/* 上报一次输入事件并重绘。 */
void dispatch(reader::ui::StateMachine& ui, reader::input::Button button,
              reader::input::EventType type) {
  const reader::ui::State before = ui.state();
  const int item_before = static_cast<int>(ui.menu_item());

  ui.on_input(reader::input::Event{button, type});

  /* WiFi 传书：进入 WiFi 文件管理时启动 SoftAP + HTTP，离开时全部停掉。
   * 这两个调用都在 UI 任务里做；socket 收发由服务自己的任务处理。 */
  if (before != reader::ui::State::WiFiFileMgr &&
      ui.state() == reader::ui::State::WiFiFileMgr) {
    const reader_err_t wifi_result = reader::wifi::start_service();
    if (wifi_result != READER_OK) {
      PAL_LOGE(TAG, "wifi file service start failed: %s",
               reader_err_name(wifi_result));
    }
  } else if (before == reader::ui::State::WiFiFileMgr &&
             ui.state() != reader::ui::State::WiFiFileMgr) {
    reader::wifi::stop_service();
  }

  /* 离开阅读界面（且不是去跳转菜单）时保证进度落盘并释放文件。 */
  if (before == reader::ui::State::Reader && ui.state() != reader::ui::State::Reader &&
      ui.state() != reader::ui::State::JumpMenu) {
    g_session.close();
    /* 不再停留在图片页上：下次进入同一页要重新解码/上屏。 */
    g_epub_image_shown = 0xffffffffu;
  }

  /* 离开图片查看器后清掉记录：再次进入同一张图时要重新解码上屏。 */
  if (before == reader::ui::State::ImageViewer &&
      ui.state() != reader::ui::State::ImageViewer) {
    g_image_path.clear();
  }

  if (ui.state() != before || static_cast<int>(ui.menu_item()) != item_before) {
    PAL_LOGI(TAG, "state %s -> %s", state_name(before), state_name(ui.state()));
  }

  /* 换界面也走局刷：FAST 只留给上电首屏和阅读界面的显式清残影请求。 */
  if (ui.state() != before) {
    g_next_refresh = EPD_REFRESH_PARTIAL;
    invalidate_prefetch();
    /* 屏上已经不是插图页（跳转菜单/列表/设置…）：回到同一页要重新上屏。 */
    if (ui.state() != reader::ui::State::Reader) {
      g_epub_image_shown = 0xffffffffu;
    }
  }

  /* 面板电源由驱动自己管，这里不再按界面切换策略：TextAA 刷完保持上电，
   * 只有图片通路（epd_display_image_gray4 / epd_display_gray16）会先下电
   * 再复位。见 epd_driver.h 的 epd_power_down() 注释。 */
  apply_pending_actions(ui);
  render_current(ui);
}


// ───────────────────────────────────────────────────────────────
// 触摸 -> 界面动作
// ───────────────────────────────────────────────────────────────

/* 把硬件触摸点翻译成 reader::input::Event，交给状态机。
 * 只有"能复用现有按键语义"的地方才走这条路；需要坐标信息的
 * （点哪一行直接进）走 tap_* 系列函数。 */

void tap_main_menu(reader::ui::StateMachine& ui, int row) {
  if (row < 0 || row >= reader::touch::menu_rows()) return;
  /* 直接设定选中项，再发确认。
   *
   * 原来这里是循环发 Down 事件把选中项"拨"到目标行，每次 dispatch 都会
   * 走完整的 render_current（clear 整帧 + 重画所有行）。点第 5 行就要
   * 重绘 4 次，虽然 present_frame 被批处理压住不刷屏，但那 4 遍渲染纯属
   * 浪费 —— 实测一次 480x800 全屏重绘约 220ms。 */
  ui.set_menu_item(static_cast<reader::ui::MenuItem>(row));
  dispatch(ui, reader::input::Button::Confirm, reader::input::EventType::Release);
}

void tap_list_row(reader::ui::StateMachine& ui, int index) {
  if (index < 0) return;
  /* 文件浏览：直接设定选中项后确认。
   *
   * 原来用循环发 Down/Up 逐行拨动，点第 10 行要重绘 9 次（每次约 220ms），
   * 实测"点开第 10 行的书"端到端 2849ms，其中约 2 秒全耗在这 9 遍被丢弃
   * 的渲染上。现在一次到位，只渲染最终那一帧。 */
  ui.browser().set_selected(static_cast<size_t>(index));
  ui.browser().ensure_selected_visible(reader::touch::list_rows());
  dispatch(ui, reader::input::Button::Confirm, reader::input::EventType::Release);
}

void tap_chapter_row(reader::ui::StateMachine& ui, int index) {
  if (index < 0) return;
  ui.set_jump_selected(index);
  dispatch(ui, reader::input::Button::Confirm, reader::input::EventType::Release);
}

void tap_settings_row(reader::ui::StateMachine& ui, int row) {
  if (row < 0) return;
  /* 同 tap_main_menu / tap_list_row：直接设定，不逐项拨动。 */
  ui.set_settings_selected(row);
  dispatch(ui, reader::input::Button::Confirm, reader::input::EventType::Release);
}

/* 处理一个已识别的手势。返回是否消费了它。 */
bool handle_gesture(reader::ui::StateMachine& ui, const reader::touch::Gesture& gesture) {
  using reader::touch::GestureType;
  using reader::touch::SwipeDir;

  if (gesture.type == GestureType::Swipe) {
    if (ui.state() == reader::ui::State::ImageViewer &&
        gesture.swipe == SwipeDir::Right) {
      dispatch(ui, reader::input::Button::Confirm, reader::input::EventType::LongPress);
      return true;
    }
    if (ui.state() == reader::ui::State::Reader) {
      if (gesture.swipe == SwipeDir::Right) {
        dispatch(ui, reader::input::Button::Confirm,
                 reader::input::EventType::TouchExit);
      } else if ((gesture.swipe == SwipeDir::Up || gesture.swipe == SwipeDir::Down) &&
                 gesture.at.y < reader::touch::reader_top_bar_height()) {
        dispatch(ui, reader::input::Button::Confirm,
                 reader::input::EventType::TouchOpenJump);
      } else if (gesture.swipe == SwipeDir::Up || gesture.swipe == SwipeDir::Left) {
        dispatch(ui, reader::input::Button::Confirm,
                 reader::input::EventType::TouchPageNext);
      } else {
        dispatch(ui, reader::input::Button::Confirm,
                 reader::input::EventType::TouchPagePrevious);
      }
      return true;
    }
    if (ui.state() == reader::ui::State::JumpMenu &&
        (gesture.swipe == SwipeDir::Up || gesture.swipe == SwipeDir::Down)) {
      const int count = static_cast<int>(g_session.chapters().size());
      if (gesture.swipe == SwipeDir::Up) {
        ui.jump_page_next(CHAPTER_VISIBLE_ROWS, count);
      } else {
        ui.jump_page_previous(CHAPTER_VISIBLE_ROWS, count);
      }
      render_current(ui);
      return true;
    }
    if (ui.state() == reader::ui::State::FileBrowser &&
        (gesture.swipe == SwipeDir::Up || gesture.swipe == SwipeDir::Down)) {
      const size_t rows = static_cast<size_t>(reader::touch::list_rows());
      if (gesture.swipe == SwipeDir::Up) {
        ui.browser().page_next(rows);
      } else {
        ui.browser().page_previous(rows);
      }
      render_current(ui);
      return true;
    }
    if (ui.state() == reader::ui::State::ImageViewer) {
      dispatch(ui, (gesture.swipe == SwipeDir::Up || gesture.swipe == SwipeDir::Left)
                       ? reader::input::Button::Down : reader::input::Button::Up,
               reader::input::EventType::Release);
      return true;
    }
    return false;
  }

  const int x = gesture.at.x;
  const int y = gesture.at.y;

  if (gesture.type == GestureType::LongPress) {
    dispatch(ui, reader::input::Button::Confirm, reader::input::EventType::LongPress);
    return true;
  }

  if (gesture.type == GestureType::DoubleTap) {
    dispatch(ui, reader::input::Button::Confirm, reader::input::EventType::DoubleClick);
    return true;
  }

  if (gesture.type != GestureType::Tap) return false;

  if (ui.state() == reader::ui::State::ImageViewer &&
      x < 120 && y < reader::touch::top_bar_height()) {
    dispatch(ui, reader::input::Button::Confirm, reader::input::EventType::LongPress);
    return true;
  }
  if (ui.state() != reader::ui::State::MainMenu &&
      ui.state() != reader::ui::State::Reader &&
      x >= TOUCH_BACK_BUTTON_X &&
      x < TOUCH_BACK_BUTTON_X + TOUCH_BACK_BUTTON_W &&
      y >= TOUCH_BACK_BUTTON_Y &&
      y < TOUCH_BACK_BUTTON_Y + TOUCH_BACK_BUTTON_H) {
    dispatch(ui, reader::input::Button::Confirm, reader::input::EventType::LongPress);
    return true;
  }

  switch (ui.state()) {
    case reader::ui::State::MainMenu:
      tap_main_menu(ui, reader::touch::menu_row_at_y(y));
      return true;

    case reader::ui::State::FileBrowser: {
      if (y < reader::touch::submenu_header_height()) return true;
      const int count = static_cast<int>(ui.browser().entries().size());
      const int rows = reader::touch::list_rows();
      const int first = std::max(
          0, std::min(static_cast<int>(ui.browser().first()),
                      std::max(0, count - rows)));
      tap_list_row(ui, reader::touch::list_row_at_y(y, first, count));
      return true;
    }
    case reader::ui::State::Reader:
      dispatch(ui, reader::input::Button::Confirm,
               x < EPD_WIDTH / 2
                   ? reader::input::EventType::TouchPagePrevious
                   : reader::input::EventType::TouchPageNext);
      return true;

    case reader::ui::State::JumpMenu: {
      if (y < reader::touch::submenu_header_height()) return true;
      const int count = static_cast<int>(g_session.chapters().size());
      tap_chapter_row(ui, reader::touch::chapter_row_at_y(y, ui.jump_first(), count));
      return true;
    }

    case reader::ui::State::Settings: {
      const int row = reader::touch::settings_row_at_y(y);
      if (row >= 0 && row < 8) tap_settings_row(ui, row);
      return true;
    }

    default:
      return true;
  }
}

/* 触摸输入任务：轮询驱动 -> 手势识别 -> 界面动作。 */
reader::touch::Recognizer g_recognizer;

void touch_task(void* arg) {
  (void)arg;

  for (;;) {
    bool down = false;
    reader::touch::Point point;
    uint32_t ms = 0;

    while (reader::touch::driver_poll(&down, &point, &ms)) {
      if (down) {
        if (!g_recognizer.pressed()) {
          g_recognizer.on_down(point, ms);
        } else {
          g_recognizer.on_move(point, ms);
        }
      } else {
        g_recognizer.on_up(point, ms);
      }
    }

    /* 按住不动时面板不再上报，需要靠 tick 触达长按阈值 */
    g_recognizer.tick(pal_now_ms());

    reader::touch::Gesture gesture = g_recognizer.poll();
    while (gesture.type != reader::touch::GestureType::None) {
      /* 端到端计时的起点：手势自带的 event_ms（手指抬起/按下那一刻）。
       *
       * 不能用"本轮 driver_poll 读到的最后一个时间戳"：Tap 要等双击窗口
       * （300ms）过去才由 tick() 补发，那一轮循环通常已经没有新的触摸事件
       * 了，读到的是 0，计时直接失效 —— 这正是之前"打开书时没有触摸日志"
       * 的原因。 */
      begin_input_timing(gesture_name(gesture.type), gesture.event_ms);
      handle_gesture(g_ui, gesture);
      gesture = g_recognizer.poll();
    }

    /* WiFi 传书页的连接/上传状态由网络任务更新；只在真正变化时重绘。
     * 放在触摸任务里是为了和 dispatch/render_current 串行，避免两路
     * 并发操作 g_ui 和 EPD。 */
    if (g_ui_ready && g_ui.state() == reader::ui::State::WiFiFileMgr &&
        reader::wifi::poll_ui()) {
      render_current(g_ui);
    }

    /* 电池采样任务只置标志，真正的重绘在这里做 —— 理由与上面 WiFi 相同：
     * render_current() 必须只在触摸任务里发生，否则两路同时写帧缓冲
     * 和 EPD 会互相踩。只在主菜单重绘（电压显示在那里）。 */
    if (g_ui_ready && reader::battery::take_redraw_request() &&
        g_ui.state() == reader::ui::State::MainMenu) {
      render_current(g_ui);
    }

    pal_delay_ms(10);
  }
}
// ───────────────────────────────────────────────────────────────
// C 桥接层：给 cli（纯 C）驱动 C++ 状态机用
// ───────────────────────────────────────────────────────────────
extern "C" void reader_ui_inject(reader_ui_action_t action) {
  if (!g_ui_ready) {
    PAL_LOGW(TAG, "input ignored: UI not started yet");
    return;
  }

  switch (action) {
    case READER_UI_UP:
      dispatch(g_ui, reader::input::Button::Up, reader::input::EventType::Release);
      break;
    case READER_UI_DOWN:
      dispatch(g_ui, reader::input::Button::Down, reader::input::EventType::Release);
      break;
    case READER_UI_OK:
      dispatch(g_ui, reader::input::Button::Confirm, reader::input::EventType::Release);
      break;
    case READER_UI_BACK:
      dispatch(g_ui, reader::input::Button::Confirm, reader::input::EventType::LongPress);
      break;
    case READER_UI_DOUBLE:
      dispatch(g_ui, reader::input::Button::Confirm, reader::input::EventType::DoubleClick);
      break;
  }
}

extern "C" void reader_ui_dump_state(void) {
  uint16_t bat_mv = 0;
  const bool has_bat = reader::battery::last_mv(&bat_mv);
  PAL_LOGI(TAG, "state=%s menu_item=%d browser_entries=%d selected=%d bat=%umV%s",
           state_name(g_ui.state()),
           static_cast<int>(g_ui.menu_item()),
           static_cast<int>(g_ui.browser().entries().size()),
           static_cast<int>(g_ui.browser().selected()),
           static_cast<unsigned>(bat_mv), has_bat ? "" : " (invalid)");
}

extern "C" void reader_ui_rescan(void) {
  if (!g_ui_ready) {
    PAL_LOGW(TAG, "rescan ignored: UI not started yet");
    return;
  }
  const reader_err_t result = g_ui.browser().refresh();
  PAL_LOGI(TAG, "rescan: %s (%d entries)", reader_err_name(result),
           static_cast<int>(g_ui.browser().entries().size()));
  render_current(g_ui);
}

/* 「灰度抗锯齿」开关（给 reader_cli.c / reader_ipc.c 的 C 接口）。
 * 开启时分配 TextAA 的 13 个平面（624 KB）+ UI 灰阶层（96 KB），分配失败
 * 就保持关闭并返回 -1，不影响单色阅读路径。 */
extern "C" int reader_app_aa(void) {
  return reader::display::reader_gray_antialias() ? 1 : 0;
}

extern "C" int reader_app_set_aa(int enabled) {
  return apply_aa_setting(enabled != 0) ? 0 : -1;
}

/* ── 电池现场标定（给 C 侧 CLI / IPC 用）────────────────────────────
 *
 * 用法：先用万用表量电池实际电压，再把这个数告诉固件。
 *   reader batcal 4120     -> 当前实际 4.12V，由固件反算增益
 *   reader batcal reset    -> 恢复默认 1/2 分压、无偏移
 *
 * 只做一个数据点时无法区分增益误差与偏移误差，所以按比例修正
 * （见 battery.cpp 的 calibrate_to）。 */
extern "C" int reader_app_battery_calibrate(int actual_mv) {
  return reader::battery::calibrate_to(static_cast<uint16_t>(actual_mv)) == READER_OK
             ? 0 : -1;
}

extern "C" int reader_app_battery_reset_calibration(void) {
  return reader::battery::reset_calibration() == READER_OK ? 0 : -1;
}

/* 打印当前电压与标定值，供 `reader bat` 使用。 */
extern "C" void reader_app_battery_report(void) {
  int32_t scale = 0;
  int32_t offset = 0;
  uint16_t mv = 0;

  reader::battery::get_calibration(&scale, &offset);
  const bool valid = reader::battery::last_mv(&mv);

  PAL_LOGI(TAG, "battery: %s (%umV), scale=%d/1000 offset=%dmV",
           valid ? reader::battery::label().data() : "--",
           static_cast<unsigned>(mv), static_cast<int>(scale),
           static_cast<int>(offset));
}

}  // namespace

extern "C" int reader_app_start(void) {
  PAL_LOGI(TAG, "starting READER core");

  /* JPEG 解码固定到 core0，工作区进 .dtcm_cpu0；失败时 render_image_file
   * 自动退回 SRAM 解码，不阻塞应用启动。 */
  if (reader::epub::image_worker_init() != READER_OK) {
    PAL_LOGW(TAG, "jpeg worker unavailable; using SRAM decode");
  }

  /* 墨水屏优先：它是唯一的输出设备，起不来后面全白搭。 */
  if (epd_init() == 0) {
    epd_set_partial_busy_hook(reader_prefetch_busy_hook);
    PAL_LOGI(TAG, "EPD ready");
  } else {
    PAL_LOGE(TAG, "EPD init failed; check board_pins.h pins and SPI1 wiring");
  }

  if (reader::font::init() != READER_OK) {
    PAL_LOGE(TAG, "font system init failed");
    return -1;
  }
  if (reader::display::init() != READER_OK) {
    PAL_LOGE(TAG, "display settings init failed");
    return -1;
  }

  /* 字体轮换按 bpp 分组：AA 关 → 只用 1bpp 字库，开 → 只用 2bpp。
   * 在扫描/恢复字体之前设定，discover_sd_fonts() 才能挑对变体。
   *
   * 钩子必须在分配 AA 缓冲**之前**挂上：set_required_bpp() 加载字体时会先
   * 调 release_reader_working_set() 把 TextAA 平面和 UI 灰阶层释放掉（给大
   * 字体腾出连续块），所以 AA 缓冲要在字体确定之后再分配。 */
  reader::font::set_font_switch_prepare_hook(release_reader_working_set);
  /* 字库分配失败时的兜底回收：灰度帧 + UI 灰阶层 + TextAA 平面都是纯派生
   * 状态，能量建；阅读会话和索引不能动。 */
  reader::font::set_psram_reclaim_hook(reclaim_gray_buffers);

  reader::font::set_required_bpp(reader::display::reader_gray_antialias() ? 2 : 1);

  /* 「灰度抗锯齿」= TextAA：按保存的设置分配 TextAA 平面（624 KB）+
   * UI 灰阶层（96 KB）。放在字体之后 —— 上面的钩子可能已经把它们释放过。
   * 分配失败时 apply_aa_setting() 会把设置改回关闭并落盘。 */
  g_aa_buffers_reclaimed = false;
  apply_aa_setting(reader::display::reader_gray_antialias());

  if (reader_sdcard_mount() != 0) {
    PAL_LOGW(TAG, "SD not mounted; browser will be empty");
  } else {
    /* 字体选择持久化：font::init() 早于 SD 挂载，只能先把上次选中的
     * 文件名读出来；真正加载字体文件必须等卡挂载完成。放在这里，
     * 主菜单 / 设置页立刻就能显示并使用上次选择的字体。 */
    const reader_err_t font_result = reader::font::discover_sd_fonts();
    if (font_result != READER_OK && font_result != READER_ERR_NOT_FOUND) {
      PAL_LOGW(TAG, "cannot load saved SD font: %s", reader_err_name(font_result));
    }
    PAL_LOGI(TAG, "SD font restored: %s", reader::font::current_font_name());
  }
  if (g_ui.start() != READER_OK) {
    PAL_LOGE(TAG, "state machine start failed");
    return -1;
  }

  /* 电池：init() 只做引脚映射与 KV 读取，首屏渲染前同步采一次，
   * 这样主菜单第一次画出来就有电压（一次性几十 ms）。之后交给
   * 后台任务每 30s 采一次。失败不影响其它功能，UI 显示 "--"。 */
  if (reader::battery::init() == READER_OK) {
    if (reader::battery::sample_now() != READER_OK) {
      PAL_LOGW(TAG, "first battery sample failed; UI will show --");
    }
    if (reader::battery::start_task() != READER_OK) {
      PAL_LOGW(TAG, "cannot start battery sampling task");
    }
  } else {
    PAL_LOGW(TAG, "battery module unavailable");
  }

  PAL_LOGI(TAG, "font=%s", reader::font::current_font_name());

  /* 触摸是唯一输入方式；驱动起不来时保持 CLI 调试入口可用。
   *
   * 这里先跑一次裸 I2C 自检：bk_tp_driver_init() 失败时只打一行
   * "no tp sensor found!"，无法区分「引脚没配好」「I2C 没通」「IC 型号不对」。
   * 自检自己起 I2C，读完立刻 deinit，把总线干净地交回给 SDK 驱动。
   *
   * 自检刻意**不复位面板**：SDK 驱动初始化时会复位一次（RST 低 50ms → 高 →
   * 100ms + 300ms），再复位一遍等于白等 350ms。只有驱动初始化失败时，才回头
   * 跑完整诊断（含复位）—— 那时"IC 在不在总线上"才是真问题。 */
  reader_touch_probe();
  if (reader::touch::driver_init(EPD_WIDTH, EPD_HEIGHT) == READER_OK) {
    PAL_LOGI(TAG, "touch input active (panel %s)", reader::touch::driver_panel_name());
    if (reader_task_create(touch_task, "reader_touch", 4096, nullptr, 5) != 0) {
      PAL_LOGE(TAG, "cannot start touch task");
    }
  } else {
    PAL_LOGW(TAG, "touch unavailable; falling back to `reader` CLI");
    reader_touch_probe_full();
  }

  render_current(g_ui);

  /* 首屏（FAST）刷完之后再放开输入，触摸/IPC 命令才能安全操作 g_ui。 */
  g_ui_ready = true;

  return 0;
}

