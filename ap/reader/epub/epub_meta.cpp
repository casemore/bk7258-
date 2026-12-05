#include "epub_meta.h"

#include <cstdlib>
#include <algorithm>
#include <cstring>

#include "epub_common.h"

namespace reader::epub {
namespace {

constexpr uint64_t kFnvOffset = 14695981039346656037ull;
constexpr uint64_t kFnvPrime = 1099511628211ull;
constexpr char kMagic[4] = {'E', 'P', 'C', 'M'};
constexpr size_t kSampleBytes = 64 * 1024;
constexpr size_t kMinMetaSize = 56;

void append_u16(std::string& out, uint16_t value) {
  out.push_back(static_cast<char>(value & 0xff));
  out.push_back(static_cast<char>((value >> 8) & 0xff));
}

void append_u32(std::string& out, uint32_t value) {
  for (int shift = 0; shift < 32; shift += 8) {
    out.push_back(static_cast<char>((value >> shift) & 0xff));
  }
}

void append_u64(std::string& out, uint64_t value) {
  for (int shift = 0; shift < 64; shift += 8) {
    out.push_back(static_cast<char>((value >> shift) & 0xff));
  }
}

uint16_t read_u16(const uint8_t* p) {
  return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

uint32_t read_u32(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

uint64_t read_u64(const uint8_t* p) {
  uint64_t value = 0;
  for (int i = 7; i >= 0; --i) value = (value << 8) | p[i];
  return value;
}

}  // namespace

uint64_t fnv1a64_update(uint64_t hash, const void* data, size_t size) {
  const auto* bytes = static_cast<const uint8_t*>(data);
  for (size_t i = 0; i < size; ++i) {
    hash ^= bytes[i];
    hash *= kFnvPrime;
  }
  return hash;
}

uint64_t fnv1a64(std::string_view data) {
  return fnv1a64_update(kFnvOffset, data.data(), data.size());
}

uint64_t sample_hash(const ZipIo& io) {
  if (io.read_at == nullptr) return 0;
  uint8_t size_bytes[8];
  for (int i = 0; i < 8; ++i) {
    size_bytes[i] = static_cast<uint8_t>((io.size >> (i * 8)) & 0xff);
  }
  uint64_t hash = fnv1a64_update(kFnvOffset, size_bytes, sizeof(size_bytes));

  constexpr size_t kBufferSize = 4096;
#ifdef READER_PLATFORM_BK
  auto* buffer = static_cast<uint8_t*>(pal_psram_malloc(kBufferSize));
  if (buffer == nullptr) buffer = static_cast<uint8_t*>(pal_internal_malloc(kBufferSize));
#else
  auto* buffer = static_cast<uint8_t*>(std::malloc(kBufferSize));
#endif
  if (buffer == nullptr) return 0;
  auto feed = [&](uint64_t offset, uint64_t length) -> bool {
    while (length != 0) {
      const size_t want = static_cast<size_t>(std::min<uint64_t>(length, kBufferSize));
      if (zip_read(io, offset, buffer, want) != want) return false;
      hash = fnv1a64_update(hash, buffer, want);
      offset += want;
      length -= want;
    }
    return true;
  };

  const bool ok = io.size <= 2 * kSampleBytes
                      ? feed(0, io.size)
                      : (feed(0, kSampleBytes) && feed(io.size - kSampleBytes, kSampleBytes));
#ifdef READER_PLATFORM_BK
  pal_psram_free(buffer);
#else
  std::free(buffer);
#endif
  return ok ? hash : 0;
}

bool encode_meta(const CacheMeta& meta, std::string& out) {
  if (meta.images.size() > kMaxImages) return false;
  out.clear();
  out.reserve(64 + meta.images.size() * 32);
  out.append(kMagic, sizeof(kMagic));
  append_u16(out, kMetaFormatVersion);
  append_u16(out, 0);
  append_u32(out, meta.extractor_version);
  append_u64(out, meta.source_size);
  append_u64(out, meta.source_mtime);
  append_u64(out, meta.source_sample_hash);
  append_u64(out, meta.text_size);
  append_u32(out, static_cast<uint32_t>(meta.images.size()));
  append_u32(out, 0);
  for (const auto& image : meta.images) {
    if (image.name.empty() || image.name.size() > kMaxZipNameBytes) return false;
    out.push_back(static_cast<char>(image.kind));
    out.push_back(0);
    append_u16(out, static_cast<uint16_t>(image.name.size()));
    append_u32(out, image.width);
    append_u32(out, image.height);
    append_u32(out, image.file_size);
    out.append(image.name.data(), image.name.size());
  }
  const uint32_t crc = crc32_update(0, out.data(), out.size());
  append_u32(out, crc);
  return true;
}

bool decode_meta(std::string_view bytes, CacheMeta& out) {
  if (bytes.size() < kMinMetaSize) return false;
  const auto* data = reinterpret_cast<const uint8_t*>(bytes.data());
  const size_t body_size = bytes.size() - 4;
  if (read_u32(data + body_size) != crc32_update(0, data, body_size)) return false;
  if (std::memcmp(data, kMagic, sizeof(kMagic)) != 0) return false;
  if (read_u16(data + 4) != kMetaFormatVersion) return false;

  CacheMeta meta;
  meta.extractor_version = read_u32(data + 8);
  meta.source_size = read_u64(data + 12);
  meta.source_mtime = read_u64(data + 20);
  meta.source_sample_hash = read_u64(data + 28);
  meta.text_size = read_u64(data + 36);
  const uint32_t image_count = read_u32(data + 44);
  if (image_count > kMaxImages) return false;

  size_t cursor = 52;
  meta.images.reserve(image_count);
  for (uint32_t i = 0; i < image_count; ++i) {
    if (cursor + 16 > body_size) return false;
    ImageMeta image;
    image.kind = data[cursor];
    const uint16_t name_length = read_u16(data + cursor + 2);
    image.width = read_u32(data + cursor + 4);
    image.height = read_u32(data + cursor + 8);
    image.file_size = read_u32(data + cursor + 12);
    cursor += 16;
    if (image.kind != kImageJpeg && image.kind != kImageBmp) return false;
    if (name_length == 0 || name_length > kMaxZipNameBytes || cursor + name_length > body_size) {
      return false;
    }
    image.name.assign(reinterpret_cast<const char*>(data + cursor), name_length);
    cursor += name_length;
    meta.images.push_back(std::move(image));
  }
  if (cursor != body_size) return false;
  out = std::move(meta);
  return true;
}

}  // namespace reader::epub
