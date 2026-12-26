// READER 应用核心：SD、阅读会话、触摸导航与墨水屏上屏。
#include "app.h"

#include <algorithm>
#include <atomic>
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
#include "page_preview.h"
#include "touch/gesture_queue.h"
#include "reader_font.h"
#include "reader_progress.h"
#include "reader_sdcard.h"
#include "reader_ui_bridge.h"
#include "ui_renderer.h"
#include "shelf.h"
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
reader::reading::PagePreview g_preview;
reader::touch::GestureQueue g_gestures;
uint32_t g_preview_hash = 0;
uint32_t g_preview_ms = 0;

/* 阅读页灰度帧：480x800 / 4 = 96000 字节（2bpp，0=黑 3=白），
 * 懒分配到 PSRAM。字体加载失败时由回收钩子释放，之后按需重建。 */
uint8_t* g_gray_frame = nullptr;

/* UI 文字灰阶叠加层：480x800 / 4 = 96000 字节（2bpp）。
 *
 * UI 图形（圆角框/分隔线/图标/进度点）是纯黑白，留在 1bpp 的 g_frame 里；
 * 文字的灰阶信息单独画到这里。上屏时两层合成 TextAA 输入：
 *   base = g_frame（1bpp，含图形 + 阈值化文字）
 *   gray = 本层（文字的完整灰阶）
 * TextAA 现在是唯一显示刷新路径，始终分配。 */
uint8_t* g_ui_gray = nullptr;

/* 图片查看器当前显示的文件，避免每次按键都重解码同一张图。 */
std::string g_image_path;

/* 两种 TextAA 画面的“已上屏”记录：UI 双平面画面（g_frame + g_ui_gray）与
 * 阅读页 2bpp 画面（g_gray_frame）。切换到另一种画面时另一套记录作废，
 * 否则内容没变会被误判成可以跳过刷新。 */
bool g_gray_presented = false;
uint32_t g_gray_presented_hash = 0;
bool g_presented = false;
uint32_t g_presented_hash = 0;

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

/* TextAA 是唯一刷新路径。确保 4 个 TextAA 平面（192 KB）与 UI 灰阶层
 * （96 KB）已分配；字体加载/切换时的 reclaim_gray_buffers() 可能释放过。 */
bool ensure_textaa_active() {
  const bool was_inactive = (g_ui_gray == nullptr);
  if (epd_textaa_enable(true) != 0) {
    PAL_LOGE(TAG, "cannot allocate TextAA planes");
    return false;
  }
  if (ensure_ui_gray() != READER_OK) {
    PAL_LOGE(TAG, "cannot allocate UI gray layer");
    epd_textaa_enable(false);
    return false;
  }
  if (was_inactive) {
    g_presented = false;
    g_gray_presented = false;
    g_gray_presented_hash = 0;
  }
  return true;
}

uint8_t* g_frame16 = nullptr;
uint32_t g_epub_image_shown = 0xffffffffu;

/* 字体分配重试前回收可重建的缓冲。保留打开的文件和分页索引。 */
void reclaim_gray_buffers() {
  g_preview.reset();
  reader::progress::release_cache();
  if (g_frame16) {
    pal_psram_free(g_frame16);
    g_frame16 = nullptr;
    g_epub_image_shown = 0xffffffffu;
    g_image_path.clear();
  }
  release_gray_frame();
  release_ui_gray();
  epd_textaa_enable(false);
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
std::atomic<bool> g_ui_ready{false};
reader_mutex_t g_ui_lock = nullptr;

// CLI/IPC and the UI loop share mutable application state. The gesture
// producer never takes this lock, even when the panel or SD card is busy.
struct UiLock {
  bool locked = reader_mutex_lock(g_ui_lock);
  ~UiLock() { if (locked) reader_mutex_unlock(g_ui_lock); }
};

/* UI 的 1bpp 图形/阈值层：480x800 / 8 = 48000 字节。TextAA UI 上屏时与
 * g_ui_gray 合成两个输入平面；普通阅读页不再使用它。 */
uint8_t g_frame[EPD_BUFFER_SIZE];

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
  if (g_ui_gray) {
    for (size_t i = 0; i < EPD_GRAY_BYTES; ++i) {
      hash ^= g_ui_gray[i];
      hash *= 16777619u;
    }
  }
  return hash;
}

