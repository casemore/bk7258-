#include "file_browser.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <sys/stat.h>

#include "config.h"
#include "filename_codec.h"
#include "pal/pal_log.h"
#include "bk_vfs_shim.h"
#include "recent_files.h"

namespace reader::browser {
namespace {
constexpr char TAG[] = "browser";

bool ends_with(const std::string& value, const char* suffix) {
  const std::string tail(suffix);
  return value.size() >= tail.size() && value.compare(value.size() - tail.size(), tail.size(), tail) == 0;
}

bool hidden_or_index(const char* name) {
  if (name == nullptr || name[0] == '.') return true;
  const std::string value(name);
  return ends_with(value, IDX_EXT) || ends_with(value, IDX_EXT IDX_TEMP_SUFFIX);
}

bool has_ext(const std::string& name, const char* target) {
  if (name.size() < 4) return false;
  const auto dot = name.find_last_of('.');
  if (dot == std::string::npos) return false;
  std::string ext = name.substr(dot);
  std::transform(ext.begin(), ext.end(), ext.begin(), [](unsigned char c) { return static_cast<char>(std::tolower(c)); });
  return ext == target;
}

bool is_txt(const std::string& name) { return has_ext(name, ".txt"); }
bool is_epub(const std::string& name) { return has_ext(name, ".epub"); }
bool is_bmp(const std::string& name) { return has_ext(name, ".bmp"); }
bool is_jpeg(const std::string& name) { return has_ext(name, ".jpg") || has_ext(name, ".jpeg"); }

}  // namespace

reader_err_t Browser::open(const char* path) {
  if (path == nullptr || std::strlen(path) >= MAX_PATH_LEN) return READER_ERR_INVALID_ARG;
  path_ = path;
  selected_ = 0;
  return refresh();
}

reader_err_t Browser::refresh() {
  entries_.clear();
  DIR* directory = bk_vfs_opendir(path_.c_str());
  if (directory == nullptr) return READER_ERR_NOT_FOUND;
  while (struct dirent* item = bk_vfs_readdir(directory)) {
    if (hidden_or_index(item->d_name)) continue;
    /* FatFs（FF_CODE_PAGE=936）返回 GBK 文件名：path 原样保留给
     * bk_vfs_* 使用，name 只在显示/排序前转成 UTF-8。 */
    const std::string raw_name(item->d_name);
    const std::string display_name = reader::text::gbk_to_utf8(raw_name);
    std::string full = path_ + "/" + raw_name;
    struct stat info{};
    if (bk_vfs_stat(full.c_str(), &info) != 0) continue;
    if (S_ISDIR(info.st_mode)) {
      entries_.push_back({display_name, full, EntryKind::Directory});
    } else if (S_ISREG(info.st_mode)) {
      if (is_txt(raw_name)) {
        entries_.push_back({display_name, full, EntryKind::TextFile});
      } else if (is_epub(raw_name)) {
        entries_.push_back({display_name, full, EntryKind::EpubFile});
      } else if (is_bmp(raw_name)) {
        entries_.push_back({display_name, full, EntryKind::BmpFile});
      } else if (is_jpeg(raw_name)) {
        entries_.push_back({display_name, full, EntryKind::JpegFile});
      }
    }
    if (entries_.size() >= MAX_DIR_ENTRIES) {
      bk_vfs_closedir(directory);
      PAL_LOGE(TAG, "directory exceeds %d visible entries", MAX_DIR_ENTRIES);
      return READER_ERR_NO_MEM;
    }
  }
  bk_vfs_closedir(directory);
  std::vector<std::string> recent_paths;
  reader::recent::load(recent_paths);
  std::sort(entries_.begin(), entries_.end(),
            [&recent_paths](const Entry& left, const Entry& right) {
              return recency_less(left, right, recent_paths);
            });
  if (selected_ >= entries_.size()) selected_ = entries_.empty() ? 0 : entries_.size() - 1;
  return READER_OK;
}

int Browser::recent_rank(const std::vector<std::string>& recent, const std::string& path) {
  for (size_t i = 0; i < recent.size(); ++i) {
    if (recent[i] == path) return static_cast<int>(i);
  }
  return -1;
}

bool Browser::recency_less(const Entry& left, const Entry& right,
                            const std::vector<std::string>& recent) {
  const int left_rank = recent_rank(recent, left.path);
  const int right_rank = recent_rank(recent, right.path);
  if (left_rank >= 0 || right_rank >= 0) {
    if (left_rank >= 0 && right_rank >= 0) return left_rank < right_rank;
    return left_rank >= 0;
  }
  return natural_less(left, right);
}

bool Browser::natural_less(const Entry& left, const Entry& right) {
  if (left.kind != right.kind) return left.kind == EntryKind::Directory;
  size_t i = 0, j = 0;
  while (i < left.name.size() && j < right.name.size()) {
    if (std::isdigit(static_cast<unsigned char>(left.name[i])) && std::isdigit(static_cast<unsigned char>(right.name[j]))) {
      size_t i_end = i, j_end = j;
      while (i_end < left.name.size() && std::isdigit(static_cast<unsigned char>(left.name[i_end]))) ++i_end;
      while (j_end < right.name.size() && std::isdigit(static_cast<unsigned char>(right.name[j_end]))) ++j_end;
      const unsigned long long a = std::stoull(left.name.substr(i, i_end - i));
      const unsigned long long b = std::stoull(right.name.substr(j, j_end - j));
      if (a != b) return a < b;
      i = i_end; j = j_end;
    } else {
      const char a = static_cast<char>(std::tolower(static_cast<unsigned char>(left.name[i])));
      const char b = static_cast<char>(std::tolower(static_cast<unsigned char>(right.name[j])));
      if (a != b) return a < b;
      ++i; ++j;
    }
  }
  return left.name.size() < right.name.size();
}

reader_err_t Browser::enter_selected() {
  const Entry* entry = selected_entry();
  if (entry == nullptr || entry->kind != EntryKind::Directory) return READER_ERR_INVALID_ARG;
  return open(entry->path.c_str());
}

reader_err_t Browser::parent() {
  if (path_ == SD_MOUNT_POINT || path_ == "/") return READER_ERR_INVALID_STATE;
  const auto slash = path_.find_last_of('/');
  return open(slash == 0 ? "/" : path_.substr(0, slash).c_str());
}

void Browser::select_previous() { if (!entries_.empty()) selected_ = selected_ == 0 ? entries_.size() - 1 : selected_ - 1; }
void Browser::select_next() { if (!entries_.empty()) selected_ = (selected_ + 1) % entries_.size(); }
const Entry* Browser::selected_entry() const { return entries_.empty() ? nullptr : &entries_[selected_]; }

}  // namespace reader::browser
