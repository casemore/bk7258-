#pragma once

// READER 字形查询接口
//
// Glyph / Font 的定义在 reader_font.h（那里还声明了字体选择、SD 字体发现等），
// 本文件只提供排版需要的两个查询函数，沿用 ESP 版的分工。

#include "reader_font.h"

namespace reader::font {

// 二分查找字形；找不到返回 nullptr。
const Glyph* find(const Font& font, uint32_t codepoint);

// 字形前进宽度；缺失时回退 U+FFFD 的宽度。
int advance(const Font& font, uint32_t codepoint);

}  // namespace reader::font
