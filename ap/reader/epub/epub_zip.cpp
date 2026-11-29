#include "epub_zip.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <string>

#ifdef READER_PLATFORM_BK
#include "pal/pal_mem.h"
#endif

namespace reader::epub {
namespace {

constexpr uint32_t kEocdSignature = 0x06054b50;
constexpr uint32_t kCentralSignature = 0x02014b50;
constexpr uint32_t kLocalSignature = 0x04034b50;
constexpr size_t kEocdMaxSize = 22 + 65535;
constexpr size_t kCopyChunk = 16 * 1024;
constexpr size_t kMaxNameArena = 1024 * 1024;

uint16_t le16(const uint8_t* p) {
  return static_cast<uint16_t>(p[0]) | (static_cast<uint16_t>(p[1]) << 8);
}

uint32_t le32(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}

// Temporary heap block, preferably in PSRAM on the device: a 64 KiB EOCD
// window and 16 KiB copy buffers must not come out of the small internal heap.
class TempBuffer {
 public:
  TempBuffer() = default;
  TempBuffer(const TempBuffer&) = delete;
  TempBuffer& operator=(const TempBuffer&) = delete;
  ~TempBuffer() { release(); }

  bool resize(size_t size) {
    release();
    if (size == 0) return true;
#ifdef READER_PLATFORM_BK
    data_ = static_cast<uint8_t*>(pal_psram_malloc(size));
    if (data_ == nullptr) data_ = static_cast<uint8_t*>(pal_internal_malloc(size));
#else
    data_ = static_cast<uint8_t*>(std::malloc(size));
#endif
    if (data_ == nullptr) return false;
    size_ = size;
    return true;
  }

  void release() {
    if (data_ != nullptr) {
#ifdef READER_PLATFORM_BK
      // pal_psram_free()/pal_internal_free() 都归结到 os_free()。
      pal_psram_free(data_);
#else
      std::free(data_);
#endif
    }
    data_ = nullptr;
    size_ = 0;
  }

  uint8_t* data() { return data_; }
  size_t size() const { return size_; }

