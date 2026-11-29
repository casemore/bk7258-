#pragma once

#include "pal/pal_err.h"

#include <cstdint>
#include <string>


namespace reader::progress {

reader_err_t load(const std::string& path, uint64_t& offset, bool& found);
reader_err_t save(const std::string& path, uint64_t offset);

}  // namespace reader::progress
