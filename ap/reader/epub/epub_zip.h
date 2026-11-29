#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "epub_common.h"

namespace reader::epub {

// Positional access to the EPUB (a ZIP file). EPUB opens the book from SD and
// extraction may read nested entries while an XHTML document is streaming, so
// every read is an explicit offset: no shared FILE* position.
struct ZipIo {
  void* ctx = nullptr;
  // Reads exactly `size` bytes at `offset`; returns the number of bytes read.
  // A short count is treated as a damaged archive.
  size_t (*read_at)(void* ctx, uint64_t offset, void* dst, size_t size) = nullptr;
  uint64_t size = 0;
};

struct ZipEntry {
  uint32_t name_offset = 0;  // into ZipArchive::names_
  uint16_t name_length = 0;
  uint16_t method = 0;       // 0 = store, 8 = deflate
  uint16_t flags = 0;
  uint32_t crc = 0;
  uint32_t compressed_size = 0;
  uint32_t uncompressed_size = 0;
  uint32_t local_offset = 0;
};

using ZipSink = bool (*)(void* ctx, const uint8_t* data, size_t size);

// Positional full read helper shared with the inflater. Returns bytes read.
size_t zip_read(const ZipIo& io, uint64_t offset, void* dst, size_t size);

// Validates the local file header and returns the offset of its payload.
Status zip_entry_data_offset(const ZipIo& io, const ZipEntry& entry, uint64_t& data_offset);

// Defined in epub_inflate.cpp (tinfl).
Status inflate_entry(const ZipIo& io, const ZipEntry& entry, ZipSink sink,
                     void* ctx, bool verify);

class ZipArchive {
 public:
  // Parses the end-of-central-directory record and the central directory.
  Status open(const ZipIo& io);

  const ZipEntry* find(std::string_view name) const;
  std::string_view entry_name(const ZipEntry& entry) const;
  const std::vector<ZipEntry, PsramAllocator<ZipEntry>>& entries() const { return entries_; }
  bool empty() const { return entries_.empty(); }

  // Streams the entry payload. With verify=true the CRC and uncompressed size
  // are checked; a mismatch returns BadZip. A sink returning false aborts with
  // Status::Aborted.
  Status stream(const ZipEntry& entry, ZipSink sink, void* ctx, bool verify = true) const;

  // Reads the whole entry, refusing to exceed `cap` bytes.
  Status read_all(const ZipEntry& entry, String& out, size_t cap) const;

  // Reads at most `size` leading bytes. Useful for sniffing an image header
  // without decompressing the whole file.
  Status read_prefix(const ZipEntry& entry, uint8_t* dst, size_t size, size_t& got) const;

 private:
  Status stream_store(const ZipEntry& entry, ZipSink sink, void* ctx, bool verify) const;

  ZipIo io_;
  std::vector<ZipEntry, PsramAllocator<ZipEntry>> entries_;
  String names_;
};

}  // namespace reader::epub
