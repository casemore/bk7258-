// READER 字形查询实现（平台无关，可在宿主机单测）
#include "font_engine.h"

namespace reader::font {
namespace {

constexpr uint32_t kReplacement = 0xfffd;

}  // namespace

const Glyph* find(const Font& font, uint32_t codepoint) {
  if (font.glyphs == nullptr || font.glyph_count == 0) return nullptr;

  uint32_t lo = 0;
  uint32_t hi = font.glyph_count;
  while (lo < hi) {
    const uint32_t mid = lo + (hi - lo) / 2;
    const Glyph& glyph = font.glyphs[mid];
    if (glyph.codepoint == codepoint) return &glyph;
    if (glyph.codepoint < codepoint) {
      lo = mid + 1;
    } else {
      hi = mid;
    }
  }
  return nullptr;
}

int advance(const Font& font, uint32_t codepoint) {
  if (const Glyph* glyph = find(font, codepoint)) return glyph->advance;
  if (codepoint != kReplacement) {
    if (const Glyph* fallback = find(font, kReplacement)) return fallback->advance;
  }
  // 没有任何可用字形时按 1px EM 的一半保守估算，避免整行宽度为 0。
  return (font.pixel_size > 1) ? (font.pixel_size / 2) : 1;
}

}  // namespace reader::font
