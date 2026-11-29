#include "text_codec.h"

#include <cstdint>
#include <cstring>

namespace reader::codec {

Encoding sniff_encoding(const uint8_t* data, size_t size) {
  if (size >= 2) {
    if (data[0] == 0xff && data[1] == 0xfe) return Encoding::Utf16Le;
    if (data[0] == 0xfe && data[1] == 0xff) return Encoding::Utf16Be;
  }
  if (size >= 3 && data[0] == 0xef && data[1] == 0xbb && data[2] == 0xbf) {
    return Encoding::Utf8;
  }
  return Encoding::Utf8;
}

size_t bom_size(Encoding enc) {
  switch (enc) {
    case Encoding::Utf16Le:
    case Encoding::Utf16Be:
      return 2;
    case Encoding::Utf8:
      return 3;  // BOM is 3 bytes, but many UTF-8 files don't have BOM
  }
  return 0;
}

namespace {

// Read one UTF-16 code unit from src (LE or BE).
uint16_t read_code_unit(const uint8_t* src, bool is_le) {
  if (is_le) return static_cast<uint16_t>(src[0]) | (static_cast<uint16_t>(src[1]) << 8);
  return static_cast<uint16_t>(src[1]) | (static_cast<uint16_t>(src[0]) << 8);
}

// Encode a single codepoint as UTF-8 and append to out. The bytes are written
// to a small stack buffer and appended in one call: appending each byte
// separately (3-4 operator+= per CJK character) was a measurable cost when
// transcoding whole books of multi-byte text.
void append_utf8(std::string& out, uint32_t cp) {
  char buf[4];
  size_t n;
  if (cp < 0x80) {
    buf[0] = static_cast<char>(cp);
    n = 1;
  } else if (cp < 0x800) {
    buf[0] = static_cast<char>(0xc0 | (cp >> 6));
    buf[1] = static_cast<char>(0x80 | (cp & 0x3f));
    n = 2;
  } else if (cp < 0x10000) {
    buf[0] = static_cast<char>(0xe0 | (cp >> 12));
    buf[1] = static_cast<char>(0x80 | ((cp >> 6) & 0x3f));
    buf[2] = static_cast<char>(0x80 | (cp & 0x3f));
    n = 3;
  } else {
    buf[0] = static_cast<char>(0xf0 | (cp >> 18));
    buf[1] = static_cast<char>(0x80 | ((cp >> 12) & 0x3f));
    buf[2] = static_cast<char>(0x80 | ((cp >> 6) & 0x3f));
    buf[3] = static_cast<char>(0x80 | (cp & 0x3f));
    n = 4;
  }
  out.append(buf, n);
}

}  // namespace

namespace {

// Core transcoder. min_out == 0 means "transcode everything". Otherwise the
// loop stops as soon as at least min_out UTF-8 bytes have been produced; the
// stop always lands on a UTF-16 code-unit boundary so the caller can resume.
size_t transcode_utf16_core(const uint8_t* src, size_t src_size,
                           bool is_little_endian, bool skip_bom,
                           size_t min_out, std::string& utf8_out) {
  size_t pos = 0;
  bool first = true;
  // Measured against the bytes this call produced, not the whole buffer: the
  // caller may hand in a buffer that still holds the previous window (see
  // build_utf16_pages), and stopping on its residue made the limit return 0
  // forever after the first window.
  const size_t produced_at_entry = utf8_out.size();

  while (pos + 2 <= src_size) {
    if (min_out != 0 && utf8_out.size() - produced_at_entry >= min_out) break;
    const uint16_t cu = read_code_unit(src + pos, is_little_endian);

    // Skip BOM on first code unit
    if (first && skip_bom && cu == 0xfeff) {
      pos += 2;
      first = false;
      continue;
    }
    first = false;

    // Check for surrogate
    if (cu >= 0xd800 && cu <= 0xdfff) {
      if (cu >= 0xdc00) {
        // Unpaired low surrogate → replacement
        append_utf8(utf8_out, 0xfffd);
        pos += 2;
        continue;
      }
      // High surrogate: need a low surrogate
      if (pos + 4 > src_size) {
        // Incomplete surrogate pair at end → stop without consuming
        break;
      }
      const uint16_t low = read_code_unit(src + pos + 2, is_little_endian);
      if (low < 0xdc00 || low > 0xdfff) {
        // Invalid low surrogate → emit replacement for high, retry low
        append_utf8(utf8_out, 0xfffd);
        pos += 2;
        continue;
      }
      const uint32_t cp = 0x10000 + ((static_cast<uint32_t>(cu - 0xd800) << 10) |
                                     (low - 0xdc00));
      append_utf8(utf8_out, cp);
      pos += 4;
      continue;
    }

    // BMP character (including U+0000, which we keep as-is)
    uint32_t cp = cu;
    if (cp == 0) {
      // U+0000 in text is unusual but valid; pass through as UTF-8 0x00
      utf8_out += '\0';
    } else {
      append_utf8(utf8_out, cp);
    }
    pos += 2;
  }

  return pos;
}

}  // namespace

size_t transcode_utf16_to_utf8(const uint8_t* src, size_t src_size,
                               bool is_little_endian, bool skip_bom,
                               std::string& utf8_out) {
  return transcode_utf16_core(src, src_size, is_little_endian, skip_bom, 0, utf8_out);
}

size_t transcode_utf16_to_utf8_limit(const uint8_t* src, size_t src_size,
                                     bool is_little_endian, bool skip_bom,
                                     size_t min_utf8_bytes,
                                     std::string& utf8_out) {
  return transcode_utf16_core(src, src_size, is_little_endian, skip_bom,
                              min_utf8_bytes, utf8_out);
}

size_t utf8_prefix_to_utf16_code_units(const char* utf8_data, size_t utf8_len) {
  size_t code_units = 0;
  size_t i = 0;
  while (i < utf8_len) {
    const uint8_t byte = static_cast<uint8_t>(utf8_data[i]);
    // Determine the start of a UTF-8 character
    // Leading bytes: 0x00-0x7F, 0xC0-0xFD; continuation bytes: 0x80-0xBF
    size_t char_bytes = 1;
    if (byte >= 0xf0) {
      char_bytes = 4;
    } else if (byte >= 0xe0) {
      char_bytes = 3;
    } else if (byte >= 0xc0) {
      char_bytes = 2;
    }
    // A 4-byte UTF-8 sequence (non-BMP) encodes as a surrogate pair → 2 code units
    if (byte >= 0xf0) {
      code_units += 2;
    } else {
      code_units += 1;
    }
    i += char_bytes;
  }
  return code_units;
}

size_t utf8_prefix_to_utf16_raw_bytes(const char* utf8_data, size_t utf8_len) {
  return utf8_prefix_to_utf16_code_units(utf8_data, utf8_len) * 2;
}

}  // namespace reader::codec