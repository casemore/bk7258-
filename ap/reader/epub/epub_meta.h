#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "epub_zip.h"

namespace reader::epub {

constexpr uint16_t kMetaFormatVersion = 1;
constexpr uint8_t kImageJpeg = 1;
constexpr uint8_t kImageBmp = 2;

struct ImageMeta {
  uint8_t kind = 0;  // kImageJpeg or kImageBmp
  uint32_t width = 0;
  uint32_t height = 0;
  uint32_t file_size = 0;
  String name;  // img_<n>.jpg / img_<n>.bmp
};

// Cache freshness data. The cache directory itself is keyed only by the EPUB
// path, so this is what detects a replaced book.
struct CacheMeta {
  uint32_t extractor_version = 0;
  uint64_t source_size = 0;
  uint64_t source_mtime = 0;
  uint64_t source_sample_hash = 0;
  uint64_t text_size = 0;
  std::vector<ImageMeta, PsramAllocator<ImageMeta>> images;
};

uint64_t fnv1a64(std::string_view data);
uint64_t fnv1a64_update(uint64_t hash, const void* data, size_t size);

// Hash of the source EPUB: size plus the first and last 64 KiB (whole file when
// small). Returns 0 if the file cannot be read.
uint64_t sample_hash(const ZipIo& io);

// Serialises/parses meta.bin. The format is little-endian and CRC-protected so
// a torn write is detected instead of trusted.
bool encode_meta(const CacheMeta& meta, std::string& out);
bool decode_meta(std::string_view bytes, CacheMeta& out);

}  // namespace reader::epub
