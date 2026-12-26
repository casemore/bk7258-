#include "reader_progress.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <new>

#include "config.h"
#include "pal/pal_mem.h"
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

// UI task owns progress. Cache successful reads lazily, including legacy
// records. A failed allocation simply leaves the KV path in use.
struct Cache {
  Record records[PROGRESS_MAX_BOOKMARKS];
  bool valid[PROGRESS_MAX_BOOKMARKS]{};
  size_t count = 0;
};
Cache* cache = nullptr;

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
  if (cache) {
    count = cache->count;
    return READER_OK;
  }
  uint8_t value = 0;
  const reader_err_t result = pal_kv_get_u8(kNamespace, kCountKey, &value);
  if (result == READER_ERR_NOT_FOUND) {
    count = 0;
    return READER_OK;
  }
  if (result != READER_OK) return result;
  if (value > PROGRESS_MAX_BOOKMARKS) return READER_ERR_INVALID_SIZE;
  count = value;
  if (count) {
    if (void* storage = pal_psram_malloc(sizeof(Cache))) {
      cache = new (storage) Cache{};
      cache->count = count;
    }
  }
  return READER_OK;
}

bool read_record(size_t index, Record& record) {
  if (cache && cache->valid[index]) {
    record = cache->records[index];
    return true;
  }
  size_t size = sizeof(record);
  if (pal_kv_get_blob(kNamespace, key_for(index).c_str(), &record, &size) != READER_OK ||
      (size != sizeof(record) && size != offsetof(Record, summary))) return false;
  if (cache) {
    cache->records[index] = record;
    cache->valid[index] = true;
  }
  return true;
}

reader_err_t write_record(size_t index, const Record& record) {
  auto result = pal_kv_set_blob_deferred(kNamespace, key_for(index).c_str(), &record,
                                          sizeof(record));
  if (result == READER_OK) result = pal_kv_commit();
  if (result != READER_OK) {
    release_cache();
  } else if (cache) {
    cache->records[index] = record;
    cache->valid[index] = true;
    if (index >= cache->count) cache->count = index + 1;
  }
  return result;
}

}  // namespace

void release_cache() {
  if (cache) {
    cache->~Cache();
    pal_psram_free(cache);
    cache = nullptr;
  }
}

reader_err_t load(const std::string& path, uint64_t& offset, bool& found, Summary* summary) {
  found = false;
  size_t count = 0;
  reader_err_t result = read_count(count);
  if (result != READER_OK) return result;
  if (count == 0) return READER_OK;

  const uint64_t wanted = hash_path(path);
  for (size_t i = 0; i < count; ++i) {
    if (cache && cache->valid[i] && cache->records[i].path_hash != wanted) continue;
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
    if (cache && cache->valid[i] && cache->records[i].path_hash != wanted) continue;
    Record record;
    if (!read_record(i, record)) continue;
    if (record.path_hash == wanted) {
      if (record.offset == offset && !std::memcmp(&record.summary, &summary, sizeof(summary)))
        return READER_OK;
      record.summary = summary;
      record.offset = offset;
      return write_record(i, record);
    }
  }

  /* 新书：最多保留 PROGRESS_MAX_BOOKMARKS 本，满了就覆盖最后一条 */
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
  return write_record(slot, record);
}

}  // namespace reader::progress
