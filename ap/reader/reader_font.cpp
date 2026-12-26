#include "reader_font.h"

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <vector>

#include "config.h"
#include "pal/pal_log.h"
#include "pal/pal_mem.h"
#include "font_settings.h"
#include "rikka.h"
#include "ui_gray3.h"
#include "bk_vfs_shim.h"

namespace reader::font {
namespace {
constexpr char TAG[] = "font";
constexpr char kFontDir[] = SD_FONT_DIR;
constexpr size_t kMaxFontBytes = 24U * 1024U * 1024U;

static_assert(sizeof(Glyph) == 24 && offsetof(Glyph, offset) == 16);
const Font& builtin() {
  static const Font f{24, 36, 27, 9, art::glyph_count, art::glyph_count * 72,
      reinterpret_cast<const Glyph*>(rikka_assets), rikka_assets + art::glyph_count * sizeof(Glyph)};
  return f;
}
const FontInfo kFonts[] = {
    {Face::Sans, 24, "内置黑体", builtin},
};
constexpr int kFontCount = sizeof(kFonts) / sizeof(kFonts[0]);
Face g_current_face = Face::Sans;
// Keep the requested SD size across temporary releases and explicit switches
// to the fixed 24px built-in face. The active size always comes from the font.
uint8_t g_preferred_size = 32;
const Font* g_current_font = nullptr;
Font g_sd_font{};
uint32_t g_layout_hash = 0;
bool g_layout_hash_valid = false;
bool g_auto_select = false;
bool g_switch_failed = false;
// The glyph table and the bitmap are independent arrays in the .rfont format:
// the Font object stores them as two pointers, so they do not need one giant
// allocation. Keeping them separate lets a 6.5 MiB font load into, for example,
// a 6 MiB bitmap block plus a 0.5 MiB glyph block instead of requiring a single
// 6.5 MiB contiguous block. That is what makes switching robust on a PSRAM heap
// split by a few KiB of long-lived allocations.
uint8_t* g_sd_glyph_storage = nullptr;
uint8_t* g_sd_bitmap_storage = nullptr;
struct SdFontFile {
  std::string name;
  std::string family;
  uint8_t px;
};
std::vector<SdFontFile> g_sd_fonts;
std::string g_current_sd_name;
std::string g_family;
char g_saved_sd_name[128] = {};
PSRAMReclaimHook g_reclaim_hook = nullptr;
FontSwitchPrepareHook g_switch_prepare_hook = nullptr;

uint16_t le16(const uint8_t* p) { return static_cast<uint16_t>(p[0] | (p[1] << 8)); }
uint32_t le32(const uint8_t* p) {
  return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8) |
         (static_cast<uint32_t>(p[2]) << 16) | (static_cast<uint32_t>(p[3]) << 24);
}
bool suffix(const std::string& s, const char* end) {
  const size_t n = std::strlen(end);
  return s.size() >= n && s.compare(s.size() - n, n, end) == 0;
}
// Family-<px>-3gray.rfont variants are one face. Preserve legacy names
// without a size suffix as independent, single-size faces.
std::string family_name(const std::string& name, int px = 0) {
  std::string stem = suffix(name, ".rfont") ? name.substr(0, name.size() - 6) : name;
  for (const char* tail : {"-3gray", "-1bpp", "-2bpp", "_1bpp", "_2bpp"}) {
    if (suffix(stem, tail)) {
      stem.resize(stem.size() - std::strlen(tail));
      break;
    }
  }
  const auto sep = stem.find_last_of("-_");
  if (sep != std::string::npos && sep > 0 && stem.size() - sep <= 4) {
    int size = 0;
    for (size_t i = sep + 1; i < stem.size(); ++i) {
      if (stem[i] < '0' || stem[i] > '9') return stem;
      size = size * 10 + stem[i] - '0';
    }
    if (size >= 8 && size <= 128) {
      if (px && size != px && suffix(name, "-3gray.rfont")) return {};
      if (!px || size == px) stem.resize(sep);
    }
  }
  return stem;
}

bool read_at(int fd, uint32_t offset, uint8_t* destination, size_t size) {
  if (size == 0) return true;
  const off_t target = static_cast<off_t>(offset);
  if (bk_vfs_lseek(fd, target, SEEK_SET) != target) return false;
  size_t got = 0;
  while (got < size) {
    const ssize_t n = bk_vfs_read(fd, destination + got, size - got);
    if (n <= 0) return false;
    got += static_cast<size_t>(n);
  }
  return true;
}

bool read_header(int fd, const char* path, uint8_t* header) {
  // SEEK_END walks the FAT chain of each multi-megabyte font.
  struct stat info{};
  const off_t length = bk_vfs_stat(path, &info) == 0 && S_ISREG(info.st_mode)
                           ? info.st_size : bk_vfs_lseek(fd, 0, SEEK_END);
  if (length < 40 || static_cast<uint64_t>(length) > kMaxFontBytes ||
      !read_at(fd, 0, header, 40)) return false;
  const uint16_t px = le16(header + 12);
  const uint32_t count = le32(header + 20);
  const uint32_t table = le32(header + 28), bitmap = le32(header + 32);
  return std::memcmp(header, "RFONT1\0", 8) == 0 && le16(header + 8) == 1 &&
         header[10] == 2 && px >= 8 && px <= 128 && count && table >= 40 &&
         table + uint64_t(count) * sizeof(Glyph) == bitmap &&
         uint64_t(bitmap) + le32(header + 24) == uint64_t(length) &&
         le32(header + 36) == uint32_t(length);
}

reader_err_t scan_fonts() {
  g_sd_fonts.clear();
  DIR* dir = bk_vfs_opendir(kFontDir);
  if (!dir) return READER_ERR_NOT_FOUND;
  while (struct dirent* entry = bk_vfs_readdir(dir)) {
    const std::string name(entry->d_name);
    if (name.empty() || name[0] == '.' || !suffix(name, ".rfont") ||
        name.size() >= sizeof(g_saved_sd_name)) continue;
    const std::string path = std::string(kFontDir) + "/" + name;
    const int fd = bk_vfs_open(path.c_str(), O_RDONLY);
    if (fd < 0) continue;
    uint8_t header[40];
    const bool valid = read_header(fd, path.c_str(), header);
    bk_vfs_close(fd);
    if (!valid) {
      PAL_LOGW(TAG, "ignoring invalid or non-2bpp font: %s", name.c_str());
      continue;
    }
    const auto px = static_cast<uint8_t>(le16(header + 12));
    const auto family = family_name(name, px);
    if (!family.empty()) g_sd_fonts.push_back({name, family, px});
  }
  bk_vfs_closedir(dir);
  std::sort(g_sd_fonts.begin(), g_sd_fonts.end(), [](const SdFontFile& a, const SdFontFile& b) {
    if (a.family != b.family) return a.family < b.family;
    if (a.px != b.px) return a.px < b.px;
    return a.name < b.name;
  });
  return READER_OK;
}

void release_sd_font_storage() {
  if (g_sd_glyph_storage != nullptr) pal_psram_free(g_sd_glyph_storage);
  if (g_sd_bitmap_storage != nullptr) pal_psram_free(g_sd_bitmap_storage);
  g_sd_glyph_storage = nullptr;
  g_sd_bitmap_storage = nullptr;
  g_sd_font = {};
  g_current_sd_name.clear();
  g_family.clear();
  g_current_font = &builtin();
  g_layout_hash_valid = false;
  g_current_face = Face::Sans;
}

void log_psram(const char* stage) {
  PAL_LOGI(TAG, "%s: psram free=%u largest=%u", stage,
           static_cast<unsigned>(pal_psram_free_size()),
           static_cast<unsigned>(pal_psram_largest_free_block()));
}

// Allocate one of the font's two backing arrays from PSRAM. The request is
// retried once after the safe reclaim hook has dropped cached gray buffers.
// The switch-prepare hook has already closed the reader and released the old
// font, so this is the first request in the clean window.
uint8_t* alloc_font_storage(size_t size, const char* what) {
  if (size == 0) return nullptr;
  PAL_LOGI(TAG, "font %s alloc begin: %u bytes", what, static_cast<unsigned>(size));
  log_psram("font alloc state");
  uint8_t* storage = static_cast<uint8_t*>(pal_psram_malloc(size));
  if (storage != nullptr) {
    log_psram("font alloc ok");
    return storage;
  }

  const size_t largest = pal_psram_largest_free_block();
  const size_t free_bytes = pal_psram_free_size();
  PAL_LOGW(TAG, "font %s PSRAM alloc of %u bytes failed (largest block %u, free %u); reclaiming",
           what, static_cast<unsigned>(size), static_cast<unsigned>(largest),
           static_cast<unsigned>(free_bytes));
  if (g_reclaim_hook != nullptr) g_reclaim_hook();
  storage = static_cast<uint8_t*>(pal_psram_malloc(size));
  if (storage == nullptr) {
    PAL_LOGE(TAG, "font %s of %u bytes cannot fit in PSRAM (largest block %u, free %u)",
             what, static_cast<unsigned>(size),
             static_cast<unsigned>(pal_psram_largest_free_block()),
             static_cast<unsigned>(pal_psram_free_size()));
    log_psram("font alloc failed");
  } else {
    log_psram("font alloc ok after reclaim");
  }
  return storage;
}

reader_err_t load_rfont(const std::string& name, uint8_t expected_px) {
  if (name.find('/') != std::string::npos || !suffix(name, ".rfont")) return READER_ERR_INVALID_ARG;
  const std::string path = std::string(kFontDir) + "/" + name;

  /* BK 上没有 newlib 的 FILE* 语义（bk_vfs 用 fd），统一走 bk_vfs_* 接口。 */
  const int fd = bk_vfs_open(path.c_str(), O_RDONLY);
  if (fd < 0) return READER_ERR_NOT_FOUND;
  uint8_t header[40];
  if (!read_header(fd, path.c_str(), header) || le16(header + 12) != expected_px) {
    bk_vfs_close(fd);
    return READER_ERR_INVALID_CRC;
  }
  const uint16_t px = le16(header + 12);
  const uint32_t count = le32(header + 20);
  const uint32_t bitmap_size = le32(header + 24);
  const uint32_t glyphs_offset = le32(header + 28);
  const uint32_t bitmap_offset = le32(header + 32);
  const size_t glyph_bytes = count * sizeof(Glyph);

  // Release the old font before requesting either replacement array. Holding
  // two large fonts would exceed the PSRAM budget; holding the old one while
  // the new one is requested also fragments the heap even when the total fits.
  release_sd_font_storage();
  log_psram("old font released");

  // Allocate the bitmap first: it is ~92% of the file and must get the largest
  // free block. The glyph table is then small enough to fit the other block.
  uint8_t* bitmap = alloc_font_storage(bitmap_size, "bitmap");
  if (bitmap_size != 0 && bitmap == nullptr) {
    bk_vfs_close(fd);
    return READER_ERR_NO_MEM;
  }
  uint8_t* glyph_memory = alloc_font_storage(static_cast<size_t>(glyph_bytes), "glyph table");
  if (glyph_memory == nullptr) {
    if (bitmap != nullptr) pal_psram_free(bitmap);
    bk_vfs_close(fd);
    return READER_ERR_NO_MEM;
  }

  const bool read_ok =
      read_at(fd, glyphs_offset, glyph_memory, static_cast<size_t>(glyph_bytes)) &&
      read_at(fd, bitmap_offset, bitmap, bitmap_size);
  bk_vfs_close(fd);
  if (!read_ok) {
    pal_psram_free(glyph_memory);
    if (bitmap != nullptr) pal_psram_free(bitmap);
    return READER_ERR_INVALID_SIZE;
  }

  const Glyph* glyphs = reinterpret_cast<const Glyph*>(glyph_memory);
  uint32_t previous = 0;
  for (uint32_t i = 0; i < count; ++i) {
    const Glyph& g = glyphs[i];
    const uint32_t row_bytes = (g.width + 3U) / 4U;
    if ((i != 0 && g.codepoint <= previous) ||
        static_cast<uint64_t>(g.offset) + g.size > bitmap_size ||
        g.size != static_cast<uint32_t>(row_bytes) * g.height ||
        g.width > 128 || g.height > 128 || g.advance < 0) {
      pal_psram_free(glyph_memory);
      if (bitmap != nullptr) pal_psram_free(bitmap);
      return READER_ERR_INVALID_CRC;
    }
    previous = g.codepoint;
  }

  g_sd_bitmap_storage = bitmap;
  g_sd_glyph_storage = glyph_memory;
  g_sd_font = {px, static_cast<uint16_t>((px * 3 + 1) / 2), le16(header + 16),
               static_cast<int16_t>(le16(header + 18)), count, bitmap_size,
               glyphs, bitmap, true};
  g_current_font = &g_sd_font;
  g_layout_hash_valid = false;
  g_current_face = Face::Serif;
  g_current_sd_name = name;
  g_family = family_name(name, px);
  PAL_LOGI(TAG, "loaded SD 3-level/2bpp font %s: %u glyphs, %u bitmap bytes (split storage)",
           name.c_str(), static_cast<unsigned>(count),
           static_cast<unsigned>(bitmap_size));
  return READER_OK;
}

// All candidates are metadata only. load_rfont releases the old buffers
// before allocating either replacement. Restore by filename on failure.
using Candidates = std::vector<const SdFontFile*>;

Candidates variants(const std::string& family, int preferred) {
  Candidates files;
  for (const auto& entry : g_sd_fonts)
    if (entry.family == family) files.push_back(&entry);
  std::sort(files.begin(), files.end(), [preferred](const SdFontFile* a, const SdFontFile* b) {
    const int da = std::abs(a->px - preferred), db = std::abs(b->px - preferred);
    if (da != db) return da < db;
    if (a->px != b->px) return a->px < b->px;
    return a->name < b->name;
  });
  return files;
}

reader_err_t activate(const Candidates& files, bool user) {
  if (files.empty()) return READER_ERR_NOT_FOUND;
  const std::string previous = g_current_sd_name;
  const uint8_t previous_size = current_size();
  if (user && g_switch_prepare_hook) g_switch_prepare_hook();
  reader_err_t result = READER_ERR_NOT_FOUND;
  for (const auto* file : files) {
    result = file->name == g_current_sd_name ? READER_OK : load_rfont(file->name, file->px);
    if (result != READER_OK) continue;
    if (!user) return READER_OK;
    result = settings::save(g_current_face, file->px, file->name.c_str());
    if (result != READER_OK) break;
    g_preferred_size = file->px;
    std::strcpy(g_saved_sd_name, file->name.c_str());  // length checked by scan_fonts
    g_auto_select = false;
    return READER_OK;
  }
  if (g_current_sd_name != previous) {
    if (previous.empty()) release_sd_font_storage();
    else if (load_rfont(previous, previous_size) != READER_OK)
      PAL_LOGW(TAG, "could not restore previous font %s", previous.c_str());
  }
  if (user) g_switch_failed = true;
  return result;
}

}  // namespace

