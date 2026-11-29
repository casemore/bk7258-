#include <cassert>
#include <cstdint>
#include <string>
#include <vector>

#include "text_codec.h"

namespace {

std::string utf16le(const std::vector<uint16_t>& units) {
  std::string out;
  for (uint16_t u : units) {
    out += static_cast<char>(u & 0xff);
    out += static_cast<char>(u >> 8);
  }
  return out;
}

std::string utf16be(const std::vector<uint16_t>& units) {
  std::string out;
  for (uint16_t u : units) {
    out += static_cast<char>(u >> 8);
    out += static_cast<char>(u & 0xff);
  }
  return out;
}

}  // namespace

int main() {
  using reader::codec::Encoding;
  using reader::codec::sniff_encoding;
  using reader::codec::transcode_utf16_to_utf8;
  using reader::codec::transcode_utf16_to_utf8_limit;
  using reader::codec::utf8_prefix_to_utf16_raw_bytes;

  // BOM detection
  {
    const uint8_t le_bom[] = {0xff, 0xfe, 0x41, 0x00};
    assert(sniff_encoding(le_bom, sizeof(le_bom)) == Encoding::Utf16Le);
    const uint8_t be_bom[] = {0xfe, 0xff, 0x00, 0x41};
    assert(sniff_encoding(be_bom, sizeof(be_bom)) == Encoding::Utf16Be);
    const uint8_t utf8_bom[] = {0xef, 0xbb, 0xbf, 0x41};
    assert(sniff_encoding(utf8_bom, sizeof(utf8_bom)) == Encoding::Utf8);
    const uint8_t plain[] = {'h', 'i'};
    assert(sniff_encoding(plain, sizeof(plain)) == Encoding::Utf8);
  }

  // LE transcode with BOM skip
  {
    // "A" + BOM
    std::string raw = utf16le({0xfeff, 0x0041});
    std::string out;
    size_t consumed = transcode_utf16_to_utf8(
        reinterpret_cast<const uint8_t*>(raw.data()), raw.size(), true, true, out);
    assert(consumed == raw.size());
    assert(out == "A");
  }

  // LE transcode CJK
  {
    // "春节"
    std::string raw = utf16le({0x6625, 0x8282});
    std::string out;
    size_t consumed = transcode_utf16_to_utf8(
        reinterpret_cast<const uint8_t*>(raw.data()), raw.size(), true, false, out);
    assert(consumed == raw.size());
    assert(out == "\xe6\x98\xa5\xe8\x8a\x82");
  }

  // BE transcode with BOM skip
  {
    std::string raw = utf16be({0xfeff, 0x0041});
    std::string out;
    size_t consumed = transcode_utf16_to_utf8(
        reinterpret_cast<const uint8_t*>(raw.data()), raw.size(), false, true, out);
    assert(consumed == raw.size());
    assert(out == "A");
  }

  // Surrogate pair (non-BMP) LE
  {
    // U+20000 = surrogate pair D840 DC00
    std::string raw = utf16le({0xd840, 0xdc00});
    std::string out;
    size_t consumed = transcode_utf16_to_utf8(
        reinterpret_cast<const uint8_t*>(raw.data()), raw.size(), true, false, out);
    assert(consumed == raw.size());
    assert(out == "\xf0\xa0\x80\x80");
  }

  // Incomplete trailing code unit is not consumed
  {
    std::string raw = utf16le({0x0041});  // just "A" code unit = 2 bytes
    raw += '\0';  // add stray odd byte
    std::string out;
    size_t consumed = transcode_utf16_to_utf8(
        reinterpret_cast<const uint8_t*>(raw.data()), raw.size(), true, false, out);
    assert(consumed == 2);
    assert(out == "A");
  }

  // Unpaired low surrogate → replacement char
  {
    std::string raw = utf16le({0xdc00});
    std::string out;
    size_t consumed = transcode_utf16_to_utf8(
        reinterpret_cast<const uint8_t*>(raw.data()), raw.size(), true, false, out);
    assert(consumed == raw.size());
    assert(out == "\xef\xbf\xbd");
  }

  // UTF-8 prefix → raw UTF-16 bytes
  {
    // "A" (1 code unit) → 2 raw bytes
    assert(utf8_prefix_to_utf16_raw_bytes("A", 1) == 2);
    // CJK char "春" (3 bytes, 1 code unit) → 2 raw bytes
    const std::string chun = "\xe6\x98\xa5";
    assert(utf8_prefix_to_utf16_raw_bytes(chun.data(), chun.size()) == 2);
    // Non-BMP char (4 bytes, 2 code units) → 4 raw bytes
    const std::string astral = "\xf0\xa0\x80\x80";
    assert(utf8_prefix_to_utf16_raw_bytes(astral.data(), astral.size()) == 4);
    // Mixed: "A" + CJK + astral = 1+1+2 = 4 code units → 8 raw bytes
    std::string mixed = "A" + chun + astral;
    assert(utf8_prefix_to_utf16_raw_bytes(mixed.data(), mixed.size()) == 8);
  }

  // The limited variant APPENDS; it never overwrites the caller's buffer.
  // The UTF-16 index build reuses one buffer for a whole window and depends on
  // this, and an earlier version cleared it per page by mistake -- which made
  // the build re-transcode every page ~5.7 times (91 s of 98 s on a 326 KB
  // book). Pin the contract down so it cannot silently regress again.
  {
    // 40 CJK characters: 40 code units -> 120 UTF-8 bytes.
    std::vector<uint16_t> units;
    for (int i = 0; i < 40; ++i) units.push_back(static_cast<uint16_t>(0x6625 + i));
    const std::string raw = utf16le(units);

    std::string buf;
    const size_t first = transcode_utf16_to_utf8_limit(
        reinterpret_cast<const uint8_t*>(raw.data()), raw.size(), true, false, 36, buf);
    assert(first > 0 && first < raw.size());
    const size_t after_first = buf.size();
    assert(after_first >= 36);

    // Second call on the SAME buffer must extend it, not replace it.
    const size_t second = transcode_utf16_to_utf8_limit(
        reinterpret_cast<const uint8_t*>(raw.data() + first), raw.size() - first,
        true, false, 36, buf);
    assert(second > 0);
    assert(buf.size() > after_first);
    // No clear() happened, so the first window's bytes must still be there:
    // the concatenation equals a straight transcode of the whole input.
    std::string whole;
    transcode_utf16_to_utf8(reinterpret_cast<const uint8_t*>(raw.data()), raw.size(),
                            true, false, whole);
    assert(buf.size() <= whole.size());
    // Drain the rest in the same size of window and check the bytes cover the
    // input exactly once, with no gap and no repetition.
    size_t cursor = first + second;
    while (cursor < raw.size()) {
      cursor += transcode_utf16_to_utf8_limit(
          reinterpret_cast<const uint8_t*>(raw.data() + cursor), raw.size() - cursor,
          true, false, 36, buf);
    }
    assert(cursor == raw.size());
    assert(buf.size() == whole.size());
    assert(whole.compare(0, buf.size(), buf) == 0);
  }

  // A window smaller than one page must not lose characters on re-entry: after
  // the caller consumes part of the window, the remainder is still there.
  {
    std::string raw = utf16le({0x0041, 0x0042, 0x0043, 0x0044, 0x0045});
    std::string buf;
    const size_t consumed = transcode_utf16_to_utf8_limit(
        reinterpret_cast<const uint8_t*>(raw.data()), raw.size(), true, false, 2, buf);
    assert(buf == "AB");
    assert(consumed == 4);
    // Second window appends while the tail of the first is still unread.
    transcode_utf16_to_utf8_limit(
        reinterpret_cast<const uint8_t*>(raw.data() + consumed), raw.size() - consumed,
        true, false, 2, buf);
    assert(buf.size() >= 4);
    assert(buf.compare(0, 4, "ABCD") == 0);
  }

  return 0;
}