/* UI 每次只提交一次 TextAA。FAST 表示即使内容相同也强制重绘，
 * 首页壁纸在资源生成时已转成黑白网点，不需要额外擦屏。 */
epd_refresh_mode_t g_next_refresh = EPD_REFRESH_FAST;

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
  if (!epd_is_ready()) return;

  const uint32_t hash = frame_checksum();
  epd_refresh_mode_t mode = g_next_refresh;
  g_next_refresh = EPD_REFRESH_PARTIAL;  /* 后续界面小改动默认走局部刷新 */

  if (g_presented && hash == g_presented_hash && mode == EPD_REFRESH_PARTIAL) {
    PAL_LOGI(TAG, "frame unchanged; skipping EPD refresh");
    end_input_timing();   /* 没有实际刷屏，但这次输入到此结束 */
    return;
  }

  if (g_ui_gray == nullptr) {
    PAL_LOGE(TAG, "UI gray layer missing; cannot refresh");
    end_input_timing();
    return;
  }
  /* UI 文字固定走 TextAA：1bpp 图形层 + 2bpp 文字灰阶层合成。 */
  const int ret =
      epd_display_textaa_dual(g_frame, g_ui_gray, reader::display::inverted());
  if (ret != 0) {
    g_presented = false;
    g_gray_presented = false;
    PAL_LOGE(TAG, "epd_display_textaa_dual failed: %d (mode=%d)", ret,
             static_cast<int>(mode));
    end_input_timing();
    return;
  }

  g_presented = true;
  g_presented_hash = hash;
  g_gray_presented = false;  /* 灰度帧已不在屏上 */
  end_input_timing();
}

/* 阅读页上屏：TextAA 是唯一的文字刷新路径（1bpp 单色回退已删除）。 */
void prepare_next_page();

void present_gray(bool image, bool prepared = false) {
  if (!epd_is_ready() || g_gray_frame == nullptr) return;

  g_next_refresh = EPD_REFRESH_PARTIAL;

  const uint32_t hash = prepared ? g_preview_hash : gray_frame_checksum();
  if (g_gray_presented && hash == g_gray_presented_hash) {
    PAL_LOGI(TAG, "gray frame unchanged; skipping EPD refresh");
    end_input_timing();
    return;
  }

  const int ret = image ? epd_display_textaa(g_gray_frame)
                        : epd_display_textaa_page(g_gray_frame, prepared ? g_ui_gray : nullptr,
                                                  prepare_next_page);
  if (ret != 0) {
    g_preview.reset();
    g_gray_presented = g_presented = false;
    PAL_LOGE(TAG, "text aa refresh failed: %d", ret);
    end_input_timing();
    return;
  }
  g_gray_presented = true;
  g_gray_presented_hash = hash;
  g_presented = false;  /* UI 双平面画面已不在屏上 */
  end_input_timing();
}

/* ── EPUB 缓存 / 插图 ─────────────────────────────────────────
 *
 * 打开 .epub 时把正文和插图解到 SD 的 .reader_cache 里，之后按普通文本
 * 阅读；插图页按“小说插图”设置走 4/16 级灰度帧，直接
 * epd_display_image_gray4() / epd_display_gray16()。
 * 字体切换或内存不足时可回收 frame16，下一次按需重新解码。 */
std::string g_epub_path;
reader::epub::CachePaths g_epub_cache;
reader::epub::CacheMeta g_epub_meta;
bool g_epub_meta_valid = false;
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
  const int levels = reader::display::epub_image_gray16() ? 16 : 4;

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
      reader::display::image_floyd_dither(), reader::display::image_gamma(),
      reader::display::epub_image_fit());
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
  g_presented = false;      /* UI 双平面画面已不在屏上 */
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

// Keep the exact rows shown on-screen for touch dispatch. Never re-open files
// or read KV on the 30-second voltage update.
std::vector<reader::shelf::Item> g_home_books;
std::string g_home_notice;
std::string g_book_title;
bool g_home_dirty = true;

