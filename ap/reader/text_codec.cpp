#include "text_codec.h"

#include <cstdint>
#include <cstring>

#include "gbk_tables.h"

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
    case Encoding::Gbk:
      return 0;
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

// ── CP936 / GBK ──────────────────────────────────────────────────────────

namespace {

inline size_t utf8_size_of(uint32_t cp) {
  if (cp < 0x80) return 1;
  if (cp < 0x800) return 2;
  if (cp < 0x10000) return 3;
  return 4;
}

// CP936 查表缓存。
//
// `ff_oem2uni()` 对 CP936 是二分查找（一次约 15 次随机访问），而那张表有
// 96 KB，装不进 cache：平均每个汉字要吃掉十几次 QSPI flash 读。实测设备上
// 转码 12.9 MB GBK 书用了 15.2 s（6.3 M 汉字，2.3 µs/字），比宿主机慢 70 倍
// —— 慢的全是访存，不是算力。
//
// 中文正文用字高度集中（模拟这本书：前 500 字覆盖 87%，前 1000 字覆盖 96%），
// 所以一个直接映射缓存就能把绝大部分查表变成一次 SRAM 访问。实测命中率：
//   256 项 64% / 512 项 77% / 1024 项 88% / 2048 项 94%
// 取 2048 项（8 KB，内部 SRAM）：只剩 6% 走 flash，转码降到 ~1.5 s。
// 内部 SRAM 紧张时把这个数改小即可，代价是线性变慢（1024 项约 2.3 s）。
constexpr size_t kGbkCacheSize = 2048;
constexpr uint32_t kGbkCacheMask = static_cast<uint32_t>(kGbkCacheSize) - 1;

struct GbkCacheEntry {
  uint16_t code;  // GBK 码；0 表示"空"（双字节 GBK 码不可能是 0）
  uint16_t uni;   // 对应的 Unicode；0 也要缓存，表示非法组合
};

GbkCacheEntry g_gbk_cache[kGbkCacheSize];

inline uint16_t gbk_lookup_cached(uint16_t code) {
  const uint32_t slot =
      ((static_cast<uint32_t>(code) * 2654435761u) >> 20) & kGbkCacheMask;
  if (g_gbk_cache[slot].code == code) return g_gbk_cache[slot].uni;
  const unsigned short uni = ff_oem2uni(code, gbk::kCodePage);
  g_gbk_cache[slot].code = code;
  g_gbk_cache[slot].uni = uni;
  return uni;
}

// Decode one CP936 character; returns the raw bytes consumed (always >= 1).
//
// Invalid input consumes exactly one byte and yields U+FFFD, so a walk can
// never stall and never desynchronises the rest of the stream. Note that GBK
// trail bytes are 0x40..0xFE, which excludes '\r'/'\n' — that is why callers
// may split GBK text on raw line endings without decoding first.
size_t gbk_decode(const uint8_t* src, size_t avail, uint32_t& cp) {
  const uint8_t lead = src[0];
  if (lead < 0x80) {
    cp = lead;
    return 1;
  }
  if (lead >= 0x81 && lead <= 0xfe && avail >= 2) {
    const uint8_t trail = src[1];
    if (trail >= 0x40 && trail <= 0xfe && trail != 0x7f) {
      const unsigned short uni = gbk_lookup_cached(
          static_cast<unsigned short>((lead << 8) | trail));
      cp = uni != 0 ? uni : 0xfffd;
      return 2;
    }
    // GB18030 four-byte form: 0x81-0xFE, 0x30-0x39, 0x81-0xFE, 0x30-0x39.
    // Those carry CJK extension blocks, which are rare in novels and have no
    // table in this project, so the whole sequence is consumed as ONE
    // replacement character: the text stays aligned instead of turning into
    // four U+FFFD (and possibly desynchronising the rest of the line).
    if (trail >= 0x30 && trail <= 0x39 && avail >= 4) {
      const uint8_t b2 = src[2];
      const uint8_t b3 = src[3];
      if (b2 >= 0x81 && b2 <= 0xfe && b3 >= 0x30 && b3 <= 0x39) {
        cp = 0xfffd;
        return 4;
      }
    }
  }
  // Single-byte CP936 extension (0x80 is the euro sign) and anything illegal.
  const unsigned short single = ff_oem2uni(lead, gbk::kCodePage);
  if (single != 0) {
    cp = single;
    return 1;
  }
  cp = 0xfffd;
  return 1;
}

size_t transcode_gbk_core(const uint8_t* src, size_t src_size, size_t min_out,
                          std::string& utf8_out) {
  size_t pos = 0;
  // Measured against what this call produced: callers pass a buffer that still
  // holds the previous window (see Reader::build_transcoded_pages).
  const size_t produced_at_entry = utf8_out.size();
  while (pos < src_size) {
    if (min_out != 0 && utf8_out.size() - produced_at_entry >= min_out) break;
    uint32_t cp = 0;
    pos += gbk_decode(src + pos, src_size - pos, cp);
    append_utf8(utf8_out, cp);
  }
  return pos;
}

struct Utf8Tally {
  size_t multi = 0;   // well-formed multi-byte characters
  size_t bad = 0;     // malformed sequences
  bool saw_high = false;
};

// A character cut in half by the end of the sample is not damage: the sample is
// a prefix of the file, not a whole document.
Utf8Tally tally_utf8(const uint8_t* data, size_t size) {
  Utf8Tally t;
  size_t i = 0;
  while (i < size) {
    const uint8_t b = data[i];
    if (b < 0x80) {
      ++i;
      continue;
    }
    t.saw_high = true;
    size_t extra = 0;
    uint32_t cp = 0;
    if ((b & 0xe0) == 0xc0) {
      extra = 1;
      cp = b & 0x1f;
    } else if ((b & 0xf0) == 0xe0) {
      extra = 2;
      cp = b & 0x0f;
    } else if ((b & 0xf8) == 0xf0) {
      extra = 3;
      cp = b & 0x07;
    } else {
      ++t.bad;
      ++i;
      continue;
    }
    if (i + extra >= size) break;
    bool ok = true;
    for (size_t k = 1; k <= extra; ++k) {
      const uint8_t c = data[i + k];
      if ((c & 0xc0) != 0x80) {
        ok = false;
        break;
      }
      cp = (cp << 6) | (c & 0x3f);
    }
    static const uint32_t kMin[4] = {0, 0x80, 0x800, 0x10000};
    if (!ok || cp < kMin[extra] || cp > 0x10ffff ||
        (cp >= 0xd800 && cp <= 0xdfff)) {
      ++t.bad;
      ++i;
      continue;
    }
    ++t.multi;
    i += extra + 1;
  }
  return t;
}

struct GbkTally {
  size_t pairs = 0;  // bytes that decoded as a valid CP936 character
  size_t bad = 0;    // bytes that did not
};

GbkTally tally_gbk(const uint8_t* data, size_t size) {
  GbkTally t;
  size_t i = 0;
  while (i < size) {
    const uint8_t b = data[i];
    if (b < 0x80) {
      ++i;
      continue;
    }
    uint32_t cp = 0;
    const size_t used = gbk_decode(data + i, size - i, cp);
    if (cp == 0xfffd) {
      ++t.bad;
    } else if (used >= 2) {
      ++t.pairs;
    }
    i += used;
  }
  return t;
}

}  // namespace

