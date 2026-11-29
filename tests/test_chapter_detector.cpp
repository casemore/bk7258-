#include <cassert>
#include <string>

#include "chapter_detector.h"

int main() {
  using reader::text::is_chapter_title;

  assert(is_chapter_title("第一卷 第五话 天使与扫除大作战"));
  assert(is_chapter_title("第五话 天使与扫除大作战"));
  assert(is_chapter_title("第12話 再会"));
  assert(is_chapter_title("第二章 新章"));
  assert(is_chapter_title("Chapter 12 A New Start"));
  assert(is_chapter_title("序章：相遇"));
  assert(is_chapter_title("　第三回 夜谈　"));

  // The limit is Unicode characters, not UTF-8 bytes.
  assert(is_chapter_title("第一章" + std::string(37, 'A')));
  assert(!is_chapter_title("第一章" + std::string(38, 'A')));

  assert(!is_chapter_title("这是第一章的正文"));
  assert(!is_chapter_title("第一个人走进房间"));
  assert(!is_chapter_title("第五话故事结束。"));
  assert(!is_chapter_title("Chapter heading without a number"));
  return 0;
}
