// 文件浏览扩展名识别回归测试。
//
// 用假的 bk_vfs_* 目录后端驱动真实的 Browser::refresh()，验证
// .jpg / .jpeg / .JPG / .JPEG 都会被列入图片项，而隐藏文件、.ridx、
// 未支持的扩展名仍被过滤。不需要 SD 卡。

#include <cassert>
#include <cstdio>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <string_view>
#include <sys/stat.h>
#include <utility>
#include <vector>

#include "bk_vfs_shim.h"
#include "file_browser.h"

namespace {

struct FakeDir {
  std::vector<std::string> names;
  std::vector<bool> is_dir;
  size_t index = 0;
  struct dirent entry{};
};

constexpr char kSdRoot[] = "/sdcard";

// 目录 -> 该目录下的 (名字, 是否目录)。默认只登记 /sdcard；子目录由测试按需添加，
// 这样 enter_selected() / parent() 才能在宿主上真实地进出目录。
std::map<std::string, std::vector<std::pair<std::string, bool>>> g_dirs;
std::map<std::string, std::string> g_heads;            // full path -> first bytes
std::map<int, std::pair<std::string, size_t>> g_open_files;
std::set<std::string> g_fail_stat;                     // 模拟 f_stat 失败
int g_next_fd = 10;
int stat_calls = 0;

void add_entry(const char* name, bool is_dir) {
  g_dirs[kSdRoot].emplace_back(name, is_dir);
}

void set_head(const char* name, std::string head) {
  g_heads.emplace(std::string("/sdcard/") + name, std::move(head));
}

}  // namespace

// bk_vfs_shim.h 只前置声明了 struct __dir；宿主测试里给出真实定义。
struct __dir {
  FakeDir data;
};

extern "C" {

DIR* bk_vfs_opendir(const char* name) {
  if (name == nullptr) return nullptr;
  auto it = g_dirs.find(name);
  if (it == g_dirs.end()) return nullptr;
  auto* dir = new __dir;
  for (const auto& item : it->second) {
    dir->data.names.push_back(item.first);
    dir->data.is_dir.push_back(item.second);
  }
  return dir;
}

int bk_vfs_closedir(DIR* dirp) {
  delete dirp;
  return 0;
}

struct dirent* bk_vfs_readdir(DIR* dirp) {
  FakeDir& data = dirp->data;
  if (data.index >= data.names.size()) return nullptr;
  std::memset(&data.entry, 0, sizeof(data.entry));
  data.entry.d_type = data.is_dir[data.index] ? 4 : 8;
  std::snprintf(data.entry.d_name, sizeof(data.entry.d_name), "%s",
                data.names[data.index].c_str());
  ++data.index;
  return &data.entry;
}

int bk_vfs_stat(const char* pathname, struct stat* statbuf) {
  ++stat_calls;
  if (pathname == nullptr || statbuf == nullptr) return -1;
  const std::string path(pathname);
  const auto slash = path.find_last_of('/');
  if (slash == std::string::npos) return -1;
  const std::string dir = slash == 0 ? "/" : path.substr(0, slash);
  const std::string base = path.substr(slash + 1);
  auto it = g_dirs.find(dir);
  if (it == g_dirs.end()) return -1;
  for (const auto& item : it->second) {
    if (item.first != base) continue;
    if (g_fail_stat.count(path) != 0) return -1;
    std::memset(statbuf, 0, sizeof(*statbuf));
    statbuf->st_mode = item.second ? S_IFDIR : S_IFREG;
    statbuf->st_size = 1024;
    return 0;
  }
  return -1;
}

// 文件头嗅探用：只对 g_heads 里登记的文件返回内容。
int bk_vfs_open(const char* pathname, int oflag) {
  (void)oflag;
  if (pathname == nullptr) return -1;
  auto it = g_heads.find(pathname);
  if (it == g_heads.end()) return -1;
  const int fd = g_next_fd++;
  g_open_files[fd] = {it->second, 0};
  return fd;
}

ssize_t bk_vfs_read(int fd, void* buf, size_t count) {
  auto it = g_open_files.find(fd);
  if (it == g_open_files.end() || buf == nullptr) return -1;
  std::string& data = it->second.first;
  size_t& pos = it->second.second;
  const size_t available = data.size() - pos;
  const size_t take = count < available ? count : available;
  std::memcpy(buf, data.data() + pos, take);
  pos += take;
  return static_cast<ssize_t>(take);
}

int bk_vfs_close(int fd) {
  g_open_files.erase(fd);
  return 0;
}

}  // extern "C"

namespace reader::text {
std::string gbk_to_utf8(std::string_view gbk) { return std::string(gbk); }
}  // namespace reader::text

namespace reader::recent {
reader_err_t load(std::vector<std::string>& paths) {
  paths.clear();
  return READER_OK;
}
}  // namespace reader::recent

namespace {

}  // namespace

