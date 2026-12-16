#pragma once

#include <cstdint>
#include <string_view>

namespace reader::text {

// Returns true if a trimmed line looks like a standalone chapter title.
bool is_chapter_title(std::string_view line);

// 目录里显示的标题必须去掉首尾空白。网文常在标题前后留缩进
// （`　　第10章 生命倒计时`），原样存进 `.ridx` 后目录里就多出一个空格。
std::string_view trim_chapter_title(std::string_view line);

// 网文常见的版式：单独一行标题，紧接着的正文段落又以同样的标题开头：
//
//     第10章 生命倒计时
//     　　第10章 生命倒计时　　“都手牵手，跟着我，别走散……”
//
// 后一行是正文。只看单行的 is_chapter_title() 判不出来（它的长度正好卡在
// 标题上限内），认成标题会让目录里凭空多出一个"第10章"，并且标题页后面紧跟
// 一张几乎空白的页（标题一行排完就"新章节换页"）。所以要拿上一章的标题当
// 上下文：只有 `previous_title` 完整出现在行首、后面跟着分隔空白或对白引号时，
// 才判定这一行是正文。
bool is_duplicate_title(std::string_view previous_title, std::string_view line);

// True when a line whose first non-space codepoint is `codepoint` can possibly
// match one of the title rules. Scanners operating on raw text use this to
// reject ordinary body lines before decoding or transcoding them.
bool can_start_chapter_title(uint32_t codepoint);

}  // namespace reader::text
