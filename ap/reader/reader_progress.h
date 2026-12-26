#pragma once

#include "pal/pal_err.h"

#include <cstdint>
#include <string>


namespace reader::progress {

struct Summary {
  uint32_t page = 0;  // one-based, zero for legacy records
  uint32_t pages = 0;
  char chapter[48]{};
  int percent() const {
    if (!page || !pages || page > pages) return -1;
    if (page == pages) return 100;
    const auto pct = static_cast<int>((uint64_t(page) * 100 + pages / 2) / pages);
    return pct == 100 ? 99 : pct;
  }
};

void release_cache();
reader_err_t load(const std::string& path, uint64_t& offset, bool& found, Summary* summary = nullptr);
reader_err_t save(const std::string& path, uint64_t offset, const Summary& summary = {});

}  // namespace reader::progress
