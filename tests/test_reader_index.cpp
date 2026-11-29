#include <cassert>
#include <cstdint>
#include <vector>

#include "reader_index.h"

int main() {
  using namespace reader::text::index_format;
  const Metadata metadata{0x100000005ULL, 123456789ULL,
                          layout_signature(480, 800, 46, 32, 4, 21245)};
  const std::vector<uint64_t> expected_offsets{0, 99, 0x100000001ULL};
  const std::vector<ChapterRecord> expected_chapters{
      {0, "第一章 开始"},
      {99, "第二章 继续"},
  };
  std::vector<uint8_t> bytes;
  assert(encode(metadata, expected_offsets, expected_chapters, bytes));
  assert(bytes[0] == 'R' && bytes[1] == 'I' && bytes[2] == 'D' && bytes[3] == 'X');

  std::vector<uint64_t> decoded_offsets;
  std::vector<ChapterRecord> decoded_chapters;
  assert(decode(bytes.data(), bytes.size(), metadata, decoded_offsets, decoded_chapters));
  assert(decoded_offsets == expected_offsets);
  assert(decoded_chapters.size() == expected_chapters.size());
  for (size_t i = 0; i < decoded_chapters.size(); ++i) {
    assert(decoded_chapters[i].offset == expected_chapters[i].offset);
    assert(decoded_chapters[i].title == expected_chapters[i].title);
  }

  // Test without chapters (backward compat with v1-like data)
  bytes.clear();
  assert(encode(metadata, expected_offsets, {}, bytes));
  decoded_offsets.clear();
  decoded_chapters.clear();
  assert(decode(bytes.data(), bytes.size(), metadata, decoded_offsets, decoded_chapters));
  assert(decoded_offsets == expected_offsets);
  assert(decoded_chapters.empty());

  // Test metadata mismatch
  Metadata changed = metadata;
  ++changed.file_size;
  assert(!decode(bytes.data(), bytes.size(), changed, decoded_offsets, decoded_chapters));
  changed = metadata;
  ++changed.modified_time;
  assert(!decode(bytes.data(), bytes.size(), changed, decoded_offsets, decoded_chapters));
  changed = metadata;
  ++changed.layout_signature;
  assert(!decode(bytes.data(), bytes.size(), changed, decoded_offsets, decoded_chapters));

  // Test CRC corruption
  bytes.back() ^= 1;
  assert(!decode(bytes.data(), bytes.size(), metadata, decoded_offsets, decoded_chapters));

  // ── layout_signature ──────────────────────────────────────────
  {
    // Every pagination input is part of the signature.
    const uint64_t base = layout_signature(480, 800, 46, 32, 4, 21245, 0);
    assert(base == layout_signature(480, 800, 46, 32, 4, 21245, 0));
    assert(base != layout_signature(479, 800, 46, 32, 4, 21245, 0));
    assert(base != layout_signature(480, 799, 46, 32, 4, 21245, 0));
    assert(base != layout_signature(480, 800, 45, 32, 4, 21245, 0));
    assert(base != layout_signature(480, 800, 46, 31, 4, 21245, 0));
    assert(base != layout_signature(480, 800, 46, 32, 8, 21245, 0));
    assert(base != layout_signature(480, 800, 46, 32, 4, 21244, 0));
    assert(base != layout_signature(480, 800, 46, 32, 4, 21245, 1));

    // The pagination version is folded in, so bumping it alone invalidates a
    // cached index even when geometry and font metrics are unchanged.
    static_assert(kPaginationVersion >= 2,
                  "chapter breaks must not drop layout boundaries");
    // Same inputs, but the version field itself changed: the signature must
    // follow the version, i.e. the value changes whenever kPaginationVersion
    // changes. Recomputing with a different last field models exactly that.
    assert(base != layout_signature(480, 800, 46, 32, 4, 21245, 0xffffffffu));

    // A cache written with the current signature must be rejected once the
    // expected signature (i.e. the pagination version) changes.
    std::vector<uint8_t> cached;
    const Metadata current{100, 200, base};
    assert(encode(current, expected_offsets, {}, cached));
    std::vector<uint64_t> sig_offsets;
    std::vector<ChapterRecord> sig_chapters;
    assert(decode(cached.data(), cached.size(), current, sig_offsets, sig_chapters));
    const Metadata other_version{100, 200, base ^ (1ULL << 32)};
    assert(!decode(cached.data(), cached.size(), other_version, sig_offsets, sig_chapters));
  }

  // ── insert_chapter_breaks ─────────────────────────────────────
  {
    // Chapter in the middle of a page → insert a break and keep every
    // existing boundary. Dropping the old dense boundary (100) would make the
    // chapter page render as [50, 200) and lose the text in between.
    std::vector<uint64_t> offsets{0, 100, 200};
    std::vector<uint64_t> chapters{50};
    insert_chapter_breaks(offsets, chapters);
    const std::vector<uint64_t> expected{0, 50, 100, 200};
    assert(offsets == expected);
  }
  {
    // Chapters already at page boundaries → unchanged.
    std::vector<uint64_t> offsets{0, 100, 200};
    std::vector<uint64_t> chapters{0, 100};
    insert_chapter_breaks(offsets, chapters);
    const std::vector<uint64_t> expected{0, 100, 200};
    assert(offsets == expected);
  }
  {
    // Multiple titles in the same dense page → only the first gets a break.
    std::vector<uint64_t> offsets{0, 100, 200};
    std::vector<uint64_t> chapters{30, 60};
    insert_chapter_breaks(offsets, chapters);
    const std::vector<uint64_t> expected{0, 30, 100, 200};
    assert(offsets == expected);
  }
  {
    // One title per dense page → every chapter starts a page.
    std::vector<uint64_t> offsets{0, 100, 200};
    std::vector<uint64_t> chapters{50, 150};
    insert_chapter_breaks(offsets, chapters);
    const std::vector<uint64_t> expected{0, 50, 100, 150, 200};
    assert(offsets == expected);
  }
  {
    // BOM-adjacent opening title (UTF-16 BOM at byte 2) → no empty first page.
    std::vector<uint64_t> offsets{0, 100, 200};
    std::vector<uint64_t> chapters{2};
    insert_chapter_breaks(offsets, chapters);
    const std::vector<uint64_t> expected{0, 100, 200};
    assert(offsets == expected);
  }
  {
    // Empty chapter list / empty offsets → no crash, no change.
    std::vector<uint64_t> offsets{0, 100};
    insert_chapter_breaks(offsets, {});
    const std::vector<uint64_t> expected{0, 100};
    assert(offsets == expected);
    std::vector<uint64_t> empty;
    insert_chapter_breaks(empty, {50});
    assert(empty.empty());
  }
  {
    // Duplicate chapter offsets are deduplicated (no empty page).
    std::vector<uint64_t> offsets{0, 100, 200};
    std::vector<uint64_t> chapters{50, 50};
    insert_chapter_breaks(offsets, chapters);
    const std::vector<uint64_t> expected{0, 50, 100, 200};
    assert(offsets == expected);
  }
  {
    // Chapter beyond the last page (e.g. trailing scan artifact) → append.
    std::vector<uint64_t> offsets{0, 100, 200};
    std::vector<uint64_t> chapters{250};
    insert_chapter_breaks(offsets, chapters);
    const std::vector<uint64_t> expected{0, 100, 200, 250};
    assert(offsets == expected);
  }
  return 0;
}