int main() {
  add_entry("sub", true);
  add_entry("reader", true);  // 系统保留目录，不应出现在文件浏览里
  add_entry("a.txt", false);
  add_entry("b.epub", false);
  add_entry("c.bmp", false);
  add_entry("d.jpg", false);
  add_entry("e.jpeg", false);
  add_entry("F.JPG", false);
  add_entry("G.JPEG", false);
  add_entry("I.JPEG ", false);  // 尾部空格
  add_entry("J.JPE", false);    // 8.3 截断别名
  add_entry("h.png", false);
  add_entry(".hidden.jpg", false);
  add_entry("book.ridx", false);
  add_entry("k.dat", false);   // 未知扩展名，靠 JPEG 文件头识别
  add_entry("m.dat", false);   // 未知扩展名，靠 BMP 文件头识别
  add_entry("L.JPG", false);   // 模拟 f_stat 失败，靠 d_type 兜底
  set_head("k.dat", std::string("\xFF\xD8\xFF\xE0", 4));
  set_head("m.dat", std::string("BM\x00\x00", 4));
  g_fail_stat.insert("/sdcard/L.JPG");

  reader::browser::Browser browser;
  assert(browser.open("/sdcard") == READER_OK);

  int dirs = 0, texts = 0, epubs = 0, bmps = 0, jpegs = 0;
  for (const auto& entry : browser.entries()) {
    switch (entry.kind) {
      case reader::browser::EntryKind::Directory: ++dirs; break;
      case reader::browser::EntryKind::TextFile: ++texts; break;
      case reader::browser::EntryKind::EpubFile: ++epubs; break;
      case reader::browser::EntryKind::BmpFile: ++bmps; break;
      case reader::browser::EntryKind::JpegFile: ++jpegs; break;
    }
  }
  assert(dirs == 1);
  assert(texts == 1);
  assert(epubs == 1);
  assert(bmps == 2);   // c.bmp + m.dat(BM)
  assert(jpegs == 8);  // d/e/F/G/I/J/L + k.dat(FF D8 FF)

  const auto& entries = browser.entries();
  auto kind_of = [&](const char* name) {
    for (const auto& entry : entries) {
      if (entry.name == name) return entry.kind;
    }
    return reader::browser::EntryKind::Directory;
  };
  assert(kind_of("d.jpg") == reader::browser::EntryKind::JpegFile);
  assert(kind_of("e.jpeg") == reader::browser::EntryKind::JpegFile);
  assert(kind_of("F.JPG") == reader::browser::EntryKind::JpegFile);
  assert(kind_of("G.JPEG") == reader::browser::EntryKind::JpegFile);
  assert(kind_of("I.JPEG ") == reader::browser::EntryKind::JpegFile);
  assert(kind_of("J.JPE") == reader::browser::EntryKind::JpegFile);
  assert(kind_of("k.dat") == reader::browser::EntryKind::JpegFile);
  assert(kind_of("m.dat") == reader::browser::EntryKind::BmpFile);
  assert(kind_of("L.JPG") == reader::browser::EntryKind::JpegFile);
  assert(entries.size() == 13);  // sub + txt + epub + 2 bmp + 8 jpeg

  // 页滚动：first 是当前页第一项，selected 跟随页首；最后一页按剩余项 clamp。
  auto first = [&]() { return browser.first(); };
  auto selected = [&]() { return browser.selected(); };
  assert(first() == 0 && selected() == 0);
  browser.page_next(4);
  assert(first() == 4 && selected() == 4);
  browser.page_next(4);
  assert(first() == 8 && selected() == 8);
  browser.page_next(4);
  assert(first() == 9 && selected() == 9);
  browser.page_previous(4);
  assert(first() == 5 && selected() == 5);
  browser.page_previous(4);
  assert(first() == 1 && selected() == 1);
  browser.page_previous(4);
  assert(first() == 0 && selected() == 0);

  // 单步选择仍要能把选中项带回当前页。
  for (int i = 0; i < 6; ++i) browser.select_next();
  browser.ensure_selected_visible(4);
  assert(selected() == 6 && first() == 3);

  // ── 返回上一级（回归：曾经没人调用 parent()，长按直接跳回主菜单）────────
  // parent() 在 SD 根目录必须拒绝（READER_ERR_INVALID_STATE），由上层回主菜单；
  // 在子目录里必须回到父目录，而不是回根、更不是回主菜单。
  g_dirs["/sdcard/sub"] = {{"inner.txt", false}};
  assert(browser.open(kSdRoot) == READER_OK);
  assert(browser.selected_entry() != nullptr);
  assert(browser.selected_entry()->kind == reader::browser::EntryKind::Directory);
  assert(browser.enter_selected() == READER_OK);
  assert(browser.path() == "/sdcard/sub");
  assert(browser.entries().size() == 1);
  assert(browser.parent() == READER_OK);
  assert(browser.path() == kSdRoot);
  assert(browser.parent() == READER_ERR_INVALID_STATE);
  assert(browser.path() == kSdRoot);

  auto& books = g_dirs["/sdcard/sub"];
  for (int i = 0; i < 500; ++i) books.emplace_back("book" + std::to_string(i) + ".txt", false);
  stat_calls = 0;
  assert(browser.resume_book("/sdcard/sub/book250.txt") == READER_OK);
  assert(stat_calls == 1 && browser.entries().size() == 1);
  browser.restore_listing(6);
  assert(stat_calls == 1 && browser.entries().size() == 501);
  assert(browser.selected_entry()->name == "book250.txt");
  assert(first() <= selected() && selected() < first() + 6);
  assert(browser.resume_book("/sdcard/sub/book499.txt") == READER_OK);
  books.pop_back();
  browser.restore_listing(6);
  assert(browser.entries().size() == 500 && selected() < browser.entries().size());

  std::printf("PASS file browser jpeg\n");
  return 0;
}
