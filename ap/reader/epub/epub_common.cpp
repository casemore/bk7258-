#include "epub_common.h"

namespace reader::epub {
namespace {

// Built on first use. run_cache_epub.cpp is the only task that extracts, and
// host tests are single-threaded, so no locking is needed.
uint32_t* crc_table() {
  static uint32_t table[256];
  static bool ready = false;
  if (!ready) {
    for (uint32_t i = 0; i < 256; ++i) {
      uint32_t value = i;
      for (int bit = 0; bit < 8; ++bit) {
        value = (value & 1) ? (0xedb88320u ^ (value >> 1)) : (value >> 1);
      }
      table[i] = value;
    }
    ready = true;
  }
  return table;
}

}  // namespace

uint32_t crc32_update(uint32_t crc, const void* data, size_t size) {
  const uint32_t* table = crc_table();
  const auto* bytes = static_cast<const uint8_t*>(data);
  crc = ~crc;
  for (size_t i = 0; i < size; ++i) {
    crc = table[(crc ^ bytes[i]) & 0xff] ^ (crc >> 8);
  }
  return ~crc;
}

}  // namespace reader::epub
