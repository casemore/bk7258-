// SD 卡文件名编码转换（GBK <-> UTF-8）。
//
// 转换表直接复用 FatFs 的 CP936 实现，避免在固件里再放一份几十 KB 的
// 码表：ff_oem2uni / ff_uni2oem 是 ffunicode.c 导出的普通 C 函数。

#include "filename_codec.h"

#include <cstdint>

namespace reader::text {
namespace {

extern "C" {
/* 与 ff.h 的声明一致；WCHAR 是 unsigned short。不 include ff.h，
 * 避免把 FatFs 的宏和类型带进 C++ 翻译单元。 */
unsigned short ff_oem2uni(unsigned short oem, unsigned short cp);
unsigned short ff_uni2oem(unsigned short uni, unsigned short cp);
}

constexpr unsigned short kGbkCodePage = 936;

void append_utf8(std::string& out, uint32_t cp) {
  if (cp < 0x80) {
    out.push_back(static_cast<char>(cp));
  } else if (cp < 0x800) {
    out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else {
    out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  }
}

// 解一个 UTF-8 码点。返回消耗的字节数，非法序列返回 0。
size_t decode_utf8(std::string_view text, size_t offset, uint32_t& codepoint) {
  const uint8_t first = static_cast<uint8_t>(text[offset]);
  if (first < 0x80) {
    codepoint = first;
    return 1;
  }
  int continuation = 0;
  if ((first & 0xE0) == 0xC0) {
    codepoint = first & 0x1F;
    continuation = 1;
  } else if ((first & 0xF0) == 0xE0) {
    codepoint = first & 0x0F;
    continuation = 2;
  } else if ((first & 0xF8) == 0xF0) {
    codepoint = first & 0x07;
    continuation = 3;
  } else {
    return 0;
  }
  if (offset + 1 + static_cast<size_t>(continuation) > text.size()) return 0;
  for (int i = 0; i < continuation; ++i) {
    const uint8_t next = static_cast<uint8_t>(text[offset + 1 + i]);
    if ((next & 0xC0) != 0x80) return 0;
    codepoint = (codepoint << 6) | (next & 0x3F);
  }
  return 1 + static_cast<size_t>(continuation);
}

}  // namespace

std::string gbk_to_utf8(std::string_view gbk) {
  std::string out;
  out.reserve(gbk.size() + gbk.size() / 2 + 4);

  size_t i = 0;
  while (i < gbk.size()) {
    const uint8_t lead = static_cast<uint8_t>(gbk[i]);
    if (lead < 0x80) {
      out.push_back(static_cast<char>(lead));
      ++i;
      continue;
    }
    // GBK 双字节：首字节 0x81..0xFE，尾字节 0x40..0xFE（0x7F 非法）。
    if (i + 1 < gbk.size()) {
      const uint8_t trail = static_cast<uint8_t>(gbk[i + 1]);
      if (lead >= 0x81 && lead <= 0xFE && trail >= 0x40 && trail <= 0xFE &&
          trail != 0x7F) {
        const unsigned short code =
            static_cast<unsigned short>((lead << 8) | trail);
        const unsigned short uni = ff_oem2uni(code, kGbkCodePage);
        if (uni != 0) {
          append_utf8(out, uni);
          i += 2;
          continue;
        }
      }
    }
    // CP936 还有单字节扩展字（例如 0x80 = U+20AC 欧元符号）。
    {
      const unsigned short single = ff_oem2uni(lead, kGbkCodePage);
      if (single != 0) {
        append_utf8(out, single);
        ++i;
        continue;
      }
    }
    append_utf8(out, 0xFFFD);  // 非法字节
    ++i;
  }
  return out;
}

std::string utf8_to_gbk(std::string_view utf8) {
  std::string out;
  out.reserve(utf8.size());

  size_t offset = 0;
  while (offset < utf8.size()) {
    uint32_t cp = 0;
    const size_t used = decode_utf8(utf8, offset, cp);
    if (used == 0) {
      out.push_back('?');
      ++offset;
      continue;
    }
    offset += used;
    if (cp < 0x80) {
      out.push_back(static_cast<char>(cp));
      continue;
    }
    if (cp > 0xFFFF) {
      out.push_back('?');
      continue;
    }
    const unsigned short oem =
        ff_uni2oem(static_cast<unsigned short>(cp), kGbkCodePage);
    if (oem >= 0x100) {
      out.push_back(static_cast<char>(oem >> 8));
      out.push_back(static_cast<char>(oem & 0xFF));
    } else if (oem != 0) {
      out.push_back(static_cast<char>(oem));
    } else {
      out.push_back('?');
    }
  }
  return out;
}

}  // namespace reader::text
