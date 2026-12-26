#include "reader_progress.h"

#include <cstdint>
#include <cstdio>
#include <cstring>

#include "config.h"
#include "pal/pal_kv.h"

namespace reader::progress {
namespace {
constexpr char kNamespace[] = "progress";
constexpr char kCountKey[] = "count";

struct Record {
  uint64_t path_hash = 0;
  uint64_t offset = 0;
  Summary summary{};
};

std::string key_for(size_t index) {
  // 沿用 ESP 版的 "p00".."p63" 键名，方便日后做数据迁移对照。
  const unsigned slot = static_cast<unsigned>(
      index < PROGRESS_MAX_BOOKMARKS ? index : PROGRESS_MAX_BOOKMARKS);
  char key[8]{};
  std::snprintf(key, sizeof(key), "p%02u", slot);
  return key;
}

uint64_t hash_path(const std::string& path) {
  // FNV-1a 64：不能存全路径（EasyFlash 容量有限），只存哈希 + 偏移。
  uint64_t hash = 1469598103934665603ULL;
  for (const unsigned char byte : path) {
    hash ^= byte;
    hash *= 1099511628211ULL;
  }
  return hash;
}

reader_err_t read_count(size_t& count) {
  uint8_t value = 0;
  const reader_err_t result = pal_kv_get_u8(kNamespace, kCountKey, &value);
  if (result == READER_ERR_NOT_FOUND) {
    count = 0;
    return READER_OK;
  }
  if (result != READER_OK) return result;
  if (value > PROGRESS_MAX_BOOKMARKS) return READER_ERR_INVALID_SIZE;
  count = value;
  return READER_OK;
}

bool read_record(size_t index, Record& record) {
  size_t size = sizeof(record);
  return pal_kv_get_blob(kNamespace, key_for(index).c_str(), &record, &size) == READER_OK &&
         (size == sizeof(record) || size == offsetof(Record, summary));
}

/* 只写缓冲；提交由 save() 统一做一次。 */
reader_err_t write_record(size_t index, const Record& record) {
  return pal_kv_set_blob_deferred(kNamespace, key_for(index).c_str(), &record,
                                  sizeof(record));
}

}  // namespace

reader_err_t load(const std::string& path, uint64_t& offset, bool& found, Summary* summary) {
  found = false;
  size_t count = 0;
  reader_err_t result = read_count(count);
  if (result != READER_OK) return result;
  if (count == 0) return READER_OK;

  const uint64_t wanted = hash_path(path);
  for (size_t i = 0; i < count; ++i) {
    Record record;
    if (!read_record(i, record)) continue;
    if (record.path_hash == wanted) {
      offset = record.offset;
      found = true;
      if (summary) {
        *summary = record.summary;
        summary->chapter[sizeof(summary->chapter) - 1] = 0;
      }
      return READER_OK;
    }
  }
  return READER_OK;
}

reader_err_t save(const std::string& path, uint64_t offset, const Summary& summary) {
  size_t count = 0;
  reader_err_t result = read_count(count);
  if (result != READER_OK) return result;

  const uint64_t wanted = hash_path(path);

  /* 已有记录：原地更新 */
  for (size_t i = 0; i < count; ++i) {
    Record record;
    if (!read_record(i, record)) continue;
    if (record.path_hash == wanted) {
      if (record.offset == offset && !std::memcmp(&record.summary, &summary, sizeof(summary)))
        return READER_OK;
      record.summary = summary;
      record.offset = offset;
      const reader_err_t wrote = write_record(i, record);
      if (wrote != READER_OK) return wrote;
      return pal_kv_commit();
    }
  }

  /* 新书：最多保留 PROGRESS_MAX_BOOKMARKS 本，满了就覆盖最后一条（LRU） */
  size_t slot = count;
  if (slot >= PROGRESS_MAX_BOOKMARKS) {
    slot = PROGRESS_MAX_BOOKMARKS - 1;
  } else {
    result = pal_kv_set_u8_deferred(kNamespace, kCountKey,
                                    static_cast<uint8_t>(count + 1));
    if (result != READER_OK) return result;
  }

  Record record;
  record.path_hash = wanted;
  record.summary = summary;
  record.offset = offset;
  const reader_err_t wrote = write_record(slot, record);
  if (wrote != READER_OK) return wrote;
  /* count 和 pNN 一起提交：原来这是两次整区提交。 */
  return pal_kv_commit();
}

}  // namespace reader::progress
