// Host tests for the ZIP reader used by EPUB extraction.
//
// Build:
//   g++ -std=c++17 -Wall -Wextra -Werror -Imain tests/test_epub_zip.cpp
//       main/epub_zip.cpp main/epub_common.cpp tests/stubs/epub_inflate_stub.cpp
//       -o /tmp/test_epub_zip && /tmp/test_epub_zip

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "epub_common.h"
#include "epub_zip.h"

using reader::epub::Status;
using reader::epub::ZipArchive;
using reader::epub::ZipEntry;
using reader::epub::ZipIo;
using reader::epub::crc32_update;

namespace {

void put16(std::string& out, uint16_t value) {
  out.push_back(static_cast<char>(value & 0xff));
  out.push_back(static_cast<char>((value >> 8) & 0xff));
}

void put32(std::string& out, uint32_t value) {
  for (int i = 0; i < 4; ++i) out.push_back(static_cast<char>((value >> (i * 8)) & 0xff));
}

struct EntrySpec {
  std::string name;
  std::string data;
  uint16_t method = 0;
  uint16_t flags = 0;
};

// Builds a store-only archive (enough for the ZIP layer tests).
std::string build_zip(const std::vector<EntrySpec>& entries, std::string_view comment = {},
                      uint16_t forced_entries = 0, uint32_t forced_cd_offset = 0,
                      uint32_t forced_cd_size = 0) {
  std::string out;
  struct Made {
    size_t local_offset;
    uint32_t crc;
  };
  std::vector<Made> made;
  for (const auto& entry : entries) {
    const uint32_t crc = crc32_update(0, entry.data.data(), entry.data.size());
    made.push_back({out.size(), crc});
    put32(out, 0x04034b50);
    put16(out, 20);
    put16(out, entry.flags);
    put16(out, entry.method);
    put16(out, 0);
    put16(out, 0);
    put32(out, crc);
    put32(out, static_cast<uint32_t>(entry.data.size()));
    put32(out, static_cast<uint32_t>(entry.data.size()));
    put16(out, static_cast<uint16_t>(entry.name.size()));
    put16(out, 0);
    out += entry.name;
    out += entry.data;
  }
  const uint32_t cd_offset = static_cast<uint32_t>(out.size());
  for (size_t i = 0; i < entries.size(); ++i) {
    const auto& entry = entries[i];
    put32(out, 0x02014b50);
    put16(out, 20);
    put16(out, 20);
    put16(out, entry.flags);
    put16(out, entry.method);
    put16(out, 0);
    put16(out, 0);
    put32(out, made[i].crc);
    put32(out, static_cast<uint32_t>(entry.data.size()));
    put32(out, static_cast<uint32_t>(entry.data.size()));
    put16(out, static_cast<uint16_t>(entry.name.size()));
    put16(out, 0);
    put16(out, 0);
    put16(out, 0);
    put16(out, 0);
    put32(out, 0);
    put32(out, static_cast<uint32_t>(made[i].local_offset));
    out += entry.name;
  }
  const uint32_t cd_size = static_cast<uint32_t>(out.size()) - cd_offset;
  put32(out, 0x06054b50);
  put16(out, 0);
  put16(out, 0);
  put16(out, forced_entries != 0 ? forced_entries : static_cast<uint16_t>(entries.size()));
  put16(out, forced_entries != 0 ? forced_entries : static_cast<uint16_t>(entries.size()));
  put32(out, forced_cd_size != 0 ? forced_cd_size : cd_size);
  put32(out, forced_cd_offset != 0 ? forced_cd_offset : cd_offset);
  put16(out, static_cast<uint16_t>(comment.size()));
  out += comment;
  return out;
}

size_t memory_read(void* ctx, uint64_t offset, void* dst, size_t size) {
  auto* bytes = static_cast<std::string*>(ctx);
  if (offset > bytes->size()) return 0;
  const size_t count = std::min<size_t>(size, bytes->size() - static_cast<size_t>(offset));
  std::memcpy(dst, bytes->data() + offset, count);
  return count;
}

ZipIo make_io(std::string& bytes) {
  return ZipIo{&bytes, memory_read, bytes.size()};
}

std::string read_all(const ZipArchive& archive, const ZipEntry& entry, size_t cap = 1 << 20) {
  std::string out;
  const Status status = archive.read_all(entry, out, cap);
  assert(status == Status::Ok);
  return out;
}

}  // namespace

