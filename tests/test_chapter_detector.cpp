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

  // 标题以句末标点结尾：中文网文里很常见，以前整章都进不了目录
  // （实测一本书 1611 个标题漏 42 个，连第一章都漏）。
  assert(is_chapter_title("第1章 论坛里的故事。"));
  assert(is_chapter_title("第25章 你哪来的爸？"));
  assert(is_chapter_title("第28章 借钱。"));
  assert(is_chapter_title("第36章 成长之中."));

  // 但"标题后面粘着正文"的行仍是正文行：认成标题会把下一页从中间切开。
  assert(!is_chapter_title(
      "第6章 厕所中的手　　厕所的大门打开，一只惨白的手掌从黑暗之中伸了出来。"));
  assert(!is_chapter_title("第5章 迷路　　“有人吗？”他喊了一声。"));
  // 分类词后面跟着正文实词（不是空格也不是结束）的，也不是标题。
  assert(!is_chapter_title("第3章的内容他还没看。"));
  return 0;
}
