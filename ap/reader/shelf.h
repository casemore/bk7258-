#pragma once

#include "file_browser.h"
#include "reader_progress.h"
#include <vector>

namespace reader::shelf {

constexpr int kCoverWidth = 56;
constexpr int kCoverHeight = 74;
struct Item {
  browser::Entry entry;
  std::string title;
  std::string author;
  progress::Summary summary;
  bool opened = false;
  std::vector<uint8_t> cover;  // packed 2bpp, MSB first, 3=white
};
Item describe(const browser::Entry& entry);
std::vector<Item> recent_books();
void cache_cover(const std::string& dir, const std::string& image, uint8_t kind);

}  // namespace reader::shelf
