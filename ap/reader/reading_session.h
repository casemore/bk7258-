#pragma once

#include "pal/pal_err.h"

#include <cstdint>
#include <string>
#include <vector>

#include "txt_reader.h"

// READER 阅读会话
//
// 把 Reader（排版/索引）和 UI 状态机之间的胶水收在一处：
//   * 打开一本书（恢复进度、必要时重建索引）
//   * 维护当前页码与页面正文缓存
//   * 翻页、跳转到章节/页码
//   * 进度保存（10 秒防抖 + 每 20 页强制）
//   * 把章节列表暴露给跳转菜单
//

namespace reader::reading {

class Session {
 public:
  /**
   * 打开一本书。会尝试读取 .ridx；缺失或失效时按需重建索引。
   * @param options        EPUB 缓存正文需要 explicit_markers。
   * @param progress_path  进度键；EPUB 传原始 .epub 路径，阅读的却是缓存
   *                       里的 .etxt。为空时用 path 本身。
   * @param restore_progress 为 false 时忽略已保存进度（缓存刚重建，旧偏移
   *                       可能已不对应新正文）。
   */
  reader_err_t open(const std::string& path, text::OpenOptions options = {},
                    const std::string& progress_path = {},
                    bool restore_progress = true);

  void close();
  bool is_open() const { return reader_.open(); }

  /** 打开路径与当前书相同则返回 true（用于避免重复解析）。 */
  bool is_current(const std::string& path) const;

  /** 当前页的 UTF-8 正文（已缓存）。 */
  const std::string& text() const { return page_text_; }
  bool explicit_markers() const { return reader_.explicit_markers(); }

  uint32_t page() const { return page_; }
  uint32_t page_count() const { return reader_.page_count(); }
  const std::string& path() const { return path_; }
  const std::string& progress_path() const { return progress_path_; }
  const std::vector<text::Chapter>& chapters() const { return reader_.chapters(); }

  /** 相对翻页，返回是否真的移动了。 */
  bool turn(int delta);
  int chapter_for_page(uint32_t page) const;
  int current_chapter() const { return chapter_for_page(page_); }
  // Changes on navigation and close, even when reopening at the same page.
  uint32_t revision() const { return revision_; }

  /** 读取指定页正文但不改变当前页/进度；用于预渲染下一页。 */
  reader_err_t preview_page(uint32_t page, std::string& text);

  /** 提交预渲染页的正文，不重新读文件；成功时更新页码和进度计数。 */
  bool commit_preview(uint32_t page, std::string&& text);

  /** 跳到指定页；返回是否成功。 */
  reader_err_t go_to_page(uint32_t page);

  /** 跳到指定章节（索引来自 chapters()）。 */
  reader_err_t go_to_chapter(size_t index);

  /** 记录进度到 KV（立即写盘）。 */
  void save_progress();

  /** 翻页后调用：按 10 秒防抖 / 每 20 页的策略决定是否落盘。 */
  void maybe_save_progress(uint32_t now_ms);

  /** 上一次加载页面的错误码（用于界面提示）。 */
  reader_err_t last_error() const { return last_error_; }

 private:
  reader_err_t load_page(uint32_t page);

  text::Reader reader_;
  std::string path_;
  std::string progress_path_;
  std::string page_text_;
  uint32_t page_ = 0;
  uint32_t revision_ = 0;
  reader_err_t last_error_ = READER_OK;

  /* 进度保存策略（对应 ESP 版的 PROGRESS_SAVE_* 宏） */
  uint32_t pages_since_save_ = 0;
  uint32_t save_deadline_ms_ = 0;
  bool save_pending_ = false;
};

}  // namespace reader::reading
