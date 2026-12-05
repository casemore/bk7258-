#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <new>
#include <string_view>
#include <vector>

#ifdef READER_PLATFORM_BK
#include "pal/pal_mem.h"
#endif

#include "font_engine.h"

namespace reader::layout {

struct GlyphPlacement {
  uint32_t codepoint = 0;
  uint64_t source_offset = 0;
  int x = 0;
};

// Container used for a page's glyph list. A page allocates a handful of tiny
// vectors, and on platforms that route small allocations to internal RAM this
// fragments the internal heap: indexing a large book allocated and freed ~23 of
// them per page until the internal heap was too fragmented to serve anything,
// while the PSRAM still had megabytes free. These vectors are short-lived and
// never touched by DMA, so the indexer can point them at PSRAM instead.
#ifdef READER_PLATFORM_BK
template <typename T> struct PageAllocator {
  using value_type = T;
  PageAllocator() = default;
  template <typename U> PageAllocator(const PageAllocator<U>&) {}
  T* allocate(std::size_t count) {
    void* memory = pal_psram_malloc(count * sizeof(T));
    if (memory == nullptr) memory = malloc(count * sizeof(T));
    if (memory == nullptr) {
      // Never hand a null pointer back to std::vector. Surface the failure the
      // same way a failed operator new would, so the index build reports
      // READER_ERR_NO_MEM instead of faulting.
      if (std::new_handler handler = std::get_new_handler()) handler();
      abort();
    }
    return static_cast<T*>(memory);
  }
  void deallocate(T* ptr, std::size_t) { pal_psram_free(ptr); }
  template <typename U> bool operator==(const PageAllocator<U>&) const { return true; }
  template <typename U> bool operator!=(const PageAllocator<U>&) const { return false; }
};
using GlyphVector = std::vector<GlyphPlacement, PageAllocator<GlyphPlacement>>;
#else
using GlyphVector = std::vector<GlyphPlacement>;
#endif

struct Line {
  GlyphVector glyphs;
  uint64_t source_begin = 0;
  uint64_t source_end = 0;
  bool wrapped = false;
};

struct Page {
  std::vector<Line> lines;
  size_t consumed_bytes = 0;
  // Number of lines this page holds, independent of whether their glyphs were
  // recorded. `lines` is EMPTY whenever collect_glyphs is false -- which is how
  // the indexer lays out a whole book -- so nothing may infer "the page is
  // full" from lines.size(). Doing that made every UTF-8 index build stall on
  // the first page that did not end on a chapter title: it saw 0 lines, decided
  // it needed more input, never advanced, buffered three blocks and aborted
  // with "layout is not advancing".
  int line_count = 0;
  // Set when the page stopped early because a chapter title was found. Such a
  // page is deliberately shorter than a full page, so callers that wait for a
  // full page before starting a new one (the indexer) must treat this as a
  // finished page rather than waiting for more input.
  bool ended_at_chapter_break = false;
  // Set when the page ended at an EPUB structural marker, or when the page is
  // itself an image page. Like ended_at_chapter_break, this makes a short page
  // a finished page.
  bool forced_break = false;
  // A marker at the start of the page (or of the remaining buffer) has not been
  // fully buffered yet. The indexer refills instead of accepting the page.
  bool needs_more_input = false;
};

// Advance of a glyph outside the BMP, where the 64 KiB per-codepoint table
// cannot reach. Entries are sorted by codepoint. The indexer builds this from
// the real font before it releases the font's storage, so that a rare
// character such as a CJK Extension B ideograph is measured with its real
// width instead of the notdef fallback. Without it the index build and the
// renderer disagreed about where a line broke.
struct ExtendedAdvance {
  uint32_t codepoint;
  uint8_t advance;
};

struct Config {
  int width = 0;
  int height = 0;
  int line_height = 0;
  int tab_columns = 4;
  uint64_t source_offset = 0;
  bool beginning_of_file = false;
  const uint8_t* bmp_advances = nullptr;
  bool position_glyphs = true;
  // When set, a chapter title line may only be placed on the first line of a
  // page. If one is reached after any other line has started, the page ends
  // right before it and consumed_bytes points at the title. The caller decides
  // whether that in-page break is taken (index building) or ignored (rendering
  // an already indexed page).
  bool break_before_chapter = false;
  // When false, only the page boundary is computed: no Line objects are kept
  // and no GlyphPlacement is recorded. The indexer needs nothing but
  // consumed_bytes and ended_at_chapter_break, and recording the glyphs for a
  // whole book means ~11 million 24-byte writes that are thrown away again.
  // The pagination rules are identical either way, they are the same code.
  bool collect_glyphs = true;
  // Advances for codepoints above U+FFFF; see ExtendedAdvance.
  //
  // New fields go at the END of this struct: several call sites initialise it
  // positionally, and inserting a field in the middle silently reinterprets
  // every initialiser after it. That is how an earlier edit turned
  // break_before_chapter off and collect_glyphs on without failing to compile.
  const ExtendedAdvance* extended_advances = nullptr;
  size_t extended_count = 0;
  // EPUB mode: lines starting with 0x0C (chapter) or 0x0E (image) are
  // structural markers rather than text. Chapter markers are invisible and
  // force a page start; image markers make the page an image page. The
  // heuristic chapter detector is disabled in this mode.
  bool markers = false;
};

// Lays out at most one page. consumed_bytes always ends on a UTF-8 boundary
// and is the exact source-file distance to the next page.
Page layout_page(std::string_view utf8, const font::Font& font, Config config);

// Same as layout_page() but reuses the caller's Page. The lines it already
// owns are recycled, keeping their glyph capacity, so repeated calls do not
// churn the (small, easily fragmented) internal heap. The indexer calls this
// once per page while walking a whole book.
void layout_page_into(Page& page, std::string_view utf8, const font::Font& font, Config config);

// True when the line starting at `offset` (which must be a line start) looks
// like a chapter title. Shared by the indexer and the chapter scanner so both
// agree on what ends a chapter page.
bool is_chapter_title_line(std::string_view utf8, size_t offset);

}  // namespace reader::layout
