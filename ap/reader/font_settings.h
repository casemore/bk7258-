#pragma once

#include "pal/pal_err.h"

#include <cstddef>
#include <cstdint>

#include "reader_font.h"

namespace reader::font::settings {

// Load font face and size from NVS.
// If not set, defaults are Face::Serif and 32.
reader_err_t load(Face& face, uint8_t& size);

// Save font face and size to NVS.
reader_err_t save(Face face, uint8_t size);

// Persistent SD font basename. Empty selects the embedded fallback.
reader_err_t load_sd_font(char* name, size_t capacity);
reader_err_t save_sd_font(const char* name);

}  // namespace reader::font::settings