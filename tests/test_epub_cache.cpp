// Host tests for the EPUB cache/extraction pipeline.
//
// Build (the cache root is redirected so nothing touches /sdcard):
//   g++ -std=c++17 -Wall -Wextra -Werror -Imain -Itests/stubs
//       -DEPUB_CACHE_ROOT='"/tmp/reader_epub_cache_root"'
//       tests/test_epub_cache.cpp
//       main/epub_cache.cpp main/epub_html.cpp main/epub_zip.cpp
//       main/epub_xml.cpp main/epub_meta.cpp main/epub_common.cpp
//       main/epub_marker.cpp tests/stubs/epub_inflate_stub.cpp
//       -o /tmp/test_epub_cache && /tmp/test_epub_cache

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "epub_cache.h"
#include "epub_common.h"
#include "epub_meta.h"

using reader::epub::CacheInfo;
using reader::epub::CacheMeta;
using reader::epub::CachePaths;
using reader::epub::Status;
using reader::epub::crc32_update;

#ifndef EPUB_CACHE_ROOT
#define EPUB_CACHE_ROOT "/tmp/reader_epub_cache_root_default"
#endif

namespace {

constexpr char kRoot[] = EPUB_CACHE_ROOT;
constexpr char kFixtureDir[] = "/tmp/reader_epub_fixture";
constexpr char kBook[] = "/tmp/reader_epub_fixture/book.epub";

void put16(std::string& out, uint16_t value) {
  out.push_back(static_cast<char>(value & 0xff));
  out.push_back(static_cast<char>((value >> 8) & 0xff));
}

void put32(std::string& out, uint32_t value) {
  for (int i = 0; i < 4; ++i) out.push_back(static_cast<char>((value >> (i * 8)) & 0xff));
}

void put_be16(std::string& out, uint16_t value) {
  out.push_back(static_cast<char>((value >> 8) & 0xff));
  out.push_back(static_cast<char>(value & 0xff));
}

void patch32(std::string& out, size_t offset, uint32_t value) {
  for (int i = 0; i < 4; ++i) {
    out[offset + static_cast<size_t>(i)] = static_cast<char>((value >> (i * 8)) & 0xff);
  }
}

void patch16(std::string& out, size_t offset, uint16_t value) {
  out[offset] = static_cast<char>(value & 0xff);
  out[offset + 1] = static_cast<char>((value >> 8) & 0xff);
}

struct EntrySpec {
  std::string name;
  std::string data;
};

std::string build_zip(const std::vector<EntrySpec>& entries) {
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
    put16(out, 0);
    put16(out, 0);  // store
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
    put16(out, 0);
    put16(out, 0);  // store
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
  put16(out, static_cast<uint16_t>(entries.size()));
  put16(out, static_cast<uint16_t>(entries.size()));
  put32(out, cd_size);
  put32(out, cd_offset);
  put16(out, 0);
  return out;
}

// Minimal baseline JPEG: SOI + SOF0, enough for the extractor's header sniff.
// The pixel data is never decoded by the cache layer.
std::string fake_jpeg(uint16_t width, uint16_t height) {
  std::string out;
  out += "\xff\xd8";
  out += "\xff\xc0";
  put_be16(out, 17);
  out.push_back(8);
  put_be16(out, height);
  put_be16(out, width);
  out.push_back(3);
  // Explicit length: the component table contains a NUL byte.
  out.append("\x01\x11\x00\x02\x11\x01\x03\x11\x01", 9);
  out += "\xff\xd9";
  return out;
}

std::string fake_bmp(uint32_t width, uint32_t height) {
  const uint32_t row = (width * 3 + 3) & ~3u;
  const uint32_t data_size = row * height;
  std::string out(54 + data_size, '\0');
  out[0] = 'B';
  out[1] = 'M';
  patch32(out, 2, 54 + data_size);
  patch32(out, 10, 54);
  patch32(out, 14, 40);
  patch32(out, 18, width);
  patch32(out, 22, height);
  patch16(out, 26, 1);
  patch16(out, 28, 24);
  patch32(out, 30, 0);
  patch32(out, 34, data_size);
  return out;
}

std::string container_xml() {
  return "<?xml version=\"1.0\"?>"
         "<container xmlns=\"urn:oasis:names:tc:opendocument:xmlns:container\">"
         "<rootfiles><rootfile full-path=\"OEBPS/content.opf\" "
         "media-type=\"application/oebps-package+xml\"/></rootfiles></container>";
}

std::string opf_xml() {
  return "<?xml version=\"1.0\"?>"
         "<package xmlns=\"http://www.idpf.org/2007/opf\" version=\"3.0\">"
         "<metadata xmlns:dc=\"http://purl.org/dc/elements/1.1/\">"
         "<dc:title>Test Book</dc:title>"
         "<dc:creator>Author</dc:creator>"
         "<meta name=\"cover\" content=\"cover-img\"/>"
         "</metadata>"
         "<manifest>"
         "<item id=\"nav\" href=\"nav.xhtml\" media-type=\"application/xhtml+xml\" "
         "properties=\"nav\"/>"
         "<item id=\"cover-img\" href=\"images/cover.jpg\" media-type=\"image/jpeg\"/>"
         "<item id=\"ch1\" href=\"text/ch1.xhtml\" media-type=\"application/xhtml+xml\"/>"
         "<item id=\"ch2\" href=\"text/ch2.xhtml\" media-type=\"application/xhtml+xml\"/>"
         "<item id=\"pic\" href=\"images/pic.jpg\" media-type=\"image/jpeg\"/>"
         "<item id=\"small\" href=\"images/small.jpg\" media-type=\"image/jpeg\"/>"
         "<item id=\"art\" href=\"images/art.png\" media-type=\"image/png\"/>"
         "<item id=\"diagram\" href=\"images/diagram.bmp\" media-type=\"image/bmp\"/>"
         "</manifest>"
         "<spine><itemref idref=\"ch1\"/><itemref idref=\"ch2\"/></spine>"
         "</package>";
}

std::string nav_xml() {
  return "<html xmlns=\"http://www.w3.org/1999/xhtml\" "
         "xmlns:epub=\"http://www.idpf.org/2007/ops\"><body>"
         "<nav epub:type=\"toc\"><ol>"
         "<li><a href=\"text/ch1.xhtml\">\xe7\xac\xac\xe4\xb8\x80\xe7\xab\xa0</a></li>"
         "<li><a href=\"text/ch2.xhtml#part\">\xe7\xac\xac\xe4\xba\x8c\xe7\xab\xa0</a></li>"
         "<li><a href=\"text/ch1.xhtml#dup\">duplicate</a></li>"
         "</ol></nav></body></html>";
}

std::string chapter_one() {
  return "<html xmlns=\"http://www.w3.org/1999/xhtml\"><head>"
         "<title>Chapter One &amp; Start</title></head><body>"
         "<h1>Chapter One</h1>"
         "<p>Hello world.</p>"
         "<p>\xe4\xb8\xad\xe6\x96\x87\xe6\xae\xb5\xe8\x90\xbd\xe3\x80\x82</p>"
         "<img src=\"../images/pic.jpg\" alt=\"inline\"/>"
         "<img src=\"../images/small.jpg\"/>"
         "<img src=\"../images/art.png\" alt=\"png art\"/>"
         "<p>After image.</p>"
         "</body></html>";
}

std::string chapter_two(std::string_view tail = "End.") {
  std::string out =
      "<html xmlns=\"http://www.w3.org/1999/xhtml\"><head><title>Second</title></head>"
      "<body><p>\xe7\xac\xac\xe4\xba\x8c\xe7\xab\xa0\xe6\xad\xa3\xe6\x96\x87\xe3\x80\x82</p>"
      "<img src=\"../images/diagram.bmp\" alt=\"diagram\"/>"
      "<p>";
  out += tail;
  out += "</p></body></html>";
  return out;
}

std::vector<EntrySpec> book_entries(std::string_view ch2_tail = "End.") {
  return {
      {"mimetype", "application/epub+zip"},
      {"META-INF/container.xml", container_xml()},
      {"OEBPS/content.opf", opf_xml()},
      {"OEBPS/nav.xhtml", nav_xml()},
      {"OEBPS/text/ch1.xhtml", chapter_one()},
      {"OEBPS/text/ch2.xhtml", chapter_two(ch2_tail)},
      {"OEBPS/images/cover.jpg", fake_jpeg(200, 300)},
      {"OEBPS/images/pic.jpg", fake_jpeg(300, 300)},
      {"OEBPS/images/small.jpg", fake_jpeg(10, 10)},
      {"OEBPS/images/art.png", std::string("\x89PNG\r\n\x1a\n", 8)},
      {"OEBPS/images/diagram.bmp", fake_bmp(240, 240)},
  };
}

bool write_file(const std::string& path, std::string_view data) {
  FILE* file = std::fopen(path.c_str(), "wb");
  if (file == nullptr) return false;
  const bool ok = data.empty() || std::fwrite(data.data(), 1, data.size(), file) == data.size();
  return std::fclose(file) == 0 && ok;
}

bool read_file(const std::string& path, std::string& out) {
  FILE* file = std::fopen(path.c_str(), "rb");
  if (file == nullptr) return false;
  std::fseek(file, 0, SEEK_END);
  const long size = std::ftell(file);
  std::fseek(file, 0, SEEK_SET);
  if (size < 0) {
    std::fclose(file);
    return false;
  }
  out.assign(static_cast<size_t>(size), '\0');
  const bool ok = out.empty() || std::fread(out.data(), 1, out.size(), file) == out.size();
  std::fclose(file);
  return ok;
}

bool exists(const std::string& path) {
  FILE* file = std::fopen(path.c_str(), "rb");
  if (file == nullptr) return false;
  std::fclose(file);
  return true;
}

bool read_meta(const CachePaths& paths, CacheMeta& meta) {
  std::string bytes;
  return read_file(paths.meta, bytes) && reader::epub::decode_meta(bytes, meta);
}

size_t count_marker(std::string_view text, char marker) {
  size_t count = 0;
  for (char ch : text) {
    if (ch == marker) ++count;
  }
  return count;
}

std::string make_book(std::string_view ch2_tail = "End.") {
  return build_zip(book_entries(ch2_tail));
}

}  // namespace

