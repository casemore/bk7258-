#include <cassert>
#include <cstdint>
#include <cstdio>
#include <string>
#include <vector>

#include "gbk_tables.h"
#include "text_codec.h"

// 由 run_host_tests.sh 定义：1 表示链接了 SDK 真实 CP936 码表，
// 0 表示用了空表占位（此时 GBK 断言无意义，整段跳过）。
#ifndef READER_HOST_GBK_TABLE
#define READER_HOST_GBK_TABLE 0
#endif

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

  #if READER_HOST_GBK_TABLE

  // ── CP936 / GBK ────────────────────────────────────────────────────────
  // 字节夹具由 python 生成：s.encode('gbk') / s.encode('utf-8')，
  // s = "【神秘复苏/作者：佛前献花】"。
  {
    using reader::codec::detect_encoding;
    using reader::codec::gbk_decode_one;
    using reader::codec::gbk_raw_bytes_for_utf8_prefix;
    using reader::codec::transcode_gbk_to_utf8;
    using reader::codec::transcode_gbk_to_utf8_limit;

    const std::string gbk =
        "\xa1\xbe\xc9\xf1\xc3\xd8\xb8\xb4\xcb\xd5\x2f"
        "\xd7\xf7\xd5\xdf\xa3\xba\xb7\xf0\xc7\xb0\xcf\xd7\xbb\xa8\xa1\xbf";
    const std::string expect =
        "\xe3\x80\x90\xe7\xa5\x9e\xe7\xa7\x98\xe5\xa4\x8d\xe8\x8b\x8f\x2f"
        "\xe4\xbd\x9c\xe8\x80\x85\xef\xbc\x9a\xe4\xbd\x9b\xe5\x89\x8d\xe7\x8c\xae"
        "\xe8\x8a\xb1\xe3\x80\x91";

    // 没有 BOM 的中文 TXT 必须被判成 GBK，而不是"UTF-8 只是坏了"。
    assert(detect_encoding(reinterpret_cast<const uint8_t*>(gbk.data()), gbk.size()) ==
           Encoding::Gbk);

    // 整段转码
    std::string out;
    const size_t used =
        transcode_gbk_to_utf8(reinterpret_cast<const uint8_t*>(gbk.data()), gbk.size(), out);
    assert(used == gbk.size());
    assert(out == expect);

    // 单个字符
    uint32_t cp = 0;
    assert(gbk_decode_one(reinterpret_cast<const uint8_t*>(gbk.data()), gbk.size(), &cp) == 2);
    assert(cp == 0x3010);  // 【
    assert(gbk_decode_one(reinterpret_cast<const uint8_t*>(gbk.data()) + 2, gbk.size() - 2, &cp) == 2);
    assert(cp == 0x795e);  // 神
    assert(gbk_decode_one(reinterpret_cast<const uint8_t*>("A"), 1, &cp) == 1);
    assert(cp == 'A');

    // 限长版本：与 UTF-16 一样是"追加"语义，分窗口拼出来必须与整段一致。
    {
      std::string windowed;
      size_t cursor = 0;
      while (cursor < gbk.size()) {
        const size_t step = transcode_gbk_to_utf8_limit(
            reinterpret_cast<const uint8_t*>(gbk.data() + cursor), gbk.size() - cursor, 9,
            windowed);
        assert(step > 0);
        cursor += step;
      }
      assert(cursor == gbk.size());
      assert(windowed == expect);
    }

    // UTF-8 前缀 → 原始字节数（索引页偏移就靠它）。
    //   "【"       3 UTF-8 字节 / 2 GBK 字节
    //   "【神"     6 / 4
    //   "【神秘"   9 / 6
    // 不在字符边界上的前缀（7 = "【神" + 秘的前 1 个字节）必须退回到上一个
    // 边界，绝不能让调用方拿到落在字符中间的原始偏移。
    assert(gbk_raw_bytes_for_utf8_prefix(
               reinterpret_cast<const uint8_t*>(gbk.data()), gbk.size(), 0) == 0);
    assert(gbk_raw_bytes_for_utf8_prefix(
               reinterpret_cast<const uint8_t*>(gbk.data()), gbk.size(), 3) == 2);
    assert(gbk_raw_bytes_for_utf8_prefix(
               reinterpret_cast<const uint8_t*>(gbk.data()), gbk.size(), 6) == 4);
    assert(gbk_raw_bytes_for_utf8_prefix(
               reinterpret_cast<const uint8_t*>(gbk.data()), gbk.size(), 9) == 6);
    assert(gbk_raw_bytes_for_utf8_prefix(
               reinterpret_cast<const uint8_t*>(gbk.data()), gbk.size(), 7) == 4);
    assert(gbk_raw_bytes_for_utf8_prefix(
               reinterpret_cast<const uint8_t*>(gbk.data()), gbk.size(), expect.size()) ==
           gbk.size());
  }

  // 查表缓存必须与直查逐字节一致：遍历全部合法 CP936 双字节码（24125 个），
  // 用 2048 项直接映射缓存跑一遍，必然发生大量逐出 —— 任何"缓存串味"都会在
  // 这里暴露。
  {
    using reader::codec::gbk_decode_one;
    size_t checked = 0;
    for (int lead = 0x81; lead <= 0xfe; ++lead) {
      for (int trail = 0x40; trail <= 0xfe; ++trail) {
        if (trail == 0x7f) continue;
        const uint8_t pair[2] = {static_cast<uint8_t>(lead),
                                 static_cast<uint8_t>(trail)};
        uint32_t cp = 0;
        assert(gbk_decode_one(pair, 2, &cp) == 2);
        const unsigned short uni = ff_oem2uni(
            static_cast<unsigned short>((lead << 8) | trail), 936);
        assert(cp == (uni != 0 ? uni : 0xfffd));
        ++checked;
      }
    }
    std::printf("gbk table: %zu codes match ff_oem2uni through the cache\n", checked);
  }

  // ASCII 原样通过；GB18030 四字节区整段吃成一个替换字符。
  {
    using reader::codec::transcode_gbk_to_utf8;

    const std::string ascii = "AB\r\n12";
    std::string out;
    assert(transcode_gbk_to_utf8(reinterpret_cast<const uint8_t*>(ascii.data()), ascii.size(),
                                 out) == ascii.size());
    assert(out == ascii);

    const uint8_t gb18030[] = {0x81, 0x30, 0x81, 0x30};  // 四字节形式的生僻字
    std::string four;
    const size_t consumed =
        transcode_gbk_to_utf8(gb18030, sizeof(gb18030), four);
    assert(consumed == 4);
    assert(four == "\xef\xbf\xbd");  // 一个 U+FFFD，而不是四个

    const uint8_t stray[] = {0xff};  // 非法字节
    std::string bad;
    assert(transcode_gbk_to_utf8(stray, sizeof(stray), bad) == 1);
    assert(bad == "\xef\xbf\xbd");
  }

  // 检测的边界：纯 ASCII 不能判成 GBK；带少量损坏的 UTF-8 也不能判成 GBK
  // （否则整本 UTF-8 书会变成乱码，比几个替换字符糟糕得多）。
  {
    using reader::codec::detect_encoding;

    const std::string ascii = "Chapter 1\r\nIt was a dark and stormy night.\r\n";
    assert(detect_encoding(reinterpret_cast<const uint8_t*>(ascii.data()), ascii.size()) ==
           Encoding::Utf8);

    // 40 个 UTF-8 汉字（"春"…）里插一个坏字节。
    std::string damaged;
    for (int i = 0; i < 40; ++i) damaged += "\xe6\x98\xa5";
    damaged.insert(60, 1, static_cast<char>(0xff));
    assert(detect_encoding(reinterpret_cast<const uint8_t*>(damaged.data()), damaged.size()) ==
           Encoding::Utf8);

    const uint8_t utf16_bom[] = {0xff, 0xfe, 0x41, 0x00, 0x42, 0x00};
    assert(detect_encoding(utf16_bom, sizeof(utf16_bom)) == Encoding::Utf16Le);
  }

#endif  // READER_HOST_GBK_TABLE

  return 0;
}