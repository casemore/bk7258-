// Regression test: the "does this book need indexing?" probe must look at the
// index *content*, not just its existence.
//
// book_needs_indexing() used to test only whether <book>.ridx existed, so a
// stale index (source file replaced, font/margins changed, kPaginationVersion
// bumped) was rebuilt with no progress page on screen -- reported on 实教28.txt:
// the log showed "RIDX unavailable or stale (INVALID_CRC); rebuilding" and 992
// pages were rebuilt while the reader showed nothing.
//
// The probe must therefore:
//   * be false when the index is missing,
//   * be true for a freshly built index,
//   * be false again once the source file changes under it,
//   * be false when the index header is truncated or corrupted,
// and it must stay cheap: header only, no CRC over the page table.
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "config.h"
#include "reader_index.h"
#include "txt_reader.h"

namespace {

void write_file(const char* path, const std::string& data) {
  FILE* file = std::fopen(path, "wb");
  assert(file != nullptr);
  assert(data.empty() || std::fwrite(data.data(), 1, data.size(), file) == data.size());
  std::fclose(file);
}

// UTF-16LE book of `chapters` chapters.
std::string make_book(size_t chapters, const char* tag) {
  std::string out;
  const uint16_t bom = 0xfeff;
  out.append(reinterpret_cast<const char*>(&bom), 2);
  auto add = [&out](const char* utf8) {
    for (const char* p = utf8; *p != '\0'; ++p) {
      const uint16_t unit = static_cast<unsigned char>(*p);
      out.append(reinterpret_cast<const char*>(&unit), 2);
    }
  };
  for (size_t c = 0; c < chapters; ++c) {
    char line[160];
    std::snprintf(line, sizeof line, "Chapter %d of %s\n\n", int(c), tag);
    add(line);
    for (int para = 0; para < 20; ++para) {
      std::snprintf(line, sizeof line, "Body %d in chapter %d, long enough to fill a row.\n",
                    para, int(c));
      add(line);
    }
  }
  return out;
}

int rebuilds = 0;

bool build_index(const char* path) {
  reader::text::Reader reader;
  if (reader.open(path) != READER_OK) return false;
  reader::text::PageIndex index;
  return reader.build_index(index, [] { ++rebuilds; }) == READER_OK;
}

bool fresh(const char* path) {
  reader::text::Reader reader;
  if (reader.open(path) != READER_OK) return false;
  const bool value = reader.index_is_fresh();
  reader.close();
  return value;
}

}  // namespace

int main() {
  const char* path = "/tmp/reader_index_fresh.txt";
  const std::string ridx = std::string(path) + IDX_EXT;
  std::remove(ridx.c_str());

  // 1. No index yet: not fresh, so the progress page must be shown.
  write_file(path, make_book(12, "alpha"));
  assert(!fresh(path));

  // 2. Just built: fresh, so no progress page.
  assert(build_index(path));
  assert(fresh(path));

  assert(rebuilds == 1);
  assert(build_index(path) && rebuilds == 1);

  // 3. Source file replaced (different size and mtime): stale again.
  write_file(path, make_book(14, "beta"));
  assert(!fresh(path));

  // 4. Rebuilding makes it fresh once more.
  assert(build_index(path));
  assert(fresh(path));

  // 5. A truncated index must not be reported as fresh.
  {
    FILE* file = std::fopen(ridx.c_str(), "rb");
    assert(file != nullptr);
    std::vector<char> bytes;
    char buffer[4096];
    size_t n;
    while ((n = std::fread(buffer, 1, sizeof buffer, file)) != 0) bytes.insert(bytes.end(), buffer, buffer + n);
    std::fclose(file);
    assert(bytes.size() > 20);
    write_file(ridx.c_str(), std::string(bytes.data(), 20));
    assert(!fresh(path));
  }

  // 6. Corrupted header (bad magic) must not be reported as fresh.
  {
    assert(build_index(path));
    assert(fresh(path));
    FILE* file = std::fopen(ridx.c_str(), "rb");
    assert(file != nullptr);
    std::vector<char> bytes;
    char buffer[4096];
    size_t n;
    while ((n = std::fread(buffer, 1, sizeof buffer, file)) != 0) bytes.insert(bytes.end(), buffer, buffer + n);
    std::fclose(file);
    bytes[0] ^= 0xff;
    write_file(ridx.c_str(), std::string(bytes.data(), bytes.size()));
    assert(!fresh(path));
  }

  // 7. A corrupted *body* is deliberately still reported as fresh: the probe is
  //    header-only so that deciding whether to draw the progress page costs one
  //    40-byte read instead of the whole index. build_index() catches it via CRC
  //    and invokes the same progress callback as a missing index.
  {
    assert(build_index(path));
    FILE* file = std::fopen(ridx.c_str(), "rb");
    assert(file != nullptr);
    std::vector<char> bytes;
    char buffer[4096];
    size_t n;
    while ((n = std::fread(buffer, 1, sizeof buffer, file)) != 0) bytes.insert(bytes.end(), buffer, buffer + n);
    std::fclose(file);
    assert(bytes.size() > 64);
    bytes[bytes.size() - 1] ^= 0xff;
    write_file(ridx.c_str(), std::string(bytes.data(), bytes.size()));
    assert(fresh(path));
    // ...and the full check still rejects it, so it gets rebuilt.
    reader::text::Reader reader;
    assert(reader.open(path) == READER_OK);
    assert(reader.index_needs_rebuild());
    reader.close();
    const int before = rebuilds;
    assert(build_index(path) && rebuilds == before + 1);
    assert(fresh(path));
  }

  // The card can return fewer bytes than stat reported. Reject both an empty
  // read and an incomplete block, then reopen without a stale producer/index.
  for (auto truncate : {+[] { write_file("/tmp/reader_index_fresh.txt", ""); },
                        +[] { write_file("/tmp/reader_index_fresh.txt", make_book(20, "short")); }}) {
    std::remove(ridx.c_str());
    write_file(path, make_book(600, "original"));
    reader::text::Reader reader;
    assert(reader.open(path) == READER_OK);
    reader::text::PageIndex index;
    assert(reader.build_index(index, truncate) != READER_OK);
    reader.close();
    write_file(path, make_book(12, "restored"));
    assert(!fresh(path) && build_index(path) && fresh(path));
  }

  std::remove(path);
  std::remove(ridx.c_str());
  std::printf("PASS index freshness probe\n");
  return 0;
}
