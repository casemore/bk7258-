#include "shelf.h"

#include <algorithm>
#include "epub/epub_cache.h"
#include "epub/epub_image.h"
#include "epub/epub_meta.h"
#include "pal/pal_file.h"
#include "pal/pal_dir.h"
#include "pal/pal_mem.h"
#include "recent_files.h"

namespace reader::shelf {
namespace {
constexpr int kPixels = kCoverWidth * kCoverHeight;
constexpr int kPacked = kPixels / 4;

std::vector<uint8_t> thumbnail(const std::string& path, uint8_t kind) {
  std::vector<uint8_t> result;
  auto* pixels = static_cast<uint8_t*>(pal_psram_malloc(kPixels));
  if (!pixels) return result;
  if (epub::render_image_file(path.c_str(), kind, pixels, kCoverWidth, kCoverHeight,
                              4, false, 1.0f, image::ImageFit::Fill) == READER_OK) {
    result.resize(kPacked);
    for (int i = 0; i < kPacked; ++i) {
      uint8_t b = 0;
      for (int j = 0; j < 4; ++j) b = (b << 2) | (pixels[4 * i + j] / 5);
      result[i] = b;
    }
  }
  pal_psram_free(pixels);
  return result;
}

void read_listing(Item& item) {
  epub::CachePaths paths;
  if (epub::cache_paths(item.entry.path, paths) != epub::Status::Ok) return;
  const auto listing = paths.dir + "/listing";
  if (!pal_file_exists(listing.c_str())) {
    epub::ListingCover cover;
    if (epub::prepare_listing(paths, cover) != epub::Status::Ok) return;
    if (!cover.path.empty()) {
      cache_cover(paths.dir, cover.path, cover.kind);
      pal_file_remove(cover.path.c_str());
    }
    pal_dir_remove(paths.temp_dir.c_str());
  }
  auto* file = pal_file_open_read(listing.c_str());
  if (!file) return;
  char buf[364];
  const size_t n = pal_file_read(file, buf, sizeof(buf));
  pal_file_close(file);
  if (n < 4 || buf[1] != '\n' || buf[n - 1] != '\n') return;
  const std::string_view data(buf, n);
  const auto end = data.find('\n', 2);
  if (end >= n - 1) return;
  if (end > 2) item.title.assign(data.substr(2, end - 2));
  item.author.assign(data.substr(end + 1, n - end - 2));
  if (buf[0] != '1') return;
  file = pal_file_open_read((paths.dir + "/thumb").c_str());
  if (!file) return;
  item.cover.resize(kPacked);
  if (!pal_file_read_exact(file, item.cover.data(), kPacked)) item.cover.clear();
  pal_file_close(file);
}
}  // namespace

void cache_cover(const std::string& dir, const std::string& image, uint8_t kind) {
  const auto path = dir + "/thumb";
  if (pal_file_exists(path.c_str())) return;
  auto* file = pal_file_open_read((dir + "/listing").c_str());
  if (!file) return;
  char cover = 0;
  pal_file_read(file, &cover, 1);
  pal_file_close(file);
  if (cover != '1') return;
  const auto cover_data = thumbnail(image, kind);
  if (cover_data.empty()) return;
  if (auto* out = pal_file_open_write(path.c_str())) {
    const auto written = pal_file_write(out, cover_data.data(), cover_data.size());
    if (pal_file_close(out) != READER_OK || written != kPacked) pal_file_remove(path.c_str());
  }
}

Item describe(const browser::Entry& entry) {
  Item item{};
  item.entry = entry;
  item.title = entry.name;
  if (entry.kind == browser::EntryKind::TextFile || entry.kind == browser::EntryKind::EpubFile) {
    item.title = entry.name.substr(0, entry.name.rfind('.'));
    uint64_t offset = 0;
    progress::load(entry.path, offset, item.opened, &item.summary);
    if (entry.kind == browser::EntryKind::EpubFile) read_listing(item);
  } else if (entry.kind == browser::EntryKind::JpegFile || entry.kind == browser::EntryKind::BmpFile) {
    pal_stat_t st{};
    if (pal_file_stat(entry.path.c_str(), &st) == READER_OK && st.size <= epub::kMaxImageBytes) {
      item.cover = thumbnail(entry.path, entry.kind == browser::EntryKind::JpegFile ?
                             epub::kImageJpeg : epub::kImageBmp);
    }
  }
  return item;
}

std::vector<Item> recent_books() {
  std::vector<std::string> paths;
  recent::load(paths);
  std::vector<Item> items;
  items.reserve(4);
  for (const auto& path : paths) {
    browser::Entry book;
    if (browser::book_entry(path, book)) items.push_back(describe(book));
    if (items.size() == 4) break;
  }
  return items;
}

}  // namespace reader::shelf
