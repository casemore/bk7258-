#pragma once

#include "pal/pal_err.h"

#include <cstddef>
#include <string>
#include <vector>


namespace reader::browser {

enum class EntryKind { Directory, TextFile, EpubFile, BmpFile, JpegFile };

struct Entry {
  std::string name;
  std::string path;
  EntryKind kind;
};

// Recover a persisted book path without rebuilding an entire directory.
bool book_entry(const std::string& path, Entry& entry);
class Browser {
 public:
  reader_err_t open(const char* path);
  reader_err_t refresh();
  // Resume needs only the selected entry. Defer enumeration until shelf return.
  reader_err_t resume_book(const std::string& path);
  void restore_listing(size_t rows);
  reader_err_t locate(const std::string& path, size_t rows);
  reader_err_t enter_selected();
  reader_err_t parent();
  void select_previous();
  void select_next();
  // 列表按“可见页”滚动：first_ 是当前页第一项。rows 由 UI 的
  // touch::list_rows() 给出（字体变化时会变）。
  void page_previous(size_t rows);
  void page_next(size_t rows);
  void ensure_selected_visible(size_t rows);
  const std::vector<Entry>& entries() const { return entries_; }
  const std::string& path() const { return path_; }
  bool available() const { return available_; }
  size_t selected() const { return selected_; }
  size_t first() const { return first_; }
  /* 直接把选中项设到第 index 项（越界则夹到末尾）。
   * 触摸点某一行时用这个，而不是循环发 select_next()：后者每次都要完整
   * 重绘一遍列表，点第 10 行要重绘 9 次，白白多花约 2 秒。 */
  void set_selected(size_t index) {
    if (entries_.empty()) { selected_ = 0; return; }
    selected_ = index < entries_.size() ? index : entries_.size() - 1;
  }
  const Entry* selected_entry() const;

 private:
  static bool natural_less(const Entry& left, const Entry& right);
  static int recent_rank(const std::vector<std::string>& recent, const std::string& path);
  static bool recency_less(const Entry& left, const Entry& right, const std::vector<std::string>& recent);
  std::string path_;
  std::vector<Entry> entries_;
  size_t selected_ = 0;
  size_t first_ = 0;
  bool available_ = false;
  bool listing_pending_ = false;
};

}  // namespace reader::browser
