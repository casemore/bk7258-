#ifndef font_ui_32_H
#define font_ui_32_H
#include <stdint.h>
#ifdef __cplusplus
extern "C" {
#endif

typedef struct { uint32_t codepoint; uint16_t width, height; int16_t bearing_x, bearing_y, advance; uint32_t offset; uint32_t size; } font_ui_32_glyph_t;
typedef struct { uint16_t pixel_size, line_height, ascender, descender; uint32_t glyph_count, bitmap_size; const font_ui_32_glyph_t* glyphs; const uint8_t* bitmap; } font_ui_32_font_t;
extern const font_ui_32_font_t font_ui_32;
extern const font_ui_32_glyph_t font_ui_32_glyphs[];
extern const uint8_t font_ui_32_bitmap[];

#ifdef __cplusplus
}
#endif
#endif
