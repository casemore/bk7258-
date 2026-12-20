#pragma once

#include "pal/pal_err.h"

#include <cstddef>
#include <cstdint>


namespace reader::font {

// ── Glyph / Font types (match generated C struct layout) ──────────

struct Glyph {
  uint32_t codepoint;
  uint16_t width;
  uint16_t height;
  int16_t bearing_x;
  int16_t bearing_y;
  int16_t advance;
  uint32_t offset;
  uint32_t size;
};

struct Font {
  uint16_t pixel_size;
  uint16_t line_height;
  uint16_t ascender;
  int16_t descender;
  uint32_t glyph_count;
  uint32_t bitmap_size;
  const Glyph* glyphs;
  const uint8_t* bitmap;
};

const Glyph* find(const Font& font, uint32_t codepoint);
int advance(const Font& font, uint32_t codepoint);

// ── Font face & size selection ────────────────────────────────────

enum class Face : uint8_t { Serif = 0, Sans = 1 };

// Available pixel sizes for each face.
constexpr uint8_t kSizes[] = {32};
constexpr int kSizeCount = sizeof(kSizes) / sizeof(kSizes[0]);

struct FontInfo {
  Face face;
  uint8_t pixel_size;
  const char* display_name;  // e.g. "宋体 32px"
  const Font& (*get_font)(); // factory function pointer
};

// Returns the currently selected body font. SD fonts are packed 2bpp with
// three coverage levels (0/1/3, fontconv --render gray3). The embedded
// fallback remains 1bpp and is drawn through the same TextAA API as 0/3.
const Font& body_font();

// Font used by the TextAA reader renderer. It is the same object as
// body_font(); the embedded 1bpp fallback is promoted to coverage 0/3.
const Font& gray4_body_font();

// True only when `font` is the loaded SD font and its bitmap is packed 2bpp.
bool is_gray4_font(const Font& font);

// UI remains 1bpp. Gray4 glyph coverage is thresholded for UI rendering.
bool body_font_is_gray4();

// True while a usable SD font is loaded (1bpp or 2bpp). Index construction uses
// this to decide whether the large font storage must be released temporarily.
bool sd_font_loaded();

// 2 when a packed-2bpp SD font is loaded; 1 only for the embedded fallback.
uint8_t body_font_bpp();

// Hash of the metrics that affect pagination (glyph codepoints and advances).
// The RIDX layout signature includes it so switching between two font files
// with the same nominal size but different hinting cannot reuse an index whose
// page boundaries were computed for the other font.
uint32_t body_font_layout_hash();

// Discover binary fonts after the SD card is mounted. Only packed 2bpp
// 3-gray files are accepted for the TextAA reading path.
reader_err_t discover_sd_fonts();
const char* current_font_name();
reader_err_t select_next_font();

// Release the SD font before large image operations. The next boot will reload
// the persisted selection after the SD card is mounted.
void release_sd_font();

// Register a callback invoked once if loading a font cannot find a large enough
// contiguous PSRAM block. The callback should release reclaimable PSRAM (for
// example a cached gray shadow or reader gray frame) so the load can be retried.
// This recovers from heap fragmentation instead of failing with READER_ERR_NO_MEM.
using PSRAMReclaimHook = void (*)();
void set_psram_reclaim_hook(PSRAMReclaimHook hook);

// Called before a user-requested font switch starts. The application uses this
// to drop its own large, reconstructible PSRAM working set (reader index, page
// cache, gray buffers) before the old font is released. It must not allocate.
using FontSwitchPrepareHook = void (*)();
void set_font_switch_prepare_hook(FontSwitchPrepareHook hook);

// Returns the currently selected face and size.
Face current_face();
uint8_t current_size();

// Switch to a different font. Saves to NVS and updates the cached font.
// Returns READER_OK on success, READER_ERR_INVALID_ARG if the combination is invalid.
reader_err_t set_font(Face face, uint8_t size);

// Initialize font system from NVS. Called once at startup.
reader_err_t init();

// List of all available fonts.
const FontInfo* available_fonts();
int available_font_count();

}  // namespace reader::font