int main() {
  const std::string clean = std::string("rm -rf ") + kFixtureDir + " " + kRoot;
  (void)std::system(clean.c_str());
  const std::string make_fixture = std::string("mkdir -p ") + kFixtureDir;
  (void)std::system(make_fixture.c_str());

  // Path derivation is deterministic and per-book.
  CachePaths paths;
  assert(reader::epub::cache_paths(kBook, paths) == Status::Ok);
  assert(paths.dir.rfind(kRoot, 0) == 0);
  const std::string dir_suffix = paths.dir.substr(std::strlen(kRoot) + 1);
  assert(dir_suffix.size() == 16);
  assert(paths.temp_dir == paths.dir + ".tmp");
  assert(paths.text == paths.dir + "/content.etxt");
  assert(paths.meta == paths.dir + "/meta.bin");
  CachePaths other;
  assert(reader::epub::cache_paths("/tmp/other.epub", other) == Status::Ok);
  assert(other.dir != paths.dir);

  // A missing source is reported; an existing source without a cache is simply
  // stale, not an error.
  bool fresh = true;
  assert(reader::epub::inspect_cache(paths, fresh) == Status::NotFound);
  assert(write_file(kBook, make_book()));
  std::string detail;
  assert(reader::epub::inspect_cache(paths, fresh) == Status::Ok);
  assert(!fresh);
  assert(reader::epub::build_cache(paths, detail) == Status::Ok);

  std::string listing;
  assert(read_file(paths.dir + "/listing", listing));
  assert(listing == "1\nTest Book\nAuthor\n");

  // Extracted text: cover image first, invisible chapter markers, inline image
  // markers at their positions, a placeholder for PNG, nothing for the tiny
  // decorative image.
  std::string text;
  assert(read_file(paths.text, text));
  assert(text.rfind("\x0e" "0\n", 0) == 0);
  assert(text.find("\f\xe7\xac\xac\xe4\xb8\x80\xe7\xab\xa0\n") != std::string::npos);
  assert(text.find("\f\xe7\xac\xac\xe4\xba\x8c\xe7\xab\xa0\n") != std::string::npos);
  assert(text.find("Chapter One") != std::string::npos);
  assert(text.find("\xe4\xb8\xad\xe6\x96\x87\xe6\xae\xb5\xe8\x90\xbd\xe3\x80\x82") !=
         std::string::npos);
  const size_t pic_marker = text.find("\x0e" "1\n");
  const size_t placeholder = text.find("[\xe5\x9b\xbe\xe7\x89\x87] (png art)");
  assert(pic_marker != std::string::npos);
  assert(placeholder != std::string::npos);
  assert(pic_marker < placeholder);
  assert(text.find("\x0e" "2\n") != std::string::npos);
  assert(text.find("[small]") == std::string::npos);
  assert(text.find("(small)") == std::string::npos);
  assert(count_marker(text, '\x0e') == 3);
  assert(count_marker(text, '\f') == 2);
  // No run of three blank lines survives the sink's coalescing.
  assert(text.find("\n\n\n") == std::string::npos);
  assert(text.back() == '\n');

  // Metadata: cover (index 0), inline JPEG (1), inline BMP (2). The 10x10 JPEG
  // was below the inline threshold and the PNG was unsupported.
  CacheMeta meta;
  assert(read_meta(paths, meta));
  assert(meta.extractor_version == reader::epub::kExtractorVersion);
  assert(meta.text_size == text.size());
  assert(meta.images.size() == 3);
  assert(meta.images[0].kind == reader::epub::kImageJpeg);
  assert(meta.images[0].width == 200 && meta.images[0].height == 300);
  assert(meta.images[0].name == "img_0.jpg");
  assert(meta.images[1].kind == reader::epub::kImageJpeg);
  assert(meta.images[1].width == 300 && meta.images[1].height == 300);
  assert(meta.images[1].name == "img_1.jpg");
  assert(meta.images[2].kind == reader::epub::kImageBmp);
  assert(meta.images[2].width == 240 && meta.images[2].height == 240);
  assert(meta.images[2].name == "img_2.bmp");
  for (const auto& image : meta.images) {
    assert(exists(paths.dir + "/" + image.name));
  }

  // Second open reuses the cache.
  assert(reader::epub::inspect_cache(paths, fresh) == Status::Ok);
  assert(fresh);

  // A missing extracted image invalidates the cache.
  assert(std::remove((paths.dir + "/img_1.jpg").c_str()) == 0);
  assert(reader::epub::inspect_cache(paths, fresh) == Status::Ok);
  assert(!fresh);
  assert(reader::epub::build_cache(paths, detail) == Status::Ok);
  assert(reader::epub::inspect_cache(paths, fresh) == Status::Ok);
  assert(fresh);

  // Replacing the book rebuilds the cache and drops the old reader index.
  assert(write_file(paths.dir + "/content.etxt.ridx", "stale"));
  assert(write_file(kBook, make_book("Replaced tail.")));
  assert(reader::epub::inspect_cache(paths, fresh) == Status::Ok);
  assert(!fresh);
  assert(reader::epub::build_cache(paths, detail) == Status::Ok);
  assert(!exists(paths.dir + "/content.etxt.ridx"));
  assert(read_file(paths.text, text));
  assert(text.find("Replaced tail.") != std::string::npos);
  assert(text.find("End.") == std::string::npos);

  // ensure_cache wraps the same flow and reports reuse.
  CacheInfo info;
  assert(write_file(kBook, make_book()));
  static int builds = 0;
  auto before_build = [] { ++builds; };
  CacheMeta verified;
  assert(reader::epub::ensure_cache(kBook, info, detail, before_build, &verified) == Status::Ok);
  assert(!info.fresh && builds == 1);
  assert(reader::epub::ensure_cache(kBook, info, detail, before_build, &verified) == Status::Ok);
  assert(info.fresh && builds == 1 && verified.text_size > 0 && !verified.images.empty());

  // Missing container.xml is not an EPUB.
  {
    const std::string not_epub = build_zip({{"mimetype", "application/epub+zip"}});
    assert(write_file(kBook, not_epub));
    assert(reader::epub::build_cache(paths, detail) == Status::NotEpub);
  }

  // DRM markers are rejected.
  {
    std::vector<EntrySpec> entries = book_entries();
    entries.push_back({"META-INF/rights.xml", "<rights/>"});
    assert(write_file(kBook, build_zip(entries)));
    assert(reader::epub::build_cache(paths, detail) == Status::DrmProtected);
  }
  {
    std::vector<EntrySpec> entries = book_entries();
    entries.push_back({"META-INF/encryption.xml",
                       "<encryption><EncryptedData><CipherData><CipherReference "
                       "URI=\"OEBPS/text/ch1.xhtml\"/></CipherData></EncryptedData>"
                       "</encryption>"});
    assert(write_file(kBook, build_zip(entries)));
    assert(reader::epub::build_cache(paths, detail) == Status::DrmProtected);
  }
  {
    // Font obfuscation is not content DRM.
    std::vector<EntrySpec> entries = book_entries();
    entries.push_back({"META-INF/encryption.xml",
                       "<encryption><EncryptedData><CipherData><CipherReference "
                       "URI=\"OEBPS/fonts/book.otf\"/></CipherData></EncryptedData>"
                       "</encryption>"});
    entries.push_back({"OEBPS/fonts/book.otf", "font"});
    assert(write_file(kBook, build_zip(entries)));
    assert(reader::epub::build_cache(paths, detail) == Status::Ok);
  }

  // Truncated archives fail without touching the previous cache.
  {
    const std::string book = make_book();
    assert(write_file(kBook, book.substr(0, book.size() / 2)));
    assert(reader::epub::build_cache(paths, detail) == Status::BadZip);
    assert(reader::epub::inspect_cache(paths, fresh) == Status::Ok);
    assert(!fresh);
  }

  (void)std::system(clean.c_str());
  std::printf("PASS epub cache\n");
  return 0;
}
