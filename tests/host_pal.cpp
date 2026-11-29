// 宿主单测用的 PAL 最小实现。
//
// 固件里这些函数由 SDK 的 bk_vfs / FreeRTOS 提供；宿主测试只关心
// “按偏移读写、目录枚举、时间”这几件事，用 POSIX 的 FILE*/dirent 实现即可。
// 只供 tests/ 链接，不进入固件。

#include <dirent.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string>

#include "pal/pal_dir.h"
#include "pal/pal_err.h"
#include "pal/pal_file.h"
#include "pal/pal_mem.h"
#include "pal/pal_time.h"

struct pal_file {
  FILE* fp = nullptr;
  bool writable = false;
};

namespace {

bool path_is_dir(const char* path) {
  struct stat st {};
  return ::stat(path, &st) == 0 && S_ISDIR(st.st_mode);
}

}  // namespace

extern "C" {

pal_file_t* pal_file_open_read(const char* path) {
  if (path == nullptr) return nullptr;
  FILE* fp = std::fopen(path, "rb");
  if (fp == nullptr) return nullptr;
  auto* file = new (std::nothrow) pal_file;
  if (file == nullptr) {
    std::fclose(fp);
    return nullptr;
  }
  file->fp = fp;
  file->writable = false;
  return file;
}

pal_file_t* pal_file_open_write(const char* path) {
  if (path == nullptr) return nullptr;
  FILE* fp = std::fopen(path, "wb");
  if (fp == nullptr) return nullptr;
  auto* file = new (std::nothrow) pal_file;
  if (file == nullptr) {
    std::fclose(fp);
    return nullptr;
  }
  file->fp = fp;
  file->writable = true;
  return file;
}

reader_err_t pal_file_close(pal_file_t* file) {
  if (file == nullptr) return READER_ERR_INVALID_ARG;
  bool ok = true;
  if (file->writable) {
    ok = std::fflush(file->fp) == 0;
    if (ok) ok = ::fsync(::fileno(file->fp)) == 0;
  }
  if (std::fclose(file->fp) != 0) ok = false;
  delete file;
  return ok ? READER_OK : READER_FAIL;
}

int64_t pal_file_size(pal_file_t* file) {
  if (file == nullptr) return -1;
  struct stat st {};
  if (::fstat(::fileno(file->fp), &st) != 0) return -1;
  return static_cast<int64_t>(st.st_size);
}

reader_err_t pal_file_seek(pal_file_t* file, uint64_t offset) {
  if (file == nullptr) return READER_ERR_INVALID_ARG;
  if (::fseeko(file->fp, static_cast<off_t>(offset), SEEK_SET) != 0) return READER_FAIL;
  return READER_OK;
}

size_t pal_file_read(pal_file_t* file, void* buf, size_t count) {
  if (file == nullptr || buf == nullptr) return 0;
  return std::fread(buf, 1, count, file->fp);
}

size_t pal_file_write(pal_file_t* file, const void* buf, size_t count) {
  if (file == nullptr || (buf == nullptr && count != 0)) return 0;
  return std::fwrite(buf, 1, count, file->fp);
}

int pal_file_read_exact(pal_file_t* file, void* buf, size_t count) {
  if (file == nullptr) return 0;
  return std::fread(buf, 1, count, file->fp) == count ? 1 : 0;
}

reader_err_t pal_file_rename(const char* from, const char* to) {
  if (from == nullptr || to == nullptr) return READER_ERR_INVALID_ARG;
  return std::rename(from, to) == 0 ? READER_OK : READER_FAIL;
}

reader_err_t pal_file_remove(const char* path) {
  if (path == nullptr) return READER_ERR_INVALID_ARG;
  return std::remove(path) == 0 ? READER_OK : READER_FAIL;
}

bool pal_file_exists(const char* path) {
  struct stat st {};
  return path != nullptr && ::stat(path, &st) == 0;
}

reader_err_t pal_file_stat(const char* path, pal_stat_t* out) {
  if (path == nullptr || out == nullptr) return READER_ERR_INVALID_ARG;
  struct stat st {};
  if (::stat(path, &st) != 0) {
    return errno == ENOENT ? READER_ERR_NOT_FOUND : READER_FAIL;
  }
  out->size = static_cast<uint64_t>(st.st_size);
  out->is_dir = S_ISDIR(st.st_mode);
  return READER_OK;
}

// ── 目录 ────────────────────────────────────────────────────

struct pal_dir {
  DIR* dir = nullptr;
  std::string path;
};

pal_dir_t* pal_dir_open(const char* path) {
  if (path == nullptr) return nullptr;
  DIR* dir = ::opendir(path);
  if (dir == nullptr) return nullptr;
  auto* handle = new (std::nothrow) pal_dir;
  if (handle == nullptr) {
    ::closedir(dir);
    return nullptr;
  }
  handle->dir = dir;
  handle->path = path;
  return handle;
}

bool pal_dir_read(pal_dir_t* dir, pal_dir_entry_t* entry) {
  if (dir == nullptr || entry == nullptr) return false;
  for (;;) {
    struct dirent* item = ::readdir(dir->dir);
    if (item == nullptr) return false;
    std::strncpy(entry->name, item->d_name, sizeof(entry->name) - 1);
    entry->name[sizeof(entry->name) - 1] = '\0';
    struct stat st {};
    const std::string full = dir->path + "/" + item->d_name;
    if (::stat(full.c_str(), &st) != 0) {
      entry->size = 0;
      entry->is_dir = false;
      continue;
    }
    entry->size = static_cast<uint32_t>(st.st_size);
    entry->is_dir = S_ISDIR(st.st_mode);
    return true;
  }
}

void pal_dir_close(pal_dir_t* dir) {
  if (dir == nullptr) return;
  ::closedir(dir->dir);
  delete dir;
}

reader_err_t pal_dir_mkdir(const char* path) {
  if (path == nullptr) return READER_ERR_INVALID_ARG;
  if (path_is_dir(path)) return READER_FAIL;  // 与 FatFS 一致：已存在即失败
  return ::mkdir(path, 0775) == 0 ? READER_OK : READER_FAIL;
}

reader_err_t pal_dir_remove(const char* path) {
  if (path == nullptr) return READER_ERR_INVALID_ARG;
  return ::rmdir(path) == 0 ? READER_OK : READER_FAIL;
}

// ── 内存 ────────────────────────────────────────────────────

void* pal_psram_malloc(size_t size) { return std::malloc(size); }
void* pal_psram_zalloc(size_t size) { return std::calloc(1, size); }
void pal_psram_free(void* ptr) { std::free(ptr); }

void* pal_internal_malloc(size_t size) { return std::malloc(size); }
void* pal_internal_zalloc(size_t size) { return std::calloc(1, size); }
void pal_internal_free(void* ptr) { std::free(ptr); }

size_t pal_psram_free_size(void) { return 16u * 1024u * 1024u; }
size_t pal_psram_largest_free_block(void) { return 16u * 1024u * 1024u; }
size_t pal_internal_free_size(void) { return 256u * 1024u; }
size_t pal_internal_largest_free_block(void) { return 128u * 1024u; }

void pal_set_psram_reclaim_hook(pal_reclaim_hook_t hook) { (void)hook; }

// ── 时间 ────────────────────────────────────────────────────

int64_t pal_now_us(void) {
  struct timespec ts {};
  ::clock_gettime(CLOCK_MONOTONIC, &ts);
  return static_cast<int64_t>(ts.tv_sec) * 1000000 + ts.tv_nsec / 1000;
}

uint32_t pal_now_ms(void) {
  return static_cast<uint32_t>(pal_now_us() / 1000);
}

void pal_delay_ms(uint32_t ms) {
  struct timespec ts {};
  ts.tv_sec = static_cast<time_t>(ms / 1000);
  ts.tv_nsec = static_cast<long>(ms % 1000) * 1000000L;
  ::nanosleep(&ts, nullptr);
}

void pal_delay_us(uint32_t us) {
  struct timespec ts {};
  ts.tv_sec = static_cast<time_t>(us / 1000000);
  ts.tv_nsec = static_cast<long>(us % 1000000) * 1000L;
  ::nanosleep(&ts, nullptr);
}

}  // extern "C"