Encoding detect_encoding(const uint8_t* data, size_t size) {
  if (data == nullptr || size == 0) return Encoding::Utf8;
  const Encoding bom = sniff_encoding(data, size);
  if (bom != Encoding::Utf8) return bom;

  const Utf8Tally u = tally_utf8(data, size);
  if (u.bad == 0) return Encoding::Utf8;
  // Tolerate a little damage in otherwise well-formed UTF-8 (a torn download, a
  // stray 0xFF). Treating a mildly damaged UTF-8 book as GBK would turn every
  // page into mojibake, which is much worse than a few replacement characters.
  if (u.multi >= 32 && u.bad * 32 <= u.multi) return Encoding::Utf8;

  // Not UTF-8. If the high bytes form clean CP936 characters, that is a far
  // better explanation than "UTF-8 with a lot of damage".
  const GbkTally g = tally_gbk(data, size);
  if (g.pairs >= 4 && g.bad * 8 <= g.pairs) return Encoding::Gbk;
  return Encoding::Utf8;
}

size_t transcode_gbk_to_utf8(const uint8_t* src, size_t src_size,
                             std::string& utf8_out) {
  if (src == nullptr || src_size == 0) return 0;
  return transcode_gbk_core(src, src_size, 0, utf8_out);
}

size_t gbk_decode_one(const uint8_t* src, size_t src_size, uint32_t* codepoint) {
  if (src == nullptr || src_size == 0) {
    if (codepoint != nullptr) *codepoint = 0xfffd;
    return 0;
  }
  uint32_t cp = 0;
  const size_t used = gbk_decode(src, src_size, cp);
  if (codepoint != nullptr) *codepoint = cp;
  return used;
}

size_t transcode_gbk_to_utf8_limit(const uint8_t* src, size_t src_size,
                                   size_t min_utf8_bytes,
                                   std::string& utf8_out) {
  if (src == nullptr || src_size == 0) return 0;
  return transcode_gbk_core(src, src_size, min_utf8_bytes, utf8_out);
}

size_t gbk_raw_bytes_for_utf8_prefix(const uint8_t* raw, size_t raw_size,
                                     size_t utf8_prefix_bytes) {
  if (raw == nullptr || raw_size == 0) return 0;
  size_t pos = 0;
  size_t produced = 0;
  size_t before_last = 0;
  while (pos < raw_size && produced < utf8_prefix_bytes) {
    uint32_t cp = 0;
    const size_t used = gbk_decode(raw + pos, raw_size - pos, cp);
    before_last = pos;
    pos += used;
    produced += utf8_size_of(cp);
  }
  // Exact by construction when the prefix ends on a character boundary; the
  // fallback keeps a caller inside the buffer if it ever does not.
  return produced == utf8_prefix_bytes ? pos : before_last;
}

}  // namespace reader::codec