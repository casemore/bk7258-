#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace reader::codec {

enum class Encoding : uint8_t {
  Utf8,
  Utf16Le,
  Utf16Be,
};

// Detect encoding from the first bytes of a file using BOM.
//   FF FE     → Utf16Le
//   FE FF     → Utf16Be
//   EF BB BF  → Utf8
//   otherwise → Utf8
Encoding sniff_encoding(const uint8_t* data, size_t size);

// Return the BOM byte size for a given encoding at the start of a file.
//   0 for UTF-8 without BOM
//   2 for UTF-16 LE/BE with BOM
//   3 for UTF-8 with BOM
size_t bom_size(Encoding enc);

// Transcode a UTF-16 (LE or BE) byte sequence to UTF-8.
//
// src:            raw UTF-16 bytes (may contain incomplete trailing code unit)
// src_size:       number of bytes available
// is_little_endian: true for LE, false for BE
// skip_bom:       if true and the first code unit is U+FEFF, skip it
// utf8_out:       transcoded UTF-8 appended here
//
// Returns: number of raw bytes consumed from src (always even, may be < src_size
//          if the last code unit is incomplete or if the file ends mid-surrogate).
size_t transcode_utf16_to_utf8(const uint8_t* src, size_t src_size,
                               bool is_little_endian, bool skip_bom,
                               std::string& utf8_out);

// Bounded variant: stops transcoding once utf8_out holds at least min_utf8_bytes
// (it always stops on a character boundary, so the output may be slightly
// larger). Pass 0 for min_utf8_bytes to transcoding everything.
//
// This exists so callers that paginate UTF-16 text (one page at a time) do not
// have to transcode the entire remaining file for every page — which is
// quadratic in file size and made index builds take tens of seconds.
//
// IMPORTANT: output is APPENDED to utf8_out; nothing already in it is touched.
// A caller that reuses one buffer across calls must therefore clear() it once
// per independent window and keep consuming it in between. Clearing per page
// instead throws away every byte transcoded past that page's boundary and the
// index build re-transcodes the same neighbourhood several times over — that
// mistake alone cost 91 s of a 98 s build on a 326 KB UTF-16 book.
// See Reader::build_utf16_pages().
size_t transcode_utf16_to_utf8_limit(const uint8_t* src, size_t src_size,
                                     bool is_little_endian, bool skip_bom,
                                     size_t min_utf8_bytes,
                                     std::string& utf8_out);

// Given a valid UTF-8 byte sequence and a prefix length (in bytes, at a
// character boundary), compute how many raw UTF-16 bytes the corresponding
// characters would occupy in the source file (always even).
//
// This is used to map layout_page()'s UTF-8 consumption back to raw file
// byte offsets during index building.
size_t utf8_prefix_to_utf16_raw_bytes(const char* utf8_data, size_t utf8_len);

// Count the number of UTF-16 code units needed to represent the first
// utf8_len bytes of a UTF-8 string (which must be at a character boundary).
// A BMP char → 1 code unit; a non-BMP (surrogate pair) → 2 code units.
size_t utf8_prefix_to_utf16_code_units(const char* utf8_data, size_t utf8_len);

}  // namespace reader::codec