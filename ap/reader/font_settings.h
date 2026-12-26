#pragma once

#include "pal/pal_err.h"

#include <cstddef>
#include <cstdint>

#include "reader_font.h"

namespace reader::font::settings {

// Load font face and size from NVS.
// If not set, defaults are Face::Serif and 32.
reader_err_t load(Face& face, uint8_t& size);

// Persist the selected file together with the preferred native size.
reader_err_t save(Face face, uint8_t size, const char* sd_name);

// An empty name selects the embedded face. NOT_FOUND means no preference yet.
reader_err_t load_sd_font(char* name, size_t capacity);

}  // namespace reader::font::settings