// Called once after both planes have been sent and BUSY is high. No EPD
// calls here. Only the UI task touches the open file and both scratch frames.
void prepare_next_page() {
  const uint32_t start = pal_now_ms();
  if (g_preview.prepare(g_session, g_book_title, g_gray_frame, g_ui_gray)) {
    g_preview_hash = gray_frame_checksum();
    g_preview_ms = pal_now_ms() - start;
  }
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
  if (!ensure_textaa_active()) return;
  const reader::ui::Frame frame = frame_view();
  /* 提示页文字也画在 UI 灰阶层上。本函数在 render_current() 的
   * UiGrayScope 作用域里调用，绘制完恢复外层指针。 */
  reader::ui::GrayFrame ui_gray{g_ui_gray, EPD_WIDTH, EPD_HEIGHT, EPD_WIDTH / 4};
  reader::ui::GrayFrame* const previous = reader::ui::ui_gray_target();
  reader::ui::set_ui_gray_target(g_ui_gray != nullptr ? &ui_gray : nullptr);
  reader::ui::render_indexing_dialog(frame);
  reader::ui::set_ui_gray_target(previous);

  g_next_refresh = EPD_REFRESH_FAST;
  // Keep input->screen anchored to the book page, not the intermediate dialog.
  const uint32_t input_ms = g_input_ms;
  g_input_ms = 0;
  present_frame();
  g_input_ms = input_ms;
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

  // Only the code that actually starts rebuilding should show the dialog.
  const uint32_t started = pal_now_ms();
  reader::text::OpenOptions options;
  options.before_index_rebuild = show_busy_dialog;
  g_epub_meta_valid = false;
  g_epub_meta = {};
  g_epub_image_shown = 0xffffffffu;

  if (is_epub) {
    reader::epub::CacheInfo info;
    std::string detail;
    const reader::epub::Status cache_status =
        reader::epub::ensure_cache(entry->path.c_str(), info, detail, show_busy_dialog, &g_epub_meta);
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
    g_epub_meta_valid = info.fresh;
    if (load_epub_meta() && !g_epub_meta.images.empty()) {
      uint8_t kind = 0;
      const auto cover = epub_image_path(0, kind);
      reader::shelf::cache_cover(info.paths.dir, cover, kind);
    }

    options.explicit_markers = true;
    // Extraction already displayed the dialog on a cold open.
    if (!info.fresh) options.before_index_rebuild = nullptr;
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
    const reader_err_t result = g_session.open(entry->path, options);
    if (result != READER_OK) {
      g_epub_error = reader_err_name(result);
      PAL_LOGE(TAG, "open failed: %s", g_epub_error.c_str());
      return false;
    }
  }

  g_book_title = reader::shelf::describe(*entry).title;
  PAL_LOGI(TAG, "open=%ums %u pages, %u chapters", (unsigned)(pal_now_ms() - started),
           (unsigned)g_session.page_count(),
           (unsigned)g_session.chapters().size());
  return true;
}

