#include "recent_files.h"

#include <algorithm>
#include <cstdio>
#include <vector>

#include "config.h"
#include "pal/pal_kv.h"

namespace reader::recent {
namespace {
constexpr char kNamespace[] = "recent";
constexpr char kCountKey[] = "count";

std::string key_for(size_t index) {
  char key[8]{};
  std::snprintf(key, sizeof(key), "p%02u", static_cast<unsigned>(index));
  return key;
}

reader_err_t read_count(size_t& count) {
  uint8_t value = 0;
  const reader_err_t result = pal_kv_get_u8(kNamespace, kCountKey, &value);
  if (result == READER_ERR_NOT_FOUND) {
    count = 0;
    return READER_OK;
  }
  if (result != READER_OK) return result;
  if (value > kMaxEntries) return READER_ERR_INVALID_SIZE;
  count = value;
  return READER_OK;
}

/* 路径以 blob（含结尾 NUL）保存；读回时截断成普通 C++ string，
 * 这样能和 Browser::refresh() 枚举出来的路径直接比较相等。 */
reader_err_t load_locked(std::vector<std::string>& paths) {
  size_t count = 0;
  reader_err_t result = read_count(count);
  if (result != READER_OK) return result;

  for (size_t i = 0; i < count; ++i) {
    char buffer[MAX_PATH_LEN];
    size_t size = sizeof(buffer);
    const reader_err_t got = pal_kv_get_blob(kNamespace, key_for(i).c_str(), buffer, &size);
    if (got == READER_OK) {
      if (size == 0 || size > sizeof(buffer)) return READER_ERR_INVALID_SIZE;
      buffer[sizeof(buffer) - 1] = 0;
      paths.emplace_back(buffer, size - 1);
    } else if (got != READER_ERR_NOT_FOUND) {
      return got;
    }
  }
  return READER_OK;
}

reader_err_t write_all(const std::vector<std::string>& paths) {
  /* 这里要写 count + 最多 kMaxEntries(10) 个键，共 11 次。
   * 用立即落盘的 pal_kv_set_* 会让 EasyFlash 整区提交 11 次，几乎必然触发
   * 全量 GC（日志里 recent.p00..p09 那串 "Moved the ENV"，一次 4 秒）。
   * 改成全部写进内存缓冲后统一 commit 一次。 */
  reader_err_t result =
      pal_kv_set_u8_deferred(kNamespace, kCountKey,
                             static_cast<uint8_t>(paths.size()));
  for (size_t i = 0; result == READER_OK && i < kMaxEntries; ++i) {
    const char* key = nullptr;
    char keybuf[8]{};
    std::snprintf(keybuf, sizeof(keybuf), "p%02u", static_cast<unsigned>(i));
    key = keybuf;
    if (i < paths.size()) {
      result = pal_kv_set_blob_deferred(kNamespace, key, paths[i].c_str(),
                                        paths[i].size() + 1);
    } else {
      /* 多余的槽位清掉，避免旧条目残留 */
      (void)pal_kv_erase_deferred(kNamespace, key);
    }
  }
  if (result != READER_OK) return result;
  return pal_kv_commit();
}

}  // namespace

reader_err_t record(const std::string& path) {
  // MAX_PATH_LEN also includes the trailing NUL when read back into the
  // fixed-size buffer in load_locked().
  if (path.empty() || path.size() >= MAX_PATH_LEN) return READER_ERR_INVALID_ARG;

  std::vector<std::string> paths;
  reader_err_t result = load_locked(paths);
  if (result != READER_OK) return result;

  if (!paths.empty() && paths.front() == path) return READER_OK;
  // Move to the front (most recently used); drop an existing duplicate first.
  paths.erase(std::remove(paths.begin(), paths.end(), path), paths.end());
  paths.insert(paths.begin(), path);
  if (paths.size() > kMaxEntries) paths.resize(kMaxEntries);

  return write_all(paths);
}

reader_err_t load(std::vector<std::string>& paths) {
  return load_locked(paths);
}

}  // namespace reader::recent