const Font& ui_font(int px) {
  for (const auto& face : kUiFonts) {
    if (face.pixel_size == px) return face;
  }
  return builtin();
}
const Font& fallback_font() { return builtin(); }

reader_err_t cycle_size() {
  g_switch_failed = false;
  if (!sd_font_loaded()) return READER_ERR_NOT_FOUND;
  scan_fonts();
  Candidates next;
  for (const auto& file : g_sd_fonts)
    if (file.family == g_family && file.px > current_size()) next.push_back(&file);
  for (const auto& file : g_sd_fonts)
    if (file.family == g_family && file.px < current_size()) next.push_back(&file);
  return activate(next, true);
}

reader_err_t init() {
  release_sd_font_storage();
  g_sd_fonts.clear();
  g_switch_failed = false;
  Face face = Face::Serif;
  settings::load(face, g_preferred_size);
  const reader_err_t saved = settings::load_sd_font(g_saved_sd_name, sizeof(g_saved_sd_name));
  if (saved != READER_OK && saved != READER_ERR_NOT_FOUND) {
    PAL_LOGW(TAG, "read saved SD font name failed: %s", reader_err_name(saved));
  }
  g_auto_select = saved == READER_ERR_NOT_FOUND;
  if (saved != READER_OK) g_saved_sd_name[0] = 0;
  /* 此时还不能加载字体文件（SD 未挂载），app 会在挂载后调用
   * discover_sd_fonts()；这行日志用来区分“没保存”和“保存了但没加载”。 */
  PAL_LOGI(TAG, "saved SD font name: %s",
           g_saved_sd_name[0] != 0 ? g_saved_sd_name : "(none)");
  return READER_OK;
}
void release_sd_font() {
  release_sd_font_storage();
}