/* 解码并显示一张 BMP（1/2/24-bit）。
 *
 * 1-bit  -> 转为 frame16（0/15），与 JPEG 一样走图片灰度波形。
 * 2-bit  -> 原生 2bpp 灰度帧，走 TextAA 灰度波形。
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
    err = ensure_frame16();
    const int levels = reader::display::image_gray16() ? 16 : 4;
    if (err == READER_OK) {
      err = reader::bmp::render_1bit(data, file_size, info, g_frame16,
                                     EPD_WIDTH, EPD_HEIGHT,
                                     reader::display::image_fit());
    }
    if (err == READER_OK) {
      const int ret = display_gray_frame(g_frame16, levels);
      err = (ret == 0) ? READER_OK : READER_FAIL;
    }
    g_presented = false;
    g_gray_presented = false;
  } else if (info.bpp == 2) {
    err = ensure_gray_frame();
    if (err == READER_OK) {
      err = reader::bmp::render_2bit(data, file_size, info, g_gray_frame,
                                     EPD_WIDTH, EPD_HEIGHT,
                                     reader::display::image_fit());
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
        reader::display::image_floyd_dither(), reader::display::image_gamma(),
        reader::display::image_fit());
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
      reader::display::image_gamma(), reader::display::image_fit());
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
void render_current(reader::ui::StateMachine& ui, bool prepared = false) {
  // Any other render can overwrite the preview pixels or the borrowed overlay.
  if (!prepared) g_preview.reset();
  /* TextAA 是唯一刷新路径；字体加载/切换后这里负责补回被回收的缓冲。 */
  if (!ensure_textaa_active()) return;
  const reader::ui::Frame frame = frame_view();

  /* UI 的图文都写入 TextAA 灰阶层，并同步保留单色帧。 */
  reader::ui::GrayFrame ui_gray{g_ui_gray, EPD_WIDTH, EPD_HEIGHT,
                                 EPD_WIDTH / 4};
  const UiGrayScope gray_scope(&ui_gray);

  reader_err_t result = READER_OK;

  switch (ui.state()) {
    case reader::ui::State::MainMenu: {
      if (g_home_dirty) {
        g_home_books = reader::shelf::recent_books();
        if (!reader_sdcard_is_mounted()) g_home_notice = "未检测到 SD 卡";
        g_home_dirty = false;
      }
      uint16_t mv = 0;
      reader::battery::last_mv(&mv);
      result = reader::ui::render_main_menu(frame, g_home_books, reader::battery::label(),
                                            mv, g_home_notice);
      break;
    }
    case reader::ui::State::FileBrowser:
      result = reader::ui::render_file_browser(frame, ui.browser());
      break;

    case reader::ui::State::Reader:
      if (!g_session.is_open()) {
        /* 文件浏览里选中书后需要先打开；打不开就画错误页（长按返回列表）。 */
        const bool opened = open_selected_book(ui);
        // Loading or restoring a large SD font may have reclaimed the UI layer.
        if (!ensure_textaa_active()) return;
        ui_gray.pixels = g_ui_gray;
        if (!opened) {
          reader::ui::clear(frame, true);
          reader::ui::draw_text(frame, 24, 56, "无法打开书籍");
          reader::ui::draw_text(frame, 24, 654, "向右滑动返回书架");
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
          reader::ui::draw_text(frame, 24, 56, "无法显示插图");
          std::string label = "img_" + std::to_string(image_index);
          reader::ui::draw_text(frame, 24, 110, label);
          g_next_refresh = EPD_REFRESH_FAST;
          break;
        }
        g_epub_image_shown = 0xffffffffu;
      }
      /* 阅读页固定走 2bpp TextAA 灰阶渲染。内置 1bpp 保底字库也在这条
       * 路径里按 0/3 两级画进灰度帧，不再回退到 1bpp 阅读页。 */
      {
        const reader_err_t frame_ready = ensure_gray_frame();
        if (frame_ready != READER_OK) {
          result = frame_ready;
          break;
        }
        const uint32_t draw_started = pal_now_ms();
        if (!prepared) {
          result = reader::reading::draw_page(g_session, g_book_title, g_session.page(),
                                              g_session.text(), g_gray_frame);
          if (result != READER_OK) {
            PAL_LOGE(TAG, "textaa render failed: %s", reader_err_name(result));
            break;
          }
        }
        const uint32_t draw_ms = pal_now_ms() - draw_started;
        g_preview_ms = 0;
        present_gray(false, prepared);
        PAL_LOGI(TAG, "reader page %u/%u hit=%d draw=%ums next=%ums",
                 static_cast<unsigned>(g_session.page()),
                 static_cast<unsigned>(g_session.page_count()), (int)prepared,
                 (unsigned)draw_ms, (unsigned)g_preview_ms);
        return;
      }

    case reader::ui::State::JumpMenu:
      result = reader::ui::render_jump_menu(frame, g_session.chapters(),
          g_session.current_chapter(), ui.jump_first(), g_book_title);
      break;

    case reader::ui::State::Settings:
      result = reader::ui::render_settings_menu(frame, ui.settings_category());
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
          status.client_connected, status.message, status.active);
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
        result = reader::ui::render_file_browser(frame, ui.browser());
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
      /* 显示失败：把原因画进 UI 帧缓冲，走 TextAA。用 name（UTF-8），
       * 不要用 path（FatFs 的 GBK 字节，界面字体按 UTF-8 渲染）。 */
      reader::ui::clear(frame, true);
      reader::ui::draw_text(frame, 24, 56, "无法打开图片");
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
}

