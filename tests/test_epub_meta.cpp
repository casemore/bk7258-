// Host tests for cache metadata and source sampling.
//
// Build:
//   g++ -std=c++17 -Wall -Wextra -Werror -Imain tests/test_epub_meta.cpp
//       main/epub_meta.cpp main/epub_zip.cpp main/epub_common.cpp
//       tests/stubs/epub_inflate_stub.cpp
//       -o /tmp/test_epub_meta && /tmp/test_epub_meta

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>

#include "epub_meta.h"

using reader::epub::CacheMeta;
using reader::epub::ImageMeta;
using reader::epub::ZipIo;
using reader::epub::decode_meta;
using reader::epub::encode_meta;
using reader::epub::fnv1a64;
using reader::epub::sample_hash;

namespace {

size_t memory_read(void* ctx, uint64_t offset, void* dst, size_t size) {
  auto* bytes = static_cast<std::string*>(ctx);
  if (offset > bytes->size()) return 0;
  const size_t count = std::min<size_t>(size, bytes->size() - static_cast<size_t>(offset));
  std::memcpy(dst, bytes->data() + offset, count);
  return count;
}

CacheMeta make_meta() {
  CacheMeta meta;
  meta.extractor_version = 7;
  meta.source_size = 123456;
  meta.source_mtime = 987654321;
  meta.source_sample_hash = 0x0123456789abcdefull;
  meta.text_size = 4242;
  ImageMeta cover;
  cover.kind = reader::epub::kImageJpeg;
  cover.width = 600;
  cover.height = 800;
  cover.file_size = 12345;
  cover.name = "img_0.jpg";
  ImageMeta inline_image;
  inline_image.kind = reader::epub::kImageBmp;
  inline_image.width = 100;
  inline_image.height = 120;
  inline_image.file_size = 678;
  inline_image.name = "img_1.bmp";
  meta.images = {cover, inline_image};
  return meta;
}

}  // namespace

int main() {
  {
    // Known FNV-1a 64 value.
    assert(fnv1a64("hello") == 0xa430d84680aabd0bull);
  }
  {
    const CacheMeta meta = make_meta();
    std::string encoded;
    assert(encode_meta(meta, encoded));
    assert(encoded.size() > 56);

    CacheMeta decoded;
    assert(decode_meta(encoded, decoded));
    assert(decoded.extractor_version == meta.extractor_version);
    assert(decoded.source_size == meta.source_size);
    assert(decoded.source_mtime == meta.source_mtime);
    assert(decoded.source_sample_hash == meta.source_sample_hash);
    assert(decoded.text_size == meta.text_size);
    assert(decoded.images.size() == 2);
    assert(decoded.images[0].kind == reader::epub::kImageJpeg);
    assert(decoded.images[0].width == 600 && decoded.images[0].height == 800);
    assert(decoded.images[0].file_size == 12345);
    assert(decoded.images[0].name == "img_0.jpg");
    assert(decoded.images[1].kind == reader::epub::kImageBmp);
    assert(decoded.images[1].name == "img_1.bmp");

    // Any bit flip breaks the CRC.
    std::string corrupt = encoded;
    corrupt[corrupt.size() - 1] ^= 0x01;
    assert(!decode_meta(corrupt, decoded));
    corrupt = encoded;
    corrupt[20] ^= 0x01;
    assert(!decode_meta(corrupt, decoded));

    // Truncation and trailing bytes are rejected.
    assert(!decode_meta(std::string(encoded).substr(0, encoded.size() - 1), decoded));
    assert(!decode_meta(encoded + "x", decoded));

    // Empty names cannot be encoded.
    CacheMeta bad = meta;
    bad.images[0].name.clear();
    assert(!encode_meta(bad, encoded));
  }
  {
    std::string bytes(200000, 'a');
    ZipIo io{&bytes, memory_read, bytes.size()};
    const uint64_t baseline = sample_hash(io);
    assert(baseline != 0);

    // Only the first and last 64 KiB are sampled.
    bytes[100000] = 'b';
    assert(sample_hash(io) == baseline);
    bytes[100000] = 'a';

    bytes[0] = 'b';
    assert(sample_hash(io) != baseline);
    bytes[0] = 'a';

    bytes[bytes.size() - 1] = 'b';
    assert(sample_hash(io) != baseline);
    bytes[bytes.size() - 1] = 'a';

    // Size participates in the hash even when both ends are unchanged.
    bytes.push_back('a');
    io.size = bytes.size();
    assert(sample_hash(io) != baseline);
  }
  {
    // Small files are hashed whole.
    std::string bytes = "small book";
    ZipIo io{&bytes, memory_read, bytes.size()};
    const uint64_t baseline = sample_hash(io);
    bytes[6] = 'B';
    assert(sample_hash(io) != baseline);
  }
  {
    // A failed read reports the sentinel.
    ZipIo io{nullptr, nullptr, 1};
    assert(sample_hash(io) == 0);
  }

  std::printf("PASS epub meta\n");
  return 0;
}