const Font& body_font() { if (!g_current_font) init(); return *g_current_font; }
const Font& gray4_body_font() { return body_font(); }
bool is_gray4_font(const Font& font) {
  return font.packed_2bpp;
}
bool body_font_is_gray4() { return is_gray4_font(body_font()); }
bool sd_font_loaded() { return g_sd_bitmap_storage != nullptr || g_sd_glyph_storage != nullptr; }
uint8_t body_font_bpp() { return body_font_is_gray4() ? 2 : 1; }

uint32_t body_font_layout_hash() {
  if (g_layout_hash_valid) return g_layout_hash;
  const Font& font = body_font();
  uint64_t hash = 1469598103934665603ULL;
  const auto mix = [&hash](uint32_t value) {
    for (int i = 0; i < 4; ++i) {
      hash ^= static_cast<uint8_t>(value >> (i * 8));
      hash *= 1099511628211ULL;
    }
  };
  mix(font.pixel_size);
  mix(font.line_height);
  mix(font.ascender);
  mix(static_cast<uint16_t>(font.descender));
  mix(font.glyph_count);
  for (uint32_t i = 0; i < font.glyph_count; ++i) {
    mix(font.glyphs[i].codepoint);
    mix(static_cast<uint16_t>(font.glyphs[i].advance));
  }
  g_layout_hash = static_cast<uint32_t>(hash ^ (hash >> 32));
  g_layout_hash_valid = true;
  return g_layout_hash;
}
Face current_face() { return g_current_face; }
uint8_t current_size() { return static_cast<uint8_t>(body_font().pixel_size); }
const char* current_font_name() { return g_current_sd_name.empty() ? "内置黑体" : g_current_sd_name.c_str(); }
const char* current_family() { return g_family.empty() ? "内置黑体" : g_family.c_str(); }
bool has_other_sizes() {
  for (const auto& entry : g_sd_fonts)
    if (entry.family == g_family && entry.px != current_size()) return true;
  return false;
}
bool last_switch_failed() { return g_switch_failed; }