/* 状态机消费完输入后，把"待执行的阅读动作"落实到 Session 上。 */
bool apply_pending_actions(reader::ui::StateMachine& ui, int combined_delta) {
  bool prepared = false;
  /* 翻页：状态机只记录 delta，真正的读页在这里做。 */
  const int step = ui.take_reader_page_delta();
  const int delta = step && combined_delta ? combined_delta : step;
  if (delta != 0) {
    const uint32_t read_started = pal_now_ms();
    prepared = delta == 1 && g_preview.take(g_session);
    if (prepared || g_session.turn(delta)) {
      PAL_LOGI(TAG, "page %u/%u read=%ums", (unsigned)g_session.page(),
               (unsigned)g_session.page_count(), (unsigned)(pal_now_ms() - read_started));
      g_session.maybe_save_progress(pal_now_ms());
      g_next_refresh = EPD_REFRESH_PARTIAL;
    } else {
      PAL_LOGI(TAG, "page turn at boundary (delta=%d)", delta);
    }
  }

  /* 跳转菜单里选中的章节。状态机里存的是**章节下标**，不是页码：
   * 真正的页码要由 Session 从章节表里换算（chapters()[i].page）。
   * 以前这里直接 go_to_page(下标)，等于"点第 N 章跳到第 N 页"，只有
   * 第一章碰巧正确，所以章节跳转看起来完全不能用。 */
  const int target = ui.take_jump_target_chapter();
  if (target >= 0 && g_session.is_open()) {
    prepared = false;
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
    prepared = false;
    PAL_LOGI(TAG, "reader cleanup refresh requested");
    g_next_refresh = EPD_REFRESH_FAST;
  }
  return prepared;
}

/* 上报一次输入事件并重绘。 */
void dispatch(reader::ui::StateMachine& ui, reader::input::Button button,
              reader::input::EventType type, int combined_delta = 0) {
  const reader::ui::State before = ui.state();
  const int item_before = static_cast<int>(ui.menu_item());
  const int category_before = ui.settings_category();

  // Finish pending file operations before the shelf reads the SD directory.
  if (before == reader::ui::State::WiFiFileMgr && type == reader::input::EventType::TouchShelf)
    reader::wifi::stop_service();
  ui.on_input(reader::input::Event{button, type});
  if (before == reader::ui::State::Reader && ui.state() == reader::ui::State::JumpMenu) {
    const int current = std::max(g_session.current_chapter(), 0);
    ui.set_jump_selected(current);
    ui.set_jump_first(current / CHAPTER_VISIBLE_ROWS * CHAPTER_VISIBLE_ROWS);
  }
  if (ui.state() != before || type == reader::input::EventType::TouchHome) {
    g_home_dirty = true;
    g_home_notice.clear();
    if (before == reader::ui::State::MainMenu) g_home_books.clear();
  }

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
             ui.state() != reader::ui::State::WiFiFileMgr &&
             type != reader::input::EventType::TouchShelf) {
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

  if (ui.state() != before) {
    g_next_refresh = EPD_REFRESH_PARTIAL;
    /* 屏上已经不是插图页（跳转菜单/列表/设置…）：回到同一页要重新上屏。 */
    if (ui.state() != reader::ui::State::Reader) {
      g_epub_image_shown = 0xffffffffu;
    }
  }

  const bool prepared = apply_pending_actions(ui, combined_delta);
  render_current(ui, prepared);
  // Coordinates from the old screen must not select controls on the new one.
  if (before != ui.state() || category_before != ui.settings_category()) g_gestures.discard();
}


// ───────────────────────────────────────────────────────────────
// 触摸 -> 界面动作
// ───────────────────────────────────────────────────────────────

/* 把硬件触摸点翻译成 reader::input::Event，交给状态机。
 * 只有"能复用现有按键语义"的地方才走这条路；需要坐标信息的
 * （点哪一行直接进）走 tap_* 系列函数。 */

