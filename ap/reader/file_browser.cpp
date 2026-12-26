#include "file_browser.h"

#include <algorithm>
#include <cctype>
#include <cstring>
#include <sys/stat.h>
#include <utility>

#include "config.h"
#include "filename_codec.h"
#include "pal/pal_log.h"
#include "bk_vfs_shim.h"
#include "recent_files.h"

namespace reader::browser {
namespace {
constexpr char TAG[] = "browser";

// bk_vfs 的 dirent.d_type 取值（与 bk_std_header.h 的 DT_DIR/DT_REG 一致）。
constexpr uint8_t kDTypeDir = 4;
constexpr uint8_t kDTypeReg = 8;

bool ends_with(const std::string& value, const char* suffix) {
  const std::string tail(suffix);
  return value.size() >= tail.size() && value.compare(value.size() - tail.size(), tail.size(), tail) == 0;
}

bool hidden_or_index(const std::string& path, const char* name) {
  if (name == nullptr || name[0] == '.') return true;
  if (path == SD_SYSTEM_DIR) return true;
  const std::string value(name);
  return ends_with(value, IDX_EXT) || ends_with(value, IDX_EXT IDX_TEMP_SUFFIX);
}

char ascii_lower(char c) {
  return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

// 取小写扩展名，并去掉尾部空格 / '.' / 换行（相机和 U 盘文件常见）。
// 不用 std::tolower：嵌入式 newlib 的 ctype 依赖全局 locale，直接用
// ASCII 规则更可控。
std::string extension_lower(const std::string& name) {
  const auto dot = name.find_last_of('.');
  if (dot == std::string::npos) return {};
  size_t end = name.size();
  while (end > dot + 1) {
    const char c = name[end - 1];
    if (c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '.') {
      --end;
      continue;
    }
    break;
  }
  std::string ext;
  ext.reserve(end - dot);
  for (size_t i = dot; i < end; ++i) ext.push_back(ascii_lower(name[i]));
  return ext;
}

bool has_ext(const std::string& name, const char* target) {
  return extension_lower(name) == target;
}

bool is_txt(const std::string& name) { return has_ext(name, ".txt"); }
bool is_epub(const std::string& name) { return has_ext(name, ".epub"); }
bool is_bmp(const std::string& name) { return has_ext(name, ".bmp"); }
bool is_jpeg(const std::string& name) {
  const std::string ext = extension_lower(name);
  // .jpe/.jfif 是相机和 Windows 常见的 JPEG 别名；FatFs 若退回 8.3
  // 短名，.jpeg 也可能被截成 .JPE。
  return ext == ".jpg" || ext == ".jpeg" || ext == ".jpe" || ext == ".jfif" ||
         ext == ".jif" || ext == ".jfi";
}

// 扩展名不认识时读文件头兜底：无扩展名 / 未知扩展名的 JPEG、BMP 也能列出来。
bool sniff_image(const std::string& path, EntryKind& kind) {
  const int fd = bk_vfs_open(path.c_str(), O_RDONLY);
  if (fd < 0) return false;
  unsigned char head[3] = {0, 0, 0};
  const ssize_t got = bk_vfs_read(fd, head, sizeof(head));
  bk_vfs_close(fd);
  if (got >= 3 && head[0] == 0xFF && head[1] == 0xD8 && head[2] == 0xFF) {
    kind = EntryKind::JpegFile;
    return true;
  }
  if (got >= 2 && head[0] == 'B' && head[1] == 'M') {
    kind = EntryKind::BmpFile;
    return true;
  }
  return false;
}

}  // namespace

reader_err_t Browser::open(const char* path) {
  if (path == nullptr || std::strlen(path) >= MAX_PATH_LEN) return READER_ERR_INVALID_ARG;
  path_ = path;
  selected_ = 0;
  first_ = 0;
  return refresh();
}

bool book_entry(const std::string& path, Entry& entry) {
  if (path.compare(0, sizeof(SD_MOUNT_POINT), SD_MOUNT_POINT "/") != 0 ||
      path.find("/../") != std::string::npos || (!is_txt(path) && !is_epub(path))) return false;
  struct stat info{};
  if (bk_vfs_stat(path.c_str(), &info) != 0 || !S_ISREG(info.st_mode)) return false;
  entry = {text::gbk_to_utf8(path.substr(path.rfind('/') + 1)), path,
           is_txt(path) ? EntryKind::TextFile : EntryKind::EpubFile};
  return true;
}

reader_err_t Browser::resume_book(const std::string& path) {
  Entry book;
  if (path.size() >= MAX_PATH_LEN || !book_entry(path, book)) return READER_ERR_NOT_FOUND;
  path_ = path.substr(0, path.rfind('/'));
  entries_.clear();
  entries_.push_back(std::move(book));
  selected_ = first_ = 0;
  listing_pending_ = true;
  available_ = true;
  return READER_OK;
}

void Browser::restore_listing(size_t rows) {
  if (!listing_pending_) return;
  // locate() replaces entries_. The book may have disappeared in the meantime.
  const std::string path = entries_.front().path;
  locate(path, rows);
}

reader_err_t Browser::locate(const std::string& path, size_t rows) {
  const size_t slash = path.rfind('/');
  if (slash == std::string::npos || !rows) return READER_ERR_INVALID_ARG;
  const auto result = open(path.substr(0, slash).c_str());
  if (result != READER_OK) return result;
  for (size_t i = 0; i < entries_.size(); ++i) {
    if (entries_[i].path == path) {
      selected_ = i;
      first_ = i / rows * rows;
      ensure_selected_visible(rows);
      return READER_OK;
    }
  }
  return READER_ERR_NOT_FOUND;
}

reader_err_t Browser::refresh() {
  if (path_.empty()) path_ = SD_MOUNT_POINT;
  listing_pending_ = false;
  entries_.clear();
  DIR* directory = bk_vfs_opendir(path_.c_str());
  available_ = directory != nullptr;
  if (!available_) return READER_ERR_NOT_FOUND;
  unsigned counts[5] = {};  // 按 EntryKind 下标统计
  size_t skipped = 0;
  while (struct dirent* item = bk_vfs_readdir(directory)) {
    const std::string raw_name(item->d_name);
    const std::string full = path_ + "/" + raw_name;
    if (hidden_or_index(full, item->d_name)) continue;
    /* FatFs（FF_CODE_PAGE=936）返回 GBK 文件名：path 原样保留给
     * bk_vfs_* 使用，name 只在显示/排序前转成 UTF-8。 */
    const std::string display_name = reader::text::gbk_to_utf8(raw_name);
    // FatFs supplies d_type. Only unknown types and extensionless probes need stat.
    bool is_dir = item->d_type == kDTypeDir;
    bool is_reg = item->d_type == kDTypeReg;
    struct stat info{};
    bool have_stat = false;
    if (!is_dir && !is_reg) {
      if (bk_vfs_stat(full.c_str(), &info) != 0) {
        ++skipped;
        continue;
      }
      have_stat = true;
      is_dir = S_ISDIR(info.st_mode);
      is_reg = S_ISREG(info.st_mode);
    }
    EntryKind kind = EntryKind::TextFile;
    bool recognized = false;
    if (is_dir) {
      kind = EntryKind::Directory;
      recognized = true;
    } else if (is_reg) {
      if (is_txt(raw_name)) {
        kind = EntryKind::TextFile;
        recognized = true;
      } else if (is_epub(raw_name)) {
        kind = EntryKind::EpubFile;
        recognized = true;
      } else if (is_bmp(raw_name)) {
        kind = EntryKind::BmpFile;
        recognized = true;
      } else if (is_jpeg(raw_name)) {
        kind = EntryKind::JpegFile;
        recognized = true;
      } else if ((have_stat || bk_vfs_stat(full.c_str(), &info) == 0) && info.st_size >= 2 &&
                 info.st_size <= 16 * 1024 * 1024 &&
                 sniff_image(full, kind)) {
        // 扩展名不认识（无扩展名 / 8.3 截断 / 相机自定义后缀）时按文件头兜底。
        PAL_LOGI(TAG, "sniffed image: %s", raw_name.c_str());
        recognized = true;
      }
    }
    if (!recognized) {
      PAL_LOGD(TAG, "skip unsupported: %s", raw_name.c_str());
      ++skipped;
      continue;
    }
    entries_.push_back({display_name, full, kind});
    ++counts[static_cast<unsigned>(kind)];
    if (entries_.size() >= MAX_DIR_ENTRIES) {
      bk_vfs_closedir(directory);
      PAL_LOGE(TAG, "directory exceeds %d visible entries", MAX_DIR_ENTRIES);
      return READER_ERR_NO_MEM;
    }
  }
  bk_vfs_closedir(directory);
  PAL_LOGI(TAG,
           "%s: %u entries (dir=%u txt=%u epub=%u bmp=%u jpeg=%u), skipped=%u",
           path_.c_str(), static_cast<unsigned>(entries_.size()), counts[0],
           counts[1], counts[2], counts[3], counts[4],
           static_cast<unsigned>(skipped));
  (void)counts;  // 宿主测试的日志替身会把上面的参数优化掉
  (void)skipped;
  std::vector<std::string> recent_paths;
  reader::recent::load(recent_paths);
  std::sort(entries_.begin(), entries_.end(),
            [&recent_paths](const Entry& left, const Entry& right) {
              return recency_less(left, right, recent_paths);
            });
  if (entries_.empty()) {
    selected_ = 0;
    first_ = 0;
  } else {
    if (selected_ >= entries_.size()) selected_ = entries_.size() - 1;
    if (first_ >= entries_.size()) first_ = entries_.size() - 1;
  }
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

void Browser::page_previous(size_t rows) {
  if (entries_.empty() || rows == 0) return;
  first_ = first_ > rows ? first_ - rows : 0;
  selected_ = first_;
}

void Browser::page_next(size_t rows) {
  if (entries_.empty() || rows == 0) return;
  const size_t max_first = entries_.size() > rows ? entries_.size() - rows : 0;
  first_ = std::min(max_first, first_ + rows);
  selected_ = first_;
}

void Browser::ensure_selected_visible(size_t rows) {
  if (entries_.empty() || rows == 0) {
    first_ = 0;
    return;
  }
  const size_t max_first = entries_.size() > rows ? entries_.size() - rows : 0;
  if (selected_ < first_) {
    first_ = selected_;
  } else if (selected_ >= first_ + rows) {
    first_ = selected_ - rows + 1;
  }
  if (first_ > max_first) first_ = max_first;
}

const Entry* Browser::selected_entry() const { return entries_.empty() ? nullptr : &entries_[selected_]; }

}  // namespace reader::browser
