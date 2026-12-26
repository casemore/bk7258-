#pragma once

#include <string>
#include <string_view>

#include "epub_common.h"

namespace reader::epub {

struct CacheMeta;

struct CachePaths {
  std::string dir;       // /sdcard/.reader_cache/<16 hex>
  std::string temp_dir;  // dir + ".tmp"
  std::string text;      // dir/content.etxt
  std::string meta;      // dir/meta.bin
  std::string source;    // original .epub path
};

struct CacheInfo {
  CachePaths paths;
  // True when a valid cache already existed. False means this call built it,
  // so the caller should ignore saved reading progress (the text may have
  // changed) and start at page 0.
  bool fresh = false;
};

Status cache_paths(std::string_view epub, CachePaths& paths);

// Checks meta.bin, the source sample hash and every cached file. Returns Ok
// with fresh=false when the cache is missing/stale (the caller rebuilds);
// errors are only I/O/status-level failures.
Status inspect_cache(const CachePaths& paths, bool& fresh, CacheMeta* fresh_meta = nullptr);

// Extracts text and images into paths.temp_dir and atomically replaces
// paths.dir. On failure the old cache is kept and temp_dir is removed.
Status build_cache(const CachePaths& paths, std::string& detail);

// Read only OPF and the declared cover. Does not rebuild the text or modify
// its RIDX. The caller removes the temporary cover after making a thumbnail.
struct ListingCover {
  std::string path;
  uint8_t kind = 0;
};
Status prepare_listing(const CachePaths& paths, ListingCover& cover);

// cache_paths + inspect + build. `info.fresh` reports whether an existing
// cache was reused.
// fresh_meta receives the already verified metadata on hits only. On a miss
// before_build runs once, before extraction starts.
Status ensure_cache(const char* epub, CacheInfo& info, std::string& detail,
                    void (*before_build)() = nullptr, CacheMeta* fresh_meta = nullptr);

}  // namespace reader::epub