void tap_home(reader::ui::StateMachine& ui, int x, int y) {
  using namespace reader;
  const int index = touch::recent_at(y);
  if ((g_home_notice.empty() && y >= touch::kHeroBottom && y < touch::kRecentTop && x >= 260) ||
      (index == 0 && g_home_books.empty())) {
    dispatch(ui, input::Button::Confirm, input::EventType::TouchShelf);
    return;
  }
  if (index < 0 || static_cast<size_t>(index) >= g_home_books.size()) return;
  const auto& path = g_home_books[index].entry.path;
  if (ui.browser().resume_book(path) != READER_OK) {
    g_home_dirty = true;
    g_home_notice = "找不到书籍，请检查 SD 卡";
    render_current(ui);
    return;
  }
  dispatch(ui, input::Button::Confirm, input::EventType::TouchResume);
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

  if (ui.state() == reader::ui::State::Reader) {
    const int header = reader::touch::reader_top_bar_height();
    const int step = reader::touch::page_step(gesture, header);
    if (step) {
      const int delta = g_session.is_open()
          ? g_gestures.combine(step, g_session.page(), g_session.page_count(), header) : step;
      if (delta) {
        dispatch(ui, reader::input::Button::Confirm,
                 delta < 0 ? reader::input::EventType::TouchPagePrevious
                           : reader::input::EventType::TouchPageNext, delta);
      } else {
        end_input_timing();
      }
      return true;
    }
  }

  if (gesture.type == GestureType::Swipe) {
    if (gesture.swipe == SwipeDir::Right &&
        ui.state() != reader::ui::State::Reader && ui.state() != reader::ui::State::MainMenu) {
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
  const bool tabs = ui.state() == reader::ui::State::MainMenu ||
                    ui.state() == reader::ui::State::FileBrowser ||
                    ui.state() == reader::ui::State::WiFiFileMgr ||
                    (ui.state() == reader::ui::State::Settings && ui.settings_category() < 0);
  const int tab = reader::touch::tab_at(x, y);
  if (tabs && tab >= 0) {
    using Event = reader::input::EventType;
    constexpr Event actions[] = {Event::TouchHome, Event::TouchShelf, Event::TouchWifi, Event::TouchSettings};
    dispatch(ui, reader::input::Button::Confirm, actions[tab]);
    return true;
  }
  if (!tabs && ui.state() != reader::ui::State::ImageViewer &&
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
      tap_home(ui, x, y);
      return true;

    case reader::ui::State::FileBrowser: {
      if (y < reader::touch::submenu_header_height()) {
        if (x < 220 && ui.browser().path() != SD_MOUNT_POINT)
          dispatch(ui, reader::input::Button::Confirm, reader::input::EventType::LongPress);
        return true;
      }
      const int count = static_cast<int>(ui.browser().entries().size());
      const int rows = reader::touch::list_rows();
      const int first = std::max(
          0, std::min(static_cast<int>(ui.browser().first()),
                      std::max(0, count - rows)));
      tap_list_row(ui, reader::touch::list_row_at_y(y, first, count));
      return true;
    }
    case reader::ui::State::JumpMenu: {
      if (y < reader::touch::submenu_header_height()) return true;
      const int count = static_cast<int>(g_session.chapters().size());
      tap_chapter_row(ui, reader::touch::chapter_row_at_y(y, ui.jump_first(), count));
      return true;
    }

    case reader::ui::State::Settings: {
      const int row = reader::touch::settings_row_at_y(y, ui.settings_category());
      if (row >= 0) tap_settings_row(ui, row);
      return true;
    }

    default:
      return true;
  }
}

// The producer only reads the touch controller. A binary semaphore wakes
// the UI for an entire burst; pending gestures live in the ring.
reader_sem_t g_input_ready = nullptr;

void collect_gestures(reader::touch::Recognizer& recognizer, uint32_t wait_ms) {
  bool down = false;
  reader::touch::Point point;
  uint32_t ms = 0;
  auto publish = [&] {
    const auto gesture = recognizer.poll();
    if (gesture.type == reader::touch::GestureType::None) return;
    if (!g_gestures.push(gesture)) {
      PAL_LOGW(TAG, "gesture queue full");
    } else if (g_input_ready) {
      reader_sem_give(g_input_ready);
    }
  };
  while (reader::touch::driver_poll(&down, &point, &ms, wait_ms)) {
    wait_ms = PAL_NO_WAIT;
    if (!down) recognizer.on_up(point, ms);
    else if (recognizer.pressed()) recognizer.on_move(point, ms);
    else recognizer.on_down(point, ms);
    publish();
  }
  recognizer.tick(pal_now_ms());
  publish();
}

void touch_task(void*) {
  reader::touch::Recognizer recognizer;
  for (;;) {
    // Only a held finger needs timer ticks for long-press detection.
    collect_gestures(recognizer, recognizer.pressed() ? 10 : PAL_WAIT_FOREVER);
  }
}

void ui_tick() {
  UiLock guard;
  if (g_ui_lock && !guard.locked) return;
  reader::touch::Gesture gesture;
  while (g_gestures.pop(gesture)) {
    begin_input_timing(gesture_name(gesture.type), gesture.event_ms);
    handle_gesture(g_ui, gesture);
    g_input_ms = 0;
    g_input_action = nullptr;
  }
  if (g_ui.state() == reader::ui::State::Reader ||
      g_ui.state() == reader::ui::State::JumpMenu)
    g_session.maybe_save_progress(pal_now_ms());
  if (g_ui.state() == reader::ui::State::WiFiFileMgr && reader::wifi::poll_ui())
    render_current(g_ui);
  if (reader::battery::take_redraw_request() && g_ui.state() == reader::ui::State::MainMenu)
    render_current(g_ui);
}

void ui_task(void*) {
  while (!g_ui_ready) pal_delay_ms(10);
  // Ignore points collected during the boot screen.
  while (reader::touch::driver_poll(nullptr, nullptr, nullptr)) {}
  g_input_ready = reader_sem_create(0);
  const bool separate = reader_task_create(touch_task, "reader_touch", 3072, nullptr, 5) == 0;
  if (!separate) PAL_LOGW(TAG, "using inline gesture recognition");
  reader::touch::Recognizer fallback;
  for (;;) {
    if (!separate) collect_gestures(fallback, PAL_NO_WAIT);
    ui_tick();
    if (separate && g_input_ready) reader_sem_take(g_input_ready, 50);
    else pal_delay_ms(10);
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

  UiLock guard;
  if (!guard.locked) return;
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
  if (!g_ui_ready) return;
  UiLock guard;
  if (!guard.locked) return;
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
  UiLock guard;
  if (!guard.locked) return;
  g_home_dirty = true;
  const reader_err_t result = g_ui.browser().refresh();
  PAL_LOGI(TAG, "rescan: %s (%d entries)", reader_err_name(result),
           static_cast<int>(g_ui.browser().entries().size()));
  render_current(g_ui);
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
  g_ui_lock = reader_mutex_create();
  if (!g_ui_lock) PAL_LOGW(TAG, "UI mutex unavailable; CLI input disabled");

  /* JPEG 解码固定到 core0，工作区进 .dtcm_cpu0；失败时 render_image_file
   * 自动退回 SRAM 解码，不阻塞应用启动。 */
  if (reader::epub::image_worker_init() != READER_OK) {
    PAL_LOGW(TAG, "jpeg worker unavailable; using SRAM decode");
  }

  /* 墨水屏优先：它是唯一的输出设备，起不来后面全白搭。 */
  if (epd_init() == 0) {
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

  /* 字库只轮换 packed 2bpp 的 3-gray 文件（见 reader_font.cpp）。
   * 钩子必须在 TextAA 缓冲分配之前挂上：字体切换的 prepare 钩子会先释放
   * TextAA 平面和 UI 灰阶层，给大字体腾出连续 PSRAM。 */
  reader::font::set_font_switch_prepare_hook(release_reader_working_set);
  /* 字库分配失败时的兜底回收：灰度帧 + UI 灰阶层 + TextAA 平面都是纯派生
   * 状态，能量建；阅读会话和索引不能动。 */
  reader::font::set_psram_reclaim_hook(reclaim_gray_buffers);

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
    if (reader_task_create(ui_task, "reader_ui", 12288, nullptr, 5) != 0) {
      PAL_LOGE(TAG, "cannot start UI task");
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

