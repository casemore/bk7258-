#include "reader_index.h"

#include <algorithm>
#include <cstring>

namespace reader::text::index_format {
namespace {

void put16(uint8_t* p, uint16_t value) { p[0] = value; p[1] = value >> 8; }
void put32(uint8_t* p, uint32_t value) { for (int i = 0; i < 4; ++i) p[i] = value >> (i * 8); }
void put64(uint8_t* p, uint64_t value) { for (int i = 0; i < 8; ++i) p[i] = value >> (i * 8); }
uint16_t get16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
uint32_t get32(const uint8_t* p) { uint32_t v = 0; for (int i = 0; i < 4; ++i) v |= static_cast<uint32_t>(p[i]) << (i * 8); return v; }
uint64_t get64(const uint8_t* p) { uint64_t v = 0; for (int i = 0; i < 8; ++i) v |= static_cast<uint64_t>(p[i]) << (i * 8); return v; }

}  // namespace

uint32_t crc32(const uint8_t* data, size_t size) {
  uint32_t crc = 0xffffffffu;
  while (size-- != 0) {
    crc ^= *data++;
    for (int bit = 0; bit < 8; ++bit) crc = (crc >> 1) ^ (0xedb88320u & -(crc & 1));
  }
  return ~crc;
}

uint64_t layout_signature(int width, int height, int line_height,
                          int font_size, int tab_columns, uint32_t font_glyph_count,
                          uint32_t encoding, uint32_t font_metrics_hash) {
  uint64_t value = 1469598103934665603ULL;
  // kPaginationVersion is mixed in last so that a change to the pagination
  // rules alone invalidates every cached index, even when the geometry and
  // font metrics are identical.
  const uint32_t fields[] = {static_cast<uint32_t>(width), static_cast<uint32_t>(height),
                             static_cast<uint32_t>(line_height), static_cast<uint32_t>(font_size),
                             static_cast<uint32_t>(tab_columns), font_glyph_count, encoding,
                             font_metrics_hash, kPaginationVersion};
  for (uint32_t field : fields) {
    for (int i = 0; i < 4; ++i) { value ^= static_cast<uint8_t>(field >> (i * 8)); value *= 1099511628211ULL; }
  }
  return value;
}

bool encode(const Metadata& metadata, const OffsetVector& offsets,
            const std::vector<ChapterRecord>& chapters,
            std::vector<uint8_t>& bytes) {
  if (offsets.empty() || offsets.size() > UINT32_MAX) return false;
  const size_t body_size = offsets.size() * sizeof(uint64_t);
  bytes.assign(kHeaderSize + body_size, 0);
  put32(bytes.data(), kMagic);
  put16(bytes.data() + 4, kVersion);
  put16(bytes.data() + 6, kHeaderSize);
  put64(bytes.data() + 8, metadata.file_size);
  put64(bytes.data() + 16, metadata.modified_time);
  put64(bytes.data() + 24, metadata.layout_signature);
  put32(bytes.data() + 32, static_cast<uint32_t>(offsets.size()));
  for (size_t i = 0; i < offsets.size(); ++i) put64(bytes.data() + kHeaderSize + i * 8, offsets[i]);

  // Append chapter data after page offsets
  if (!chapters.empty()) {
    // Calculate chapter section size: count(4) + sum(offset(8) + title_len(2) + title_bytes)
    const size_t chapter_section_size = chapters.size() * (sizeof(uint64_t) + sizeof(uint16_t));
    size_t title_total = 0;
    for (const auto& ch : chapters) title_total += ch.title.size();
    bytes.resize(bytes.size() + sizeof(uint32_t) + chapter_section_size + title_total);

    uint8_t* p = bytes.data() + kHeaderSize + body_size;
    put32(p, static_cast<uint32_t>(chapters.size()));
    p += sizeof(uint32_t);
    for (const auto& ch : chapters) {
      put64(p, ch.offset);
      p += sizeof(uint64_t);
      put16(p, static_cast<uint16_t>(ch.title.size()));
      p += sizeof(uint16_t);
      std::memcpy(p, ch.title.data(), ch.title.size());
      p += ch.title.size();
    }
  }

  // CRC covers everything after header (page offsets + chapter data)
  const size_t total_body = bytes.size() - kHeaderSize;
  put32(bytes.data() + 36, crc32(bytes.data() + kHeaderSize, total_body));
  return true;
}

bool header_matches(const uint8_t* bytes, size_t size, const Metadata& expected) {
  if (bytes == nullptr || size < kHeaderSize) return false;
  return get32(bytes) == kMagic && get16(bytes + 4) == kVersion &&
         get16(bytes + 6) == kHeaderSize && get64(bytes + 8) == expected.file_size &&
         get64(bytes + 16) == expected.modified_time &&
         get64(bytes + 24) == expected.layout_signature;
}

bool decode(const uint8_t* bytes, size_t size, const Metadata& expected,
            OffsetVector& offsets,
            std::vector<ChapterRecord>& chapters) {
  if (!header_matches(bytes, size, expected)) return false;
  const uint32_t count = get32(bytes + 32);
  const size_t body_size = static_cast<size_t>(count) * 8;
  if (count == 0 || size < kHeaderSize + body_size) return false;

  // CRC covers everything after header
  const size_t total_body = size - kHeaderSize;
  if (crc32(bytes + kHeaderSize, total_body) != get32(bytes + 36)) return false;

  offsets.resize(count);
  for (uint32_t i = 0; i < count; ++i) offsets[i] = get64(bytes + kHeaderSize + i * 8);

  chapters.clear();
  const size_t after_offsets = kHeaderSize + body_size;
  if (size > after_offsets + sizeof(uint32_t)) {
    const uint32_t chapter_count = get32(bytes + after_offsets);
    size_t chapter_pos = after_offsets + sizeof(uint32_t);
    chapters.reserve(chapter_count);
    for (uint32_t i = 0; i < chapter_count; ++i) {
      if (chapter_pos + sizeof(uint64_t) + sizeof(uint16_t) > size) {
        chapters.clear();
        return false;
      }
      const uint64_t ch_offset = get64(bytes + chapter_pos);
      chapter_pos += sizeof(uint64_t);
      const uint16_t title_len = get16(bytes + chapter_pos);
      chapter_pos += sizeof(uint16_t);
      if (title_len == 0 || chapter_pos + title_len > size) {
        chapters.clear();
        return false;
      }
      chapters.push_back({ch_offset, std::string(reinterpret_cast<const char*>(bytes + chapter_pos), title_len)});
      chapter_pos += title_len;
    }
  }
  return true;
}

void insert_chapter_breaks(OffsetVector& offsets,
                           const std::vector<uint64_t>& chapter_offsets) {
  if (offsets.empty() || chapter_offsets.empty() ||
      !std::is_sorted(chapter_offsets.begin(), chapter_offsets.end())) return;

  // First select breaks while offsets still contains only dense page starts.
  // Do not copy offsets: a large book's index can consume all remaining PSRAM
  // while the SD font and index pipeline buffers are resident.
  std::vector<uint64_t> breaks;
  breaks.reserve(chapter_offsets.size());
  size_t last_broken_page = static_cast<size_t>(-1);

  for (size_t i = 0; i < chapter_offsets.size(); ++i) {
    const uint64_t off = chapter_offsets[i];
    const auto it = std::upper_bound(offsets.begin(), offsets.end(), off);
    const size_t page = it == offsets.begin()
        ? 0 : static_cast<size_t>(it - offsets.begin() - 1);

    // Already at a page boundary (including the first page at offset 0).
    if (offsets[page] == off) continue;
    // BOM-adjacent opening title: first chapter within a few bytes of the
    // file start (UTF-8 BOM + title at byte 3, UTF-16 BOM at byte 2) would
    // otherwise produce an empty first page holding only the BOM.
    if (i == 0 && page == 0 && off < 8) continue;
    // Sorted chapter offsets produce nondecreasing page numbers. Group titles
    // in the same dense page without allocating a page-sized bitmap.
    if (page == last_broken_page) continue;

    breaks.push_back(off);
    last_broken_page = page;
  }

  // Insert the chapter boundaries. Every boundary produced by the layout pass
  // must be kept: the reader displays page N by laying out
  // [offsets[N], offsets[N + 1]) again, so dropping the dense boundary that
  // follows a chapter start truncates that page to whatever fits between the
  // title and the old boundary and silently skips the remaining text.
  // The chapter page is at most one dense page long, which is one screen.
  for (uint64_t off : breaks) {
    const auto pos = std::upper_bound(offsets.begin(), offsets.end(), off);
    if (pos == offsets.begin() || *(pos - 1) != off) offsets.insert(pos, off);
  }
}

}  // namespace reader::text::index_format