reader_err_t set_font(Face face, uint8_t size) {
  g_switch_failed = false;
  if (face == Face::Serif) {
    scan_fonts();
    Candidates matches;
    for (const auto& file : g_sd_fonts)
      if (file.px == size && (g_family.empty() || g_family == file.family)) matches.push_back(&file);
    return activate(matches, true);
  }
  if (face != Face::Sans || size != builtin().pixel_size) return READER_ERR_INVALID_ARG;
  const auto result = settings::save(face, g_preferred_size, "");
  if (result != READER_OK) {
    g_switch_failed = true;
    return result;
  }
  if (g_switch_prepare_hook) g_switch_prepare_hook();
  release_sd_font_storage();
  g_auto_select = false;
  g_saved_sd_name[0] = 0;
  return READER_OK;
}

reader_err_t discover_sd_fonts() {
  const auto result = scan_fonts();
  if (result != READER_OK) return result;
  // An absent key means first use. An explicitly saved empty name means the
  // user selected the embedded face, even when a complete SD family exists.
  if (!g_auto_select && !g_saved_sd_name[0]) return READER_OK;
  std::string family = g_auto_select ? "Siyuan-Song" : family_name(g_saved_sd_name);
  if (family.empty()) return READER_ERR_NOT_FOUND;
  for (const auto& entry : g_sd_fonts)
    if (entry.name == g_saved_sd_name) family = entry.family;
  return activate(variants(family, g_preferred_size), false);
}

reader_err_t select_next_font() {
  g_switch_failed = false;
  if (scan_fonts() != READER_OK) return READER_ERR_NOT_FOUND;
  Candidates next;
  std::string last;
  for (const auto& entry : g_sd_fonts) {
    if (entry.family <= g_family || entry.family == last) continue;
    last = entry.family;
    const auto family = variants(last, g_preferred_size);
    next.insert(next.end(), family.begin(), family.end());
  }
  if (next.empty() && sd_font_loaded()) return set_font(Face::Sans, builtin().pixel_size);
  return activate(next, true);
}

void set_psram_reclaim_hook(PSRAMReclaimHook hook) { g_reclaim_hook = hook; }
void set_font_switch_prepare_hook(FontSwitchPrepareHook hook) { g_switch_prepare_hook = hook; }
const FontInfo* available_fonts() { return kFonts; }
int available_font_count() { return kFontCount; }
}  // namespace reader::font
