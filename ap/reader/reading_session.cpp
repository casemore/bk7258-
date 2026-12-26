// READER 阅读会话实现

#include "reading_session.h"

#include <cstring>
#include "config.h"
#include "recent_files.h"
#include "pal/pal_log.h"
#include "pal/pal_time.h"
#include "reader_progress.h"

#define TAG "reader.reading"

namespace reader::reading {

reader_err_t Session::open(const std::string& path, text::OpenOptions options,
                           const std::string& progress_path, bool restore_progress) {
  if (is_current(path)) return READER_OK;

  close();

  const reader_err_t result = reader_.open(path.c_str(), options);
  if (result != READER_OK) {
    PAL_LOGE(TAG, "cannot open %s: %s", path.c_str(), reader_err_name(result));
    last_error_ = result;
    return result;
  }

  /* 保存的 SD 字体只存了文件名，开机时字体系统初始化早于 SD 挂载，
   * 真正的加载推迟到这里；这也保证下面的排版签名用的是实际生效的字体。 */
  const reader_err_t font_result = font::sd_font_loaded() ? READER_OK : font::discover_sd_fonts();
  if (font_result != READER_OK && font_result != READER_ERR_NOT_FOUND) {
    PAL_LOGW(TAG, "SD font load failed: %s", reader_err_name(font_result));
  }

  /* 读取/重建分页索引：.ridx 命中就直接加载，缺失或失效就现场排版。
   * 移植时漏掉了这一步——Session 的文档写着"会尝试读取 .ridx；缺失或
   * 失效时按需重建"，但实现里没人调用 Reader::build_index()，index_ 一直
   * 是空的，于是书能打开、page_count() 却是 0，正文渲染成空白。
   *
   * 这里不再打印 "indexing ..."：build_index() 内部已经有两句精确的日志
   * （"loaded RIDX: ... in N ms" / "RIDX unavailable or stale; rebuilding"），
   * 无条件打一句 "indexing (first open ... can take a while)" 会在缓存命中时
   * 误导排查——看起来每次都重建，实际只花了 3ms。 */
  text::PageIndex index;
  const reader_err_t index_result = reader_.build_index(index, options.before_index_rebuild);
  if (index_result != READER_OK || reader_.page_count() == 0) {
    PAL_LOGE(TAG, "cannot index %s: %s", path.c_str(), reader_err_name(index_result));
    last_error_ = (index_result != READER_OK) ? index_result : READER_ERR_INVALID_SIZE;
    reader_.close();
    return last_error_;
  }

  path_ = path;
  progress_path_ = progress_path.empty() ? path : progress_path;

  /* 恢复进度：索引已经在上面加载/重建，这里把保存的字节偏移换算成页码。 */
  uint64_t offset = 0;
  bool found = false;
  if (restore_progress) {
    const reader_err_t progress_result = progress::load(progress_path_, offset, found);
    if (progress_result != READER_OK) {
      PAL_LOGW(TAG, "progress load failed: %s", reader_err_name(progress_result));
    }
  }

  uint32_t start_page = 0;
  if (found) {
    start_page = reader_.page_for_offset(offset);
    PAL_LOGI(TAG, "resuming at offset %llu -> page %u/%u",
             (unsigned long long)offset,
             (unsigned)start_page,
             (unsigned)reader_.page_count());
  }

  const reader_err_t page_result = load_page(start_page);
  if (page_result != READER_OK) {
    reader_.close();
    return page_result;
  }
  if (recent::record(progress_path_) != READER_OK)
    PAL_LOGW(TAG, "recent book was not saved");
  pages_since_save_ = 0;
  save_pending_ = false;
  if (!found) save_progress();

  PAL_LOGI(TAG, "opened %s: %u pages, %u chapters",
           path.c_str(), (unsigned)reader_.page_count(),
           (unsigned)reader_.chapters().size());
  return READER_OK;
}

void Session::close() {
  if (reader_.open()) {
    save_progress();
  }
  reader_.close();
  ++revision_;
  path_.clear();
  progress_path_.clear();
  page_text_.clear();
  page_ = 0;
  save_pending_ = false;
  pages_since_save_ = 0;
}

bool Session::is_current(const std::string& path) const {
  return reader_.open() && path_ == path;
}

reader_err_t Session::load_page(uint32_t page) {
  if (!reader_.open()) return READER_ERR_INVALID_STATE;

  const uint32_t total = reader_.page_count();
  if (total == 0) {
    page_text_.clear();
    page_ = 0;
    return READER_OK;
  }

  const uint32_t clamped = (page < total) ? page : (total - 1);

  std::string text;
  const reader_err_t result = reader_.read_page(clamped, text);
  if (result != READER_OK) {
    PAL_LOGE(TAG, "read_page(%u) failed: %s", (unsigned)clamped, reader_err_name(result));
    last_error_ = result;
    return result;
  }

  ++revision_;
  page_ = clamped;
  page_text_.swap(text);
  last_error_ = READER_OK;
  return READER_OK;
}

bool Session::turn(int delta) {
  if (!reader_.open()) return false;

  const int64_t target = static_cast<int64_t>(page_) + delta;
  if (target < 0) return false;
  const uint32_t total = reader_.page_count();
  if (total == 0 || static_cast<uint64_t>(target) >= total) return false;

  if (load_page(static_cast<uint32_t>(target)) != READER_OK) return false;

  pages_since_save_ += static_cast<uint32_t>(delta < 0 ? -int64_t(delta) : delta);
  save_pending_ = true;
  save_deadline_ms_ = pal_now_ms() + PROGRESS_SAVE_DELAY_MS;
  return true;
}

reader_err_t Session::preview_page(uint32_t page, std::string& text) {
  if (!reader_.open()) return READER_ERR_INVALID_STATE;
  if (page >= reader_.page_count()) return READER_ERR_INVALID_ARG;
  return reader_.read_page(page, text);
}

bool Session::commit_preview(uint32_t page, std::string&& text) {
  if (!reader_.open()) return false;
  if (page >= reader_.page_count()) return false;

  ++revision_;
  page_ = page;
  page_text_ = std::move(text);
  last_error_ = READER_OK;

  ++pages_since_save_;
  save_pending_ = true;
  save_deadline_ms_ = pal_now_ms() + PROGRESS_SAVE_DELAY_MS;
  return true;
}

reader_err_t Session::go_to_page(uint32_t page) {
  if (!reader_.open()) return READER_ERR_INVALID_STATE;
  return load_page(page);
}

reader_err_t Session::go_to_chapter(size_t index) {
  if (!reader_.open()) return READER_ERR_INVALID_STATE;
  const auto& chapters = reader_.chapters();
  if (index >= chapters.size()) return READER_ERR_INVALID_ARG;

  const reader_err_t result = load_page(chapters[index].page);
  if (result != READER_OK) return result;

  ++pages_since_save_;
  save_pending_ = true;
  save_deadline_ms_ = pal_now_ms() + PROGRESS_SAVE_DELAY_MS;
  return READER_OK;
}

int Session::chapter_for_page(uint32_t page) const {
  const auto& list = chapters();
  const auto it = std::upper_bound(list.begin(), list.end(), page,
      [](uint32_t page, const text::Chapter& chapter) { return page < chapter.page; });
  return static_cast<int>(it - list.begin()) - 1;
}

void Session::save_progress() {
  if (!reader_.open()) return;

  const uint64_t offset = reader_.page_offset(page_);
  progress::Summary summary{page_ + 1, page_count()};
  const int current = current_chapter();
  if (current >= 0) {
    const auto& title = chapters()[current].title;
    size_t n = std::min(sizeof(summary.chapter) - 1, title.size());
    while (n && n < title.size() && (title[n] & 0xc0) == 0x80) --n;
    std::memcpy(summary.chapter, title.data(), n);
  }
  const reader_err_t result = progress::save(progress_path_, offset, summary);
  if (result != READER_OK) {
    // Do not hammer flash on every touch-loop tick if the store is full.
    pages_since_save_ = 0;
    save_pending_ = true;
    save_deadline_ms_ = pal_now_ms() + PROGRESS_SAVE_DELAY_MS;
    PAL_LOGW(TAG, "progress save failed: %s", reader_err_name(result));
    return;
  }

  pages_since_save_ = 0;
  save_pending_ = false;
}

void Session::maybe_save_progress(uint32_t now_ms) {
  if (!reader_.open()) return;

  /* 每 20 页强制落盘：防止用户直接拔电时丢掉整本书的进度。 */
  if (pages_since_save_ >= PROGRESS_SAVE_EVERY_N_PAGES) {
    save_progress();
    return;
  }

  /* 其余情况走 10 秒防抖：继续翻页会重置计时。 */
  if (save_pending_ && static_cast<int32_t>(now_ms - save_deadline_ms_) >= 0) {
    save_progress();
  }
}

}  // namespace reader::reading
