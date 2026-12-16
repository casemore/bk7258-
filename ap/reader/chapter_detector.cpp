#include "chapter_detector.h"

#include <cstddef>
#include <cstdint>

namespace reader::text {
namespace {

constexpr size_t kMaxTitleCharacters = 40;

bool next_utf8(std::string_view text, size_t& offset, uint32_t& codepoint) {
  if (offset >= text.size()) return false;

  const uint8_t first = static_cast<uint8_t>(text[offset++]);
  if (first < 0x80) {
    codepoint = first;
    return true;
  }

  int continuation_count = 0;
  uint32_t value = 0;
  if ((first & 0xe0) == 0xc0) {
    continuation_count = 1;
    value = first & 0x1f;
  } else if ((first & 0xf0) == 0xe0) {
    continuation_count = 2;
    value = first & 0x0f;
  } else if ((first & 0xf8) == 0xf0) {
    continuation_count = 3;
    value = first & 0x07;
  } else {
    codepoint = 0xfffd;
    return true;
  }

  if (offset + static_cast<size_t>(continuation_count) > text.size()) {
    offset = text.size();
    codepoint = 0xfffd;
    return true;
  }
  for (int i = 0; i < continuation_count; ++i) {
    const uint8_t continuation = static_cast<uint8_t>(text[offset]);
    if ((continuation & 0xc0) != 0x80) {
      codepoint = 0xfffd;
      return true;
    }
    value = (value << 6) | (continuation & 0x3f);
    ++offset;
  }

  const bool overlong =
      (continuation_count == 1 && value < 0x80) ||
      (continuation_count == 2 && value < 0x800) ||
      (continuation_count == 3 && value < 0x10000);
  codepoint = overlong || value > 0x10ffff || (value >= 0xd800 && value <= 0xdfff)
      ? 0xfffd : value;
  return true;
}

bool is_space(uint32_t codepoint) {
  return codepoint == ' ' || codepoint == '\t' || codepoint == 0x3000;
}

bool is_sentence_ending(uint32_t codepoint) {
  return codepoint == '.' || codepoint == '!' || codepoint == '?' ||
         codepoint == 0x3002 || codepoint == 0xff01 || codepoint == 0xff1f;
}

bool is_chinese_numeral(uint32_t codepoint) {
  switch (codepoint) {
    case 0x96f6:  // 零
    case 0x3007:  // 〇
    case 0x4e00:  // 一
    case 0x4e8c:  // 二
    case 0x4e09:  // 三
    case 0x56db:  // 四
    case 0x4e94:  // 五
    case 0x516d:  // 六
    case 0x4e03:  // 七
    case 0x516b:  // 八
    case 0x4e5d:  // 九
    case 0x5341:  // 十
    case 0x767e:  // 百
    case 0x5343:  // 千
    case 0x4e07:  // 万
    case 0x842c:  // 萬
    case 0x4e24:  // 两
    case 0x5169:  // 兩
      return true;
    default:
      return codepoint >= '0' && codepoint <= '9';
  }
}

bool is_chapter_classifier(uint32_t codepoint) {
  switch (codepoint) {
    case 0x7ae0:  // 章
    case 0x8282:  // 节
    case 0x7bc0:  // 節
    case 0x5377:  // 卷
    case 0x90e8:  // 部
    case 0x7bc7:  // 篇
    case 0x56de:  // 回
    case 0x8bdd:  // 话
    case 0x8a71:  // 話
      return true;
    default:
      return false;
  }
}

bool starts_with(std::string_view text, std::string_view prefix) {
  return text.size() >= prefix.size() && text.substr(0, prefix.size()) == prefix;
}

bool starts_with_ascii_case_insensitive(std::string_view text,
                                        std::string_view prefix) {
  if (text.size() < prefix.size()) return false;
  for (size_t i = 0; i < prefix.size(); ++i) {
    char actual = text[i];
    char expected = prefix[i];
    if (actual >= 'A' && actual <= 'Z') actual = static_cast<char>(actual - 'A' + 'a');
    if (expected >= 'A' && expected <= 'Z') expected = static_cast<char>(expected - 'A' + 'a');
    if (actual != expected) return false;
  }
  return true;
}

bool is_fixed_title(std::string_view line) {
  constexpr std::string_view prefixes[] = {
      "序章", "序言", "前言", "楔子", "引子", "后记", "後記", "尾声", "尾聲", "番外",
      "终章", "終章", "终幕", "終幕"};
  for (const std::string_view prefix : prefixes) {
    if (!starts_with(line, prefix)) continue;
    if (line.size() == prefix.size()) return true;
    const std::string_view rest = line.substr(prefix.size());
    if (starts_with(rest, " ") || starts_with(rest, "\t") ||
        starts_with(rest, "　") || starts_with(rest, ":") ||
        starts_with(rest, "：")) return true;
  }
  return false;
}

bool is_english_chapter(std::string_view line) {
  constexpr std::string_view prefix = "chapter";
  if (!starts_with_ascii_case_insensitive(line, prefix)) return false;

  size_t offset = prefix.size();
  if (offset >= line.size() || line[offset] != ' ') return false;
  while (offset < line.size() && line[offset] == ' ') ++offset;
  if (offset >= line.size()) return false;

  bool has_number = false;
  while (offset < line.size()) {
    const char value = line[offset];
    const bool decimal = value >= '0' && value <= '9';
    const char lower = value >= 'A' && value <= 'Z'
        ? static_cast<char>(value - 'A' + 'a') : value;
    const bool roman = lower == 'i' || lower == 'v' || lower == 'x' ||
                       lower == 'l' || lower == 'c' || lower == 'd' || lower == 'm';
    if (!decimal && !roman) break;
    has_number = true;
    ++offset;
  }
  return has_number && (offset == line.size() || line[offset] == ' ' ||
                        line[offset] == ':' || starts_with(line.substr(offset), "："));
}

// 返回 `第<数字><分类词>` 之后的字节偏移；不匹配返回 npos。
//
// 拆出来是为了让"标题以句末标点结尾"的宽容分支能检查分类词后面紧跟的是
// 结束符/空白（`第1章 论坛里的故事。`）还是正文（`第3章的内容他还没看。`）。
size_t chinese_chapter_prefix_end(std::string_view line) {
  size_t offset = 0;
  uint32_t codepoint = 0;
  if (!next_utf8(line, offset, codepoint) || codepoint != 0x7b2c) {  // 第
    return std::string_view::npos;
  }

  bool has_number = false;
  while (next_utf8(line, offset, codepoint) && is_chinese_numeral(codepoint)) {
    has_number = true;
  }
  if (!has_number || !is_chapter_classifier(codepoint)) return std::string_view::npos;
  return offset;  // offset 已经越过分类词
}

bool is_chinese_chapter(std::string_view line) {
  return chinese_chapter_prefix_end(line) != std::string_view::npos;
}

// `第6章 厕所中的手　　厕所的大门打开……` —— 标题和正文粘在同一行。
//
// 分隔是连续两个以上的空格类字符（普通空格 / 制表符 / 全角空格）。单个
// 空格是标题的一部分（"第1章 论坛里的故事"），所以不能只看有没有空格。
bool has_glued_body(std::string_view line) {
  int run = 0;
  size_t offset = 0;
  while (offset < line.size()) {
    size_t next = offset;
    uint32_t codepoint = 0;
    if (!next_utf8(line, next, codepoint)) break;
    if (codepoint == ' ' || codepoint == '\t' || codepoint == 0x3000) {
      if (++run >= 2) return true;
    } else {
      run = 0;
    }
    offset = next;
  }
  return false;
}

}  // namespace

std::string_view trim_chapter_title(std::string_view line) {
  while (!line.empty()) {
    size_t offset = 0;
    uint32_t codepoint = 0;
    if (!next_utf8(line, offset, codepoint) || !is_space(codepoint)) break;
    line.remove_prefix(offset);
  }
  size_t offset = 0;
  size_t end = 0;
  uint32_t codepoint = 0;
  while (next_utf8(line, offset, codepoint)) {
    if (!is_space(codepoint)) end = offset;
  }
  return line.substr(0, end);
}

// Every rule below only accepts a line whose first character is one of these.
// Checking that first lets the scanner reject the overwhelming majority of
// body lines after a single codepoint, instead of decoding the whole line three
// times (leading-space strip, trailing analysis, length count). On a 14 MB
// book that was 42 MB of redundant UTF-8 decoding and 5.6 s of index time.
bool can_start_chapter_title(uint32_t cp) {
  if (cp == 0x7b2c) return true;             // 第
  if (cp == 'c' || cp == 'C') return true;   // Chapter
  switch (cp) {
    case 0x5e8f:  // 序 (序章 / 序言)
    case 0x524d:  // 前 (前言)
    case 0x6954:  // 楔 (楔子)
    case 0x5f15:  // 引 (引子)
    case 0x540e:  // 后 (后记)
    case 0x5f8c:  // 後 (後記)
    case 0x5c3e:  // 尾 (尾声 / 尾聲)
    case 0x756a:  // 番 (番外)
    case 0x7ec8:  // 终 (终章 / 终幕)
    case 0x7d42:  // 終 (終章 / 終幕)
      return true;
    default:
      return false;
  }
}

bool is_chapter_title(std::string_view line) {
  line = trim_chapter_title(line);
  if (line.empty()) return false;
  {
    // Cheap pre-filter: a title must start with one of the known prefixes, so
    // almost every body line is rejected here after decoding one character.
    size_t probe = 0;
    uint32_t first = 0;
    if (!next_utf8(line, probe, first)) return false;
    if (!can_start_chapter_title(first)) return false;
  }

  // 计数与"最后一个可见字符"一起做：行尾空白已经由 trim_chapter_title() 去掉。
  size_t character_count = 0;
  size_t offset = 0;
  uint32_t codepoint = 0;
  uint32_t last_codepoint = 0;
  while (next_utf8(line, offset, codepoint)) {
    if (++character_count > kMaxTitleCharacters) return false;
    last_codepoint = codepoint;
  }

  // 标题以句末标点结尾非常常见：`第1章 论坛里的故事。`、`第25章 你哪来的爸？`
  // 以前一律当成正文行拒掉，于是目录里整章消失（实测一本书 1611 个标题漏 42 个，
  // 连第一章都漏）。所以只在"这行还粘着正文"时才拒绝 —— 那种行是正文，
  // 认成标题会把下一页从中间切开。
  if (is_sentence_ending(last_codepoint)) {
    if (has_glued_body(line)) return false;
    // 光放宽句末标点还不够：`第3章的内容他还没看。` 也是 `第<数字>章` 开头。
    // 真正的标题在分类词后面要么直接结束，要么跟一个空格；跟着"的/内容/里"
    // 这种字的都是正文。
    const size_t prefix_end = chinese_chapter_prefix_end(line);
    if (prefix_end == std::string_view::npos) return false;
    if (prefix_end < line.size()) {
      size_t probe = prefix_end;
      uint32_t next = 0;
      if (!next_utf8(line, probe, next) || !is_space(next)) return false;
    }
  }

  return is_chinese_chapter(line) || is_fixed_title(line) || is_english_chapter(line);
}

bool is_duplicate_title(std::string_view previous_title, std::string_view line) {
  previous_title = trim_chapter_title(previous_title);
  line = trim_chapter_title(line);
  if (previous_title.empty() || line.empty()) return false;
  if (line.size() <= previous_title.size()) return line == previous_title;
  if (line.compare(0, previous_title.size(), previous_title) != 0) return false;

  // 前缀对上之后，后面必须真的是"标题与正文的分界"，否则只是另一个更长
  // 的标题（`第1章 开始` 与 `第1章 开始之后`）——那种要保留。
  std::string_view rest = line.substr(previous_title.size());
  size_t offset = 0;
  size_t spaces = 0;
  uint32_t codepoint = 0;
  while (next_utf8(rest, offset, codepoint)) {
    if (is_space(codepoint)) {
      ++spaces;
      rest.remove_prefix(offset);
      offset = 0;
      continue;
    }
    if (is_sentence_ending(codepoint)) {
      rest.remove_prefix(offset);
      offset = 0;
      continue;
    }
    break;
  }
  if (rest.empty()) return true;  // 只差句末标点/空白：同一个标题
  if (spaces >= 2) return true;   // 标题 + 两个以上空白 + 正文
  // 标题后面直接跟对白（正文段落常这么起头）：`第10章 X “……”`。
  switch (codepoint) {
    case 0x201c:  // “
    case 0x201d:  // ”
    case 0x300c:  // 「
    case 0x300e:  // 『
    case '"':
      return true;
    default:
      return false;
  }
}

}  // namespace reader::text
