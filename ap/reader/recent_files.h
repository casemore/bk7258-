#pragma once

#include "pal/pal_err.h"

#include <cstddef>
#include <string>
#include <vector>


namespace reader::recent {

constexpr size_t kMaxEntries = 10;

reader_err_t record(const std::string& path);
reader_err_t load(std::vector<std::string>& paths);

}  // namespace reader::recent