int main() {
  const std::string container = "<container/>";
  const std::string opf = "<?xml version=\"1.0\"?><package/>";

  {
    std::string bytes = build_zip({
        {"mimetype", "application/epub+zip"},
        {"META-INF/container.xml", container},
        {"OEBPS/content.opf", opf},
    });

    ZipArchive archive;
    ZipIo io = make_io(bytes);
    assert(archive.open(io) == Status::Ok);
    assert(archive.entries().size() == 3);

    const auto* mimetype = archive.find("mimetype");
    const auto* container_entry = archive.find("META-INF/container.xml");
    const auto* opf_entry = archive.find("OEBPS/content.opf");
    assert(mimetype && container_entry && opf_entry);
    assert(archive.find("missing") == nullptr);
    assert(archive.entry_name(*container_entry) == "META-INF/container.xml");
    assert(read_all(archive, *mimetype) == "application/epub+zip");
    assert(read_all(archive, *container_entry) == container);
    assert(read_all(archive, *opf_entry) == opf);

    // read_all enforces its cap.
    std::string capped;
    assert(archive.read_all(*opf_entry, capped, 4) == Status::TooLarge);

    // Streaming yields the same bytes.
    struct Sink { std::string* out; };
    Sink sink{&capped};
    capped.clear();
    const auto collect = [](void* raw, const uint8_t* data, size_t size) {
      static_cast<Sink*>(raw)->out->append(reinterpret_cast<const char*>(data), size);
      return true;
    };
    assert(archive.stream(*opf_entry, collect, &sink) == Status::Ok);
    assert(capped == opf);

    // Prefix reads stop at the requested size.
    uint8_t prefix[8]{};
    size_t got = 0;
    assert(archive.read_prefix(*opf_entry, prefix, 8, got) == Status::Ok);
    assert(got == 8 && opf.compare(0, 8, reinterpret_cast<char*>(prefix), 8) == 0);
  }
  {
    // A comment after the EOCD is accepted (the EOCD is found by scanning).
    std::string bytes = build_zip({{"a.txt", "hello"}}, "written by a test tool");
    ZipArchive archive;
    ZipIo io = make_io(bytes);
    assert(archive.open(io) == Status::Ok);
    assert(read_all(archive, *archive.find("a.txt")) == "hello");
  }
  {
    // Unsafe names are skipped, backslashes and "." segments normalise.
    std::string bytes = build_zip({
        {"../evil.txt", "x"},
        {"/absolute.txt", "x"},
        {"OEBPS/./text\\ch1.xhtml", "ok"},
    });
    ZipArchive archive;
    ZipIo io = make_io(bytes);
    assert(archive.open(io) == Status::Ok);
    assert(archive.entries().size() == 1);
    assert(archive.find("OEBPS/text/ch1.xhtml") != nullptr);
  }
  {
    // CRC mismatch is detected (a bit flip in stored payload).
    std::string bytes = build_zip({{"a.txt", "hello"}});
    const auto data = bytes.find("hello");
    assert(data != std::string::npos);
    bytes[data] = 'j';
    ZipArchive archive;
    ZipIo io = make_io(bytes);
    assert(archive.open(io) == Status::Ok);
    std::string out;
    assert(archive.read_all(*archive.find("a.txt"), out, 100) == Status::BadZip);
  }
  {
    // Encrypted entries are reported as DRM.
    std::string bytes = build_zip({{"a.txt", "hello", 0, 1}});
    ZipArchive archive;
    ZipIo io = make_io(bytes);
    assert(archive.open(io) == Status::DrmProtected);
  }
  {
    // ZIP64 markers are refused.
    std::string bytes = build_zip({{"a.txt", "hello"}}, {}, 0xffff);
    ZipArchive archive;
    ZipIo io = make_io(bytes);
    assert(archive.open(io) == Status::Unsupported);
  }
  {
    // Truncation and garbage.
    std::string bytes = build_zip({{"a.txt", "hello"}});
    bytes.resize(bytes.size() - 1);
    ZipArchive archive;
    ZipIo io = make_io(bytes);
    assert(archive.open(io) == Status::BadZip);

    std::string garbage = "not a zip at all, just some bytes";
    ZipArchive other;
    ZipIo garbage_io = make_io(garbage);
    assert(other.open(garbage_io) == Status::BadZip);
  }
  {
    // A damaged local header is caught when extracting, not at open time.
    std::string bytes = build_zip({{"a.txt", "hello"}});
    bytes[0] = 0;
    ZipArchive archive;
    ZipIo io = make_io(bytes);
    assert(archive.open(io) == Status::Ok);
    std::string out;
    assert(archive.read_all(*archive.find("a.txt"), out, 100) == Status::BadZip);
  }
  {
    // Unsupported compression methods are reported when streaming.
    std::string bytes = build_zip({{"a.txt", "hello", 99}});
    ZipArchive archive;
    ZipIo io = make_io(bytes);
    assert(archive.open(io) == Status::Ok);
    std::string out;
    assert(archive.read_all(*archive.find("a.txt"), out, 100) == Status::Unsupported);
  }

  std::printf("PASS epub zip\n");
  return 0;
}
