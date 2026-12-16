#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace reader::codec {

enum class Encoding : uint8_t {
  Utf8,
  Utf16Le,
  Utf16Be,
  // CP936 / GBK。中文网上抓下来的 TXT 绝大多数是这种：没有 BOM，双字节，
  // 中文占 2 字节，ASCII 占 1 字节。注意它**不是** UTF-8 的子集，按 UTF-8
  // 解会得到一片 U+FFFD。
  Gbk,
};

// Detect encoding from the first bytes of a file using BOM.
//   FF FE     → Utf16Le
//   FE FF     → Utf16Be
//   EF BB BF  → Utf8
//   otherwise → Utf8   （BOM 看不出来，需要 detect_encoding() 再看内容）
Encoding sniff_encoding(const uint8_t* data, size_t size);

// Detect encoding from a content sample (a few KiB from the start of the file).
//
// BOM wins when present. Otherwise the sample is validated as UTF-8; a sample
// that is valid UTF-8 is UTF-8. Only when it is not — and the bytes form valid
// CP936 double-byte characters — is the file reported as Gbk. A handful of
// broken bytes inside otherwise well-formed UTF-8 is tolerated (torn download,
// stray 0xFF), so a damaged UTF-8 book is not silently reinterpreted as GBK:
// malformed sequences must outnumber the well-formed multi-byte ones.
//
// ASCII-only samples report Utf8; callers that care should then also sample the
// middle of the file (see Reader::open), because a book may start with an
// English preface and be GBK after it.
Encoding detect_encoding(const uint8_t* data, size_t size);

// Transcode a CP936 byte sequence to UTF-8. Returns the number of raw bytes
// consumed (always lands on a character boundary, may be < src_size when the
// last character is incomplete).
size_t transcode_gbk_to_utf8(const uint8_t* src, size_t src_size, std::string& utf8_out);

// Decode exactly one CP936 character.
//
// Exposed for scanners that only need a line's first character (the chapter
// detector) and must not transcode whole lines: returns the raw bytes consumed
// (>= 1; invalid input consumes one byte and reports U+FFFD) and, when
// `codepoint` is not null, the decoded codepoint.
size_t gbk_decode_one(const uint8_t* src, size_t src_size, uint32_t* codepoint);

// Bounded variant (same contract as transcode_utf16_to_utf8_limit): stops once
// utf8_out has grown by at least min_utf8_bytes, output is APPENDED.
size_t transcode_gbk_to_utf8_limit(const uint8_t* src, size_t src_size,
                                   size_t min_utf8_bytes, std::string& utf8_out);

// Number of raw CP936 bytes that produced the first utf8_prefix_bytes bytes of
// the UTF-8 stream returned by the transcoder above.
//
// UTF-16 could get away with counting code units; CP936 cannot: a codepoint can
// come from one byte (ASCII, and the 0x80 extension) or two, and several
// codepoints have more than one CP936 spelling. So this walks the raw bytes with
// the very same decoder instead of guessing from the UTF-8 side.
size_t gbk_raw_bytes_for_utf8_prefix(const uint8_t* raw, size_t raw_size,
                                     size_t utf8_prefix_bytes);

// Return the BOM byte size for a given encoding at the start of a file.
//   0 for UTF-8 without BOM and for GBK (which has no BOM at all)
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