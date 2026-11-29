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

class Browser {
 public:
  reader_err_t open(const char* path);
  reader_err_t refresh();
  reader_err_t enter_selected();
  reader_err_t parent();
  void select_previous();
  void select_next();
  const std::vector<Entry>& entries() const { return entries_; }
  const std::string& path() const { return path_; }
  size_t selected() const { return selected_; }
  const Entry* selected_entry() const;

 private:
  static bool natural_less(const Entry& left, const Entry& right);
  static int recent_rank(const std::vector<std::string>& recent, const std::string& path);
  static bool recency_less(const Entry& left, const Entry& right, const std::vector<std::string>& recent);
  std::string path_;
  std::vector<Entry> entries_;
  size_t selected_ = 0;
};

}  // namespace reader::browser