 private:
  uint8_t* data_ = nullptr;
  size_t size_ = 0;
};

// Rejects absolute names and names that escape the archive root. Returns false
// for unsafe names; the caller skips the entry.
bool normalize_name(std::string& name) {
  for (char& ch : name) {
    if (ch == '\\') ch = '/';
  }
  if (!name.empty() && name.front() == '/') return false;  // absolute
  std::string normalized;
  normalized.reserve(name.size());
  size_t start = 0;
  while (start <= name.size()) {
    const size_t slash = name.find('/', start);
    const size_t end = slash == std::string::npos ? name.size() : slash;
    const std::string_view segment(name.data() + start, end - start);
    if (segment.empty() || segment == ".") {
      // collapse empty segments
    } else if (segment == "..") {
      const size_t last = normalized.rfind('/');
      if (last == std::string::npos) return false;  // escapes the root
      normalized.resize(last);
    } else {
      if (!normalized.empty()) normalized.push_back('/');
      normalized.append(segment);
    }
    if (slash == std::string::npos) break;
    start = slash + 1;
  }
  if (normalized.empty()) return false;
  name = std::move(normalized);
  return true;
}

struct ReadAllContext {
  String* out = nullptr;
  size_t cap = 0;
  bool overflow = false;
};

bool read_all_sink(void* raw, const uint8_t* data, size_t size) {
  auto* context = static_cast<ReadAllContext*>(raw);
  if (context->out->size() + size > context->cap) {
    context->overflow = true;
    return false;
  }
  context->out->append(reinterpret_cast<const char*>(data), size);
  return true;
}

struct PrefixContext {
  uint8_t* dst = nullptr;
  size_t size = 0;
  size_t got = 0;
};

bool prefix_sink(void* raw, const uint8_t* data, size_t size) {
  auto* context = static_cast<PrefixContext*>(raw);
  const size_t room = context->size - context->got;
  const size_t take = std::min(room, size);
  if (take != 0) std::memcpy(context->dst + context->got, data, take);
  context->got += take;
  // Stop as soon as the requested prefix is complete; more input is wasted.
  return context->got < context->size;
}

}  // namespace

size_t zip_read(const ZipIo& io, uint64_t offset, void* dst, size_t size) {
  if (io.read_at == nullptr || offset > io.size) return 0;
  const size_t available = static_cast<size_t>(std::min<uint64_t>(size, io.size - offset));
  if (available == 0) return 0;
  return io.read_at(io.ctx, offset, dst, available);
}

Status zip_entry_data_offset(const ZipIo& io, const ZipEntry& entry, uint64_t& data_offset) {
  if (static_cast<uint64_t>(entry.local_offset) > io.size) return Status::BadZip;
  uint8_t header[30];
  if (zip_read(io, entry.local_offset, header, sizeof(header)) != sizeof(header)) {
    return Status::BadZip;
  }
  if (le32(header) != kLocalSignature) return Status::BadZip;
  const uint16_t name_length = le16(header + 26);
  const uint16_t extra_length = le16(header + 28);
  const uint64_t offset = static_cast<uint64_t>(entry.local_offset) + 30 + name_length + extra_length;
  if (offset > io.size || entry.compressed_size > io.size - offset) return Status::BadZip;
  data_offset = offset;
  return Status::Ok;
}

Status ZipArchive::open(const ZipIo& io) {
  io_ = io;
  entries_.clear();
  names_.clear();
  if (io.read_at == nullptr || io.size < 22) return Status::NotEpub;

  const size_t tail_size = static_cast<size_t>(std::min<uint64_t>(io.size, kEocdMaxSize));
  TempBuffer tail;
  if (!tail.resize(tail_size)) return Status::NoMemory;
  if (zip_read(io, io.size - tail_size, tail.data(), tail_size) != tail_size) {
    return Status::BadZip;
  }
  const uint8_t* bytes = tail.data();
  size_t eocd = tail_size;
  for (size_t i = tail_size; i-- > 0;) {
    if (i + 22 > tail_size || le32(bytes + i) != kEocdSignature) continue;
    const uint16_t comment_length = le16(bytes + i + 20);
    if (i + 22 + comment_length != tail_size) continue;
    eocd = i;
    break;
  }
  if (eocd == tail_size) return Status::BadZip;

  const uint8_t* record = bytes + eocd;
  const uint16_t disk = le16(record + 4);
  const uint16_t central_disk = le16(record + 6);
  const uint16_t disk_entries = le16(record + 8);
  const uint16_t total_entries = le16(record + 10);
  const uint32_t central_size = le32(record + 12);
  const uint32_t central_offset = le32(record + 16);
  if (disk != 0 || central_disk != 0 || disk_entries != total_entries) {
    return Status::BadZip;  // multi-disk archives are not EPUBs
  }
  if (total_entries == 0xffff || central_size == 0xffffffffu ||
      central_offset == 0xffffffffu) {
    return Status::Unsupported;  // ZIP64
  }
  if (total_entries > kMaxZipEntries) return Status::TooLarge;
  if (central_offset > io.size || central_size > io.size - central_offset) {
    return Status::BadZip;
  }

  const uint64_t central_end = static_cast<uint64_t>(central_offset) + central_size;
  uint64_t position = central_offset;
  std::string name;
  for (uint32_t i = 0; i < total_entries; ++i) {
    if (position + 46 > central_end) return Status::BadZip;
    uint8_t header[46];
    if (zip_read(io, position, header, sizeof(header)) != sizeof(header)) {
      return Status::BadZip;
    }
    if (le32(header) != kCentralSignature) return Status::BadZip;

    const uint16_t flags = le16(header + 8);
    const uint16_t method = le16(header + 10);
    const uint32_t crc = le32(header + 16);
    const uint32_t compressed_size = le32(header + 20);
    const uint32_t uncompressed_size = le32(header + 24);
    const uint16_t name_length = le16(header + 28);
    const uint16_t extra_length = le16(header + 30);
    const uint16_t comment_length = le16(header + 32);
    const uint32_t local_offset = le32(header + 42);

    if (name_length == 0 || name_length > kMaxZipNameBytes) return Status::BadZip;
    const uint64_t next = position + 46 + name_length + extra_length + comment_length;
    if (next > central_end) return Status::BadZip;

    if ((flags & 0x0001u) != 0) return Status::DrmProtected;  // encrypted
    if (compressed_size == 0xffffffffu || uncompressed_size == 0xffffffffu ||
        local_offset == 0xffffffffu) {
      return Status::Unsupported;  // ZIP64 entry
    }

    char raw_name[kMaxZipNameBytes];
    if (zip_read(io, position + 46, raw_name, name_length) != name_length) {
      return Status::BadZip;
    }
    position = next;

    name.assign(raw_name, name_length);
    if (!normalize_name(name)) continue;  // unsafe path: skip the entry
    if (names_.size() + name.size() > kMaxNameArena) return Status::TooLarge;

    ZipEntry entry;
    entry.name_offset = static_cast<uint32_t>(names_.size());
    entry.name_length = static_cast<uint16_t>(name.size());
    entry.method = method;
    entry.flags = flags;
    entry.crc = crc;
    entry.compressed_size = compressed_size;
    entry.uncompressed_size = uncompressed_size;
    entry.local_offset = local_offset;
    names_.append(name.data(), name.size());
    entries_.push_back(entry);
  }
  return Status::Ok;
}

const ZipEntry* ZipArchive::find(std::string_view name) const {
  for (const auto& entry : entries_) {
    if (entry_name(entry) == name) return &entry;
  }
  return nullptr;
}

std::string_view ZipArchive::entry_name(const ZipEntry& entry) const {
  return std::string_view(names_.data() + entry.name_offset, entry.name_length);
}

Status ZipArchive::stream(const ZipEntry& entry, ZipSink sink, void* ctx, bool verify) const {
  if (entry.flags & 0x0001u) return Status::DrmProtected;
  if (entry.method == 0) return stream_store(entry, sink, ctx, verify);
  if (entry.method == 8) return inflate_entry(io_, entry, sink, ctx, verify);
  return Status::Unsupported;
}

Status ZipArchive::stream_store(const ZipEntry& entry, ZipSink sink, void* ctx,
                                bool verify) const {
  if (entry.compressed_size != entry.uncompressed_size) return Status::BadZip;
  uint64_t data_offset = 0;
  const Status offset_status = zip_entry_data_offset(io_, entry, data_offset);
  if (offset_status != Status::Ok) return offset_status;

  TempBuffer buffer;
  if (!buffer.resize(kCopyChunk)) return Status::NoMemory;
  uint32_t crc = 0;
  uint64_t remaining = entry.compressed_size;
  uint64_t read_offset = data_offset;
  while (remaining != 0) {
    const size_t want = static_cast<size_t>(std::min<uint64_t>(remaining, kCopyChunk));
    const size_t got = zip_read(io_, read_offset, buffer.data(), want);
    if (got != want) return Status::BadZip;
    if (!sink(ctx, buffer.data(), got)) return Status::Aborted;
    if (verify) crc = crc32_update(crc, buffer.data(), got);
    read_offset += got;
    remaining -= got;
  }
  if (verify && crc != entry.crc) return Status::BadZip;
  return Status::Ok;
}

Status ZipArchive::read_all(const ZipEntry& entry, String& out, size_t cap) const {
  out.clear();
  if (entry.uncompressed_size > cap) return Status::TooLarge;
  out.reserve(std::min<size_t>(entry.uncompressed_size, cap));
  ReadAllContext context{&out, cap, false};
  const Status status = stream(entry, read_all_sink, &context);
  if (context.overflow) return Status::TooLarge;
  return status;
}

Status ZipArchive::read_prefix(const ZipEntry& entry, uint8_t* dst, size_t size,
                               size_t& got) const {
  got = 0;
  if (size == 0) return Status::Ok;
  if (entry.method == 0) {
    uint64_t data_offset = 0;
    const Status status = zip_entry_data_offset(io_, entry, data_offset);
    if (status != Status::Ok) return status;
    const size_t wanted = static_cast<size_t>(
        std::min<uint64_t>(size, entry.uncompressed_size));
    got = zip_read(io_, data_offset, dst, wanted);
    return got == wanted ? Status::Ok : Status::BadZip;
  }
  if (entry.method == 8) {
    PrefixContext context{dst, size, 0};
    const Status status = inflate_entry(io_, entry, prefix_sink, &context, false);
    got = context.got;
    // Aborted means the prefix buffer filled up, which is the success path.
    return status == Status::Aborted ? Status::Ok : status;
  }
  return Status::Unsupported;
}

}  // namespace reader::epub
