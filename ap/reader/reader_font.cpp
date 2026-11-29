#include "reader_font.h"

#include <algorithm>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "pal/pal_log.h"
#include "pal/pal_mem.h"
#include "font_settings.h"
#include "font_ui_32.h"
#include "bk_vfs_shim.h"

namespace reader::font {
namespace {
constexpr char TAG[] = "font";
constexpr char kFontDir[] = "/sdcard/reader/fonts";
constexpr size_t kMaxFontBytes = 24U * 1024U * 1024U;

static_assert(sizeof(Glyph) == sizeof(font_ui_32_glyph_t));
static_assert(sizeof(Glyph) == 24);

const Font& adapt_ui_32() {
  static const Font font{font_ui_32.pixel_size, font_ui_32.line_height,
      font_ui_32.ascender, static_cast<int16_t>(font_ui_32.descender),
      font_ui_32.glyph_count, font_ui_32.bitmap_size,
      reinterpret_cast<const Glyph*>(font_ui_32.glyphs), font_ui_32.bitmap};
  return font;
}

const FontInfo kFonts[] = {
    {Face::Serif, 32, "内置保底字体", adapt_ui_32},
};
constexpr int kFontCount = sizeof(kFonts) / sizeof(kFonts[0]);
Face g_current_face = Face::Serif;
uint8_t g_current_size = 32;
const Font* g_current_font = nullptr;
Font g_sd_font{};
// The glyph table and the bitmap are independent arrays in the .rfont format:
// the Font object stores them as two pointers, so they do not need one giant
// allocation. Keeping them separate lets a 6.5 MiB font load into, for example,
// a 6 MiB bitmap block plus a 0.5 MiB glyph block instead of requiring a single
// 6.5 MiB contiguous block. That is what makes switching robust on a PSRAM heap
// split by a few KiB of long-lived allocations.
uint8_t* g_sd_glyph_storage = nullptr;
uint8_t* g_sd_bitmap_storage = nullptr;
bool g_sd_gray4 = false;
uint8_t g_sd_bpp = 0;
struct SdFontFile {
  std::string name;
  uint8_t bpp = 0;
};
std::vector<SdFontFile> g_sd_fonts;
uint8_t g_required_bpp = 0;
std::string g_current_sd_name;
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
std::string font_base_name(const std::string& name) {
  std::string stem = name;
  if (suffix(stem, ".rfont")) stem.resize(stem.size() - std::strlen(".rfont"));
  for (const char* tail : {"-1bpp", "-2bpp", "_1bpp", "_2bpp"}) {
    if (suffix(stem, tail)) return stem.substr(0, stem.size() - std::strlen(tail));
  }
  return stem;
}
const SdFontFile* find_font_entry(const std::string& name) {
  for (const auto& entry : g_sd_fonts) if (entry.name == name) return &entry;
  return nullptr;
}
const SdFontFile* find_variant(const std::string& current_name, uint8_t bpp) {
  const std::string base = font_base_name(current_name);
  for (const auto& entry : g_sd_fonts) {
    if (entry.bpp == bpp && font_base_name(entry.name) == base) return &entry;
  }
  return nullptr;
}
const SdFontFile* find_first_with_bpp(uint8_t bpp) {
  for (const auto& entry : g_sd_fonts) if (entry.bpp == bpp) return &entry;
  return nullptr;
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

bool read_rfont_bpp(const std::string& path, uint8_t& bpp) {
  const int fd = bk_vfs_open(path.c_str(), O_RDONLY);
  if (fd < 0) return false;
  uint8_t header[40]{};
  const bool ok = read_at(fd, 0, header, sizeof(header));
  bk_vfs_close(fd);
  if (!ok) return false;
  const uint8_t magic[8] = {'R','F','O','N','T','1',0,0};
  if (std::memcmp(header, magic, 8) != 0 || le16(header + 8) != 1) return false;
  bpp = header[10];
  return bpp == 1 || bpp == 2;
}

void release_sd_font_storage() {
  if (g_sd_glyph_storage != nullptr) pal_psram_free(g_sd_glyph_storage);
  if (g_sd_bitmap_storage != nullptr) pal_psram_free(g_sd_bitmap_storage);
  g_sd_glyph_storage = nullptr;
  g_sd_bitmap_storage = nullptr;
  g_sd_font = {};
  g_sd_gray4 = false;
  g_sd_bpp = 0;
  g_current_sd_name.clear();
  g_current_font = &adapt_ui_32();
  g_current_face = Face::Serif;
  g_current_size = 32;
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

reader_err_t load_rfont(const std::string& name) {
  if (name.find('/') != std::string::npos || !suffix(name, ".rfont")) return READER_ERR_INVALID_ARG;
  const std::string path = std::string(kFontDir) + "/" + name;

  /* BK 上没有 newlib 的 FILE* 语义（bk_vfs 用 fd），统一走 bk_vfs_* 接口。 */
  const int fd = bk_vfs_open(path.c_str(), O_RDONLY);
  if (fd < 0) return READER_ERR_NOT_FOUND;
  const off_t raw_size = bk_vfs_lseek(fd, 0, SEEK_END);
  if (raw_size < 40 || static_cast<size_t>(raw_size) > kMaxFontBytes) {
    bk_vfs_close(fd);
    return READER_ERR_INVALID_SIZE;
  }
  const size_t size = static_cast<size_t>(raw_size);
  PAL_LOGI(TAG, "loading SD font %s: %u bytes", name.c_str(), static_cast<unsigned>(size));

  uint8_t header[40];
  if (!read_at(fd, 0, header, sizeof(header))) {
    bk_vfs_close(fd);
    return READER_ERR_INVALID_SIZE;
  }
  const uint8_t magic[8] = {'R','F','O','N','T','1',0,0};
  const uint16_t version = le16(header + 8);
  const uint8_t bpp = header[10];
  const uint32_t count = le32(header + 20);
  const uint32_t bitmap_size = le32(header + 24);
  const uint32_t glyphs_offset = le32(header + 28);
  const uint32_t bitmap_offset = le32(header + 32);
  const uint32_t file_size = le32(header + 36);
  const uint64_t glyph_bytes = static_cast<uint64_t>(count) * sizeof(Glyph);
  const uint64_t glyph_end = static_cast<uint64_t>(glyphs_offset) + glyph_bytes;
  if (std::memcmp(header, magic, 8) != 0 || version != 1 ||
      (bpp != 1 && bpp != 2) || count == 0 ||
      glyphs_offset < sizeof(header) || glyph_end != bitmap_offset ||
      static_cast<uint64_t>(bitmap_offset) + bitmap_size != size || file_size != size) {
    bk_vfs_close(fd);
    return READER_ERR_INVALID_CRC;
  }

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
    const uint32_t row_bytes = bpp == 2 ? (g.width + 3U) / 4U
                                        : (g.width + 7U) / 8U;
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
  g_sd_font = {le16(header + 12), le16(header + 14), le16(header + 16),
               static_cast<int16_t>(le16(header + 18)), count, bitmap_size,
               glyphs, bitmap};
  g_sd_gray4 = (bpp == 2);
  g_sd_bpp = bpp;
  g_current_font = &g_sd_font;
  g_current_size = g_sd_font.pixel_size;
  g_current_sd_name = name;
  PAL_LOGI(TAG, "loaded SD %s font %s: %u glyphs, %u bitmap bytes (split storage)",
           bpp == 2 ? "gray4/2bpp" : "mono/1bpp", name.c_str(),
           static_cast<unsigned>(count), static_cast<unsigned>(bitmap_size));
  return READER_OK;
}

const FontInfo* find_font_info(Face face, uint8_t size) {
  for (const auto& item : kFonts) if (item.face == face && item.pixel_size == size) return &item;
  return nullptr;
}
}  // namespace

const Glyph* find(const Font& font, uint32_t codepoint) {
  uint32_t low = 0, high = font.glyph_count;
  while (low < high) { const uint32_t mid = low + (high-low)/2;
    if (font.glyphs[mid].codepoint < codepoint) low = mid + 1; else high = mid; }
  return low < font.glyph_count && font.glyphs[low].codepoint == codepoint ? &font.glyphs[low] : nullptr;
}
int advance(const Font& font, uint32_t cp) {
  const Glyph* g = find(font, cp); if (g) return g->advance;
  g = find(font, 0xfffd); return g ? g->advance : font.pixel_size;
}

reader_err_t init() {
  Face face = Face::Serif; uint8_t size = 32; settings::load(face, size);
  const FontInfo* info = find_font_info(face, size); if (!info) info = &kFonts[0];
  g_current_face = info->face; g_current_size = info->pixel_size; g_current_font = &info->get_font();
  const reader_err_t saved = settings::load_sd_font(g_saved_sd_name, sizeof(g_saved_sd_name));
  if (saved != READER_OK && saved != READER_ERR_NOT_FOUND) {
    PAL_LOGW(TAG, "read saved SD font name failed: %s", reader_err_name(saved));
  }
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
  return g_sd_gray4 && g_sd_font.bitmap != nullptr && font.bitmap == g_sd_font.bitmap;
}
bool body_font_is_gray4() { return is_gray4_font(body_font()); }
bool sd_font_loaded() { return g_sd_bitmap_storage != nullptr || g_sd_glyph_storage != nullptr; }
uint8_t body_font_bpp() { return sd_font_loaded() ? g_sd_bpp : 1; }

uint32_t body_font_layout_hash() {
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
  return static_cast<uint32_t>(hash ^ (hash >> 32));
}
Face current_face() { return g_current_face; }
uint8_t current_size() { return g_current_size; }
const char* current_font_name() { return g_current_sd_name.empty() ? "内置保底字体" : g_current_sd_name.c_str(); }

reader_err_t set_font(Face face, uint8_t size) {
  if (g_switch_prepare_hook != nullptr) g_switch_prepare_hook();
  const FontInfo* info = find_font_info(face, size); if (!info) info = &kFonts[0];
  release_sd_font_storage(); g_current_face = face; g_current_size = size; g_current_font = &info->get_font();
  g_saved_sd_name[0] = 0; settings::save_sd_font(""); return settings::save(face, size);
}

reader_err_t discover_sd_fonts() {
  g_sd_fonts.clear(); DIR* dir = bk_vfs_opendir(kFontDir); if (!dir) return READER_ERR_NOT_FOUND;
  while (struct dirent* entry = bk_vfs_readdir(dir)) {
    const std::string name(entry->d_name);
    if (name.empty() || name[0] == '.' || !suffix(name, ".rfont")) continue;
    const std::string path = std::string(kFontDir) + "/" + name;
    uint8_t bpp = 0;
    if (!read_rfont_bpp(path, bpp)) {
      PAL_LOGW(TAG, "ignoring invalid rfont: %s", name.c_str());
      continue;
    }
    g_sd_fonts.push_back({name, bpp});
  }
  bk_vfs_closedir(dir);
  std::sort(g_sd_fonts.begin(), g_sd_fonts.end(),
            [](const SdFontFile& left, const SdFontFile& right) {
              return left.name < right.name;
            });

  if (g_saved_sd_name[0]) {
    const SdFontFile* saved = find_font_entry(g_saved_sd_name);
    if (saved == nullptr) {
      PAL_LOGW(TAG, "saved SD font is unavailable: %s", g_saved_sd_name);
      return READER_ERR_NOT_FOUND;
    }
    const SdFontFile* choice = saved;
    if (g_required_bpp != 0 && saved->bpp != g_required_bpp) {
      choice = find_variant(saved->name, g_required_bpp);
      if (choice == nullptr) choice = find_first_with_bpp(g_required_bpp);
      if (choice == nullptr) {
        PAL_LOGW(TAG, "no %u bpp font available; keeping current selection",
                 static_cast<unsigned>(g_required_bpp));
        return READER_ERR_NOT_FOUND;
      }
      PAL_LOGI(TAG, "saved font %s is %u bpp; using variant %s for %u bpp mode",
               saved->name.c_str(), static_cast<unsigned>(saved->bpp),
               choice->name.c_str(), static_cast<unsigned>(g_required_bpp));
    }
    if (g_sd_bitmap_storage != nullptr && g_current_sd_name == choice->name) return READER_OK;
    return load_rfont(choice->name);
  }
  return READER_OK;
}

reader_err_t select_next_font() {
  /* Settings 里第一次按字体项时还没有人扫过卡：discover_sd_fonts() 只在
   * 打开书籍/建索引时调用，所以这里按需扫描一次。 */
  if (g_sd_fonts.empty()) {
    const reader_err_t scan = discover_sd_fonts();
    if (scan != READER_OK && scan != READER_ERR_NOT_FOUND) {
      PAL_LOGW(TAG, "scan SD fonts failed: %s", reader_err_name(scan));
    }
  }
  if (g_sd_fonts.empty()) return READER_ERR_NOT_FOUND;

  // Cycle only fonts matching the current antialias mode: 1bpp and 2bpp
  // variants of the same face are kept in separate rotation groups.
  std::vector<const SdFontFile*> candidates;
  for (const auto& entry : g_sd_fonts) {
    if (g_required_bpp == 0 || entry.bpp == g_required_bpp) candidates.push_back(&entry);
  }
  if (candidates.empty()) {
    PAL_LOGW(TAG, "no %u bpp fonts to cycle", static_cast<unsigned>(g_required_bpp));
    return READER_ERR_NOT_FOUND;
  }

  // Drop every reconstructible PSRAM buffer owned by the app before the old
  // font is released and the new contiguous block is requested. This is the
  // only safe place for that: discover_sd_fonts() also loads fonts during an
  // index build, and closing the reader from a generic reclaim hook there
  // would pull the file and index out from under the builder.
  if (g_switch_prepare_hook != nullptr) g_switch_prepare_hook();

  size_t index = 0;
  for (size_t i = 0; i < candidates.size(); ++i) {
    if (candidates[i]->name == g_current_sd_name) {
      index = (i + 1) % candidates.size();
      break;
    }
  }

  /* 目录里可能有本固件读不了的字体（例如生成不完整的文件），逐个别尝试、
   * 坏文件跳过，避免永远卡在同一个文件上。 */
  reader_err_t result = READER_ERR_NOT_FOUND;
  for (size_t attempt = 0; attempt < candidates.size(); ++attempt) {
    const SdFontFile* candidate = candidates[(index + attempt) % candidates.size()];
    result = load_rfont(candidate->name);
    if (result == READER_OK) {
      std::strncpy(g_saved_sd_name, candidate->name.c_str(), sizeof(g_saved_sd_name) - 1);
      g_saved_sd_name[sizeof(g_saved_sd_name) - 1] = 0;
      return settings::save_sd_font(g_saved_sd_name);
    }
    PAL_LOGW(TAG, "SD font %s unusable: %s", candidate->name.c_str(),
             reader_err_name(result));
  }
  return result;
}

reader_err_t set_required_bpp(uint8_t bpp) {
  if (bpp != 1 && bpp != 2) return READER_ERR_INVALID_ARG;
  g_required_bpp = bpp;
  if (!sd_font_loaded() || g_sd_bpp == bpp) return READER_OK;

  /* 切换 bpp 需要字体表来决定候选；开机时 discover 只负责恢复保存的字体。 */
  if (g_sd_fonts.empty()) {
    const reader_err_t scan = discover_sd_fonts();
    if (scan != READER_OK && scan != READER_ERR_NOT_FOUND) {
      PAL_LOGW(TAG, "scan SD fonts failed: %s", reader_err_name(scan));
    }
  }

  const std::string previous_name = g_current_sd_name;
  const SdFontFile* choice = find_variant(previous_name, bpp);
  if (choice == nullptr) choice = find_first_with_bpp(bpp);
  if (choice == nullptr) {
    PAL_LOGW(TAG, "no %u bpp font available; keeping %s",
             static_cast<unsigned>(bpp), previous_name.c_str());
    return READER_ERR_NOT_FOUND;
  }
  if (g_switch_prepare_hook != nullptr) g_switch_prepare_hook();
  const reader_err_t result = load_rfont(choice->name);
  if (result != READER_OK) {
    PAL_LOGW(TAG, "cannot switch to %u bpp font %s: %s", static_cast<unsigned>(bpp),
             choice->name.c_str(), reader_err_name(result));
    // load_rfont() releases the old font before allocating the replacement.
    // Put the previous variant back so a failed mode toggle does not leave the
    // UI on the embedded fallback.
    if (!previous_name.empty()) load_rfont(previous_name);
    return result;
  }
  std::strncpy(g_saved_sd_name, choice->name.c_str(), sizeof(g_saved_sd_name) - 1);
  g_saved_sd_name[sizeof(g_saved_sd_name) - 1] = 0;
  settings::save_sd_font(g_saved_sd_name);
  return READER_OK;
}
void set_psram_reclaim_hook(PSRAMReclaimHook hook) { g_reclaim_hook = hook; }
void set_font_switch_prepare_hook(FontSwitchPrepareHook hook) { g_switch_prepare_hook = hook; }
const FontInfo* available_fonts() { return kFonts; }
int available_font_count() { return kFontCount; }
}  // namespace reader::font
