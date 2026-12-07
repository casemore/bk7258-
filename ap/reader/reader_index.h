#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#ifdef READER_PLATFORM_BK
#include <cstdlib>
#include <deque>
#include <new>

#include "pal/pal_mem.h"
#endif

namespace reader::text::index_format {

#ifdef READER_PLATFORM_BK
template <typename T> struct PsramAllocator {
  using value_type = T;

  PsramAllocator() = default;
  template <typename U> PsramAllocator(const PsramAllocator<U>&) {}

  T* allocate(std::size_t count) {
    void* memory = pal_psram_malloc(count * sizeof(T));
    if (memory == nullptr) {
      // The allocator contract says a failed allocation must throw. Returning
      // nullptr here let std::deque write through a null pointer and
      // hard-fault the device with no diagnostic at all. Hand the failure to
      // the installed new-handler instead: the index build installs one that
      // unwinds the build and reports READER_ERR_NO_MEM. (The *nothrow*
      // operator new overload would call the same handler, which would recurse
      // through this code.)
      const std::new_handler handler = std::get_new_handler();
      if (handler != nullptr) handler();
      // No handler, or it returned without freeing anything: nothing left to
      // try, so stop here rather than returning a null pointer to a container.
      abort();
    }
    return static_cast<T*>(memory);
  }
  void deallocate(T* ptr, std::size_t) { pal_psram_free(ptr); }

  template <typename U>
  bool operator==(const PsramAllocator<U>&) const { return true; }
  template <typename U>
  bool operator!=(const PsramAllocator<U>&) const { return false; }
};
// A vector eventually needs one increasingly large contiguous PSRAM block.
// The loaded SD font occupies the largest block and leaves enough total free
// memory but not necessarily a contiguous 64+ KiB region. A deque keeps the
// index in small PSRAM blocks while preserving random-access iterators.
using OffsetVector = std::deque<uint64_t, PsramAllocator<uint64_t>>;
#else
using OffsetVector = std::vector<uint64_t>;
#endif

constexpr uint32_t kMagic = 0x58444952;  // "RIDX" little-endian
// On-disk container version. Only changes when the byte layout of the index
// file itself changes; pagination behaviour is covered by kPaginationVersion.
constexpr uint16_t kVersion = 5;
constexpr uint16_t kHeaderSize = 40;

// Version of the pagination rules (page splitting in text_layout.cpp and
// chapter boundary alignment in insert_chapter_breaks). It is folded into
// layout_signature(), so bumping it invalidates every cached index built by
// older rules without renumbering the on-disk format.
//   1: initial (chapter breaks could delete a dense page boundary, which made
//      pages truncate and silently skip text after a chapter start)
//   2: chapter breaks only insert boundaries; no layout boundary is dropped
//   3: chapter titles are placed while laying out (always line 0 of a page),
//      so chapter pages are full and a title is never split across pages
//   4: UTF-16 index builds no longer double-advance the raw cursor at every
//      transcode window. Indexes built by rule 3 for UTF-16 files have a page
//      span of one whole window after each window boundary (27-53 KB instead of
//      ~1 KB), which read_page() rejects, so the book opened with 0 readable
//      pages. Such an index still passes decode()'s range and ordering checks,
//      hence this bump.
//   5: the UTF-16 transcode window keeps the BOM. Dropping it made every page
//      start 2 raw bytes early, so page N opened with page N-1's trailing
//      newline; that newline took a line of its own and pushed the last line of
//      the page off the bottom, losing characters at every page break.
//   6: a UTF-16 page that ran out of transcode window (or of a 512 KiB read
//      block) is no longer committed as a short page. Such a page held only the
//      couple of lines left before an arbitrary byte offset, and the next page
//      resumed mid-sentence, so every window boundary cut a paragraph in half.
//      Pages built by rule 5 keep those fragments, hence this bump.
//   7: an EPUB page holding nothing but an invisible chapter marker is no longer
//      committed when the read block ended right after the marker. Such a page
//      (a few dozen bytes) drew as a blank page at the start of the chapter.
//      Pages built by rule 6 keep those blank pages, hence this bump.
//   8: the chapter-title page break now requires visible text on the page, not
//      merely a laid-out line. A book that leaves a blank line before a title
//      used to get a page holding only that newline, which drew as a blank page
//      before the chapter (实教28.txt page 348, 2 bytes). Pages built by rule 7
//      keep those blank pages, hence this bump.
constexpr uint32_t kPaginationVersion = 8;

struct Metadata {
  uint64_t file_size = 0;
  uint64_t modified_time = 0;
  uint64_t layout_signature = 0;
};

struct ChapterRecord {
  uint64_t offset = 0;
  std::string title;
};

uint32_t crc32(const uint8_t* data, size_t size);
// Checks only the fixed header (magic, container version, file size, mtime,
// layout signature). decode() runs exactly this check first, so a caller that
// wants to know "would this cache be rejected?" without reading the page table
// can call it with the first kHeaderSize bytes.
bool header_matches(const uint8_t* bytes, size_t size, const Metadata& expected);
// Signature of everything that determines page boundaries for a given file:
// the geometry, the font metrics, the encoding and kPaginationVersion. A cache
// whose signature differs from the freshly computed one is discarded.
uint64_t layout_signature(int width, int height, int line_height,
                          int font_size, int tab_columns, uint32_t font_glyph_count,
                          uint32_t encoding = 0, uint32_t font_metrics_hash = 0);

bool encode(const Metadata& metadata, const OffsetVector& offsets,
            const std::vector<ChapterRecord>& chapters,
            std::vector<uint8_t>& bytes);
bool decode(const uint8_t* bytes, size_t size, const Metadata& expected,
            OffsetVector& offsets,
            std::vector<ChapterRecord>& chapters);

// Re-aligns page offsets so every chapter starts on a new page.
// chapter_offsets must be sorted ascending (file order).
//
// Rules:
// - a chapter already at a page boundary is left alone
// - the first chapter adjacent to a BOM near the file start (< 8 bytes)
//   does not get a break, so no empty first page is created
// - consecutive chapter titles that fall in the same (dense) page are
//   grouped: only the first title in that page gets a page break
//
// Only new boundaries are inserted; existing layout boundaries are never
// removed. Rendering page N lays out [offsets[N], offsets[N + 1]) again, so
// every boundary must stay reachable or the text between two offsets is lost.
void insert_chapter_breaks(OffsetVector& offsets,
                           const std::vector<uint64_t>& chapter_offsets);

}  // namespace reader::text::index_format
