// Host tests for the streaming XHTML -> text converter.
//
// Build:
//   g++ -std=c++17 -Wall -Wextra -Werror -Imain tests/test_epub_html.cpp
//       main/epub_html.cpp main/epub_xml.cpp -o /tmp/test_epub_html
//       && /tmp/test_epub_html

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "epub_html.h"

namespace {

class Collector : public reader::epub::HtmlDelegate {
 public:
  bool on_text(const char* data, size_t size) override {
    flush_pending();
    written_ = true;
    out.append(data, size);
    return true;
  }
  bool on_newline() override {
    if (pending_ < 1) pending_ = 1;
    return true;
  }
  bool on_paragraph_break() override {
    pending_ = 2;
    return true;
  }
  bool on_image(const reader::epub::HtmlImageRef& image) override {
    flush_pending();
    written_ = true;
    images.push_back(image);
    out += "[IMG:" + image.zip_path + "]";
    pending_ = 2;
    return true;
  }
  bool on_body_start(std::string_view text) override {
    ++body_starts;
    title = std::string(text);
    return true;
  }
  void tick() override {}

  std::string out;
  std::string title;
  std::vector<reader::epub::HtmlImageRef> images;
  int body_starts = 0;

 private:
  void flush_pending() {
    if (pending_ == 0) return;
    if (written_) out.append(static_cast<size_t>(pending_), '\n');
    pending_ = 0;
  }

  int pending_ = 0;
  bool written_ = false;
};

std::vector<reader::epub::HtmlImageRef> last_images;
std::string last_title;
int last_body_starts = 0;

std::string run(const std::string& document, std::string_view path = "OEBPS/text/ch1.xhtml",
                bool byte_at_a_time = false) {
  Collector collector;
  {
    reader::epub::HtmlToText parser(collector, path);
    if (byte_at_a_time) {
      for (char ch : document) {
        const auto byte = static_cast<uint8_t>(ch);
        if (!parser.feed(&byte, 1)) break;
      }
    } else {
      if (!parser.feed(reinterpret_cast<const uint8_t*>(document.data()), document.size())) {
        std::printf("feed failed\n");
      }
    }
    if (!parser.finish()) std::printf("finish failed\n");
  }
  // The collector owns the results; copy them out before it dies.
  last_images = collector.images;
  last_title = collector.title;
  last_body_starts = collector.body_starts;
  return collector.out;
}

}  // namespace

int main() {
  const std::string document =
      "<html><head><title>Book &amp; Title</title>"
      "<style>.x{color:red}</style></head>"
      "<body><h1>第一章 起点</h1>"
      "<p>Hello&nbsp; <b>world</b>!</p>"
      "<p>中文 English 中文</p>"
      "<p>第二段。</p>"
      "<img src=\"img/a.jpg\" alt=\"cover\"/>"
      "<p>After</p></body></html>";

  // A space between two CJK characters is dropped (Chinese typography does not
  // need it); spaces between Latin words are kept. Chinese paragraphs get the
  // two full-width spaces that EPUBs normally supply via text-indent; the
  // heading, Latin paragraphs and the paragraph after an image stay flush.
  const std::string expected =
      "第一章起点\n\nHello world!\n\n\xE3\x80\x80\xE3\x80\x80" "中文English中文\n\n"
      "\xE3\x80\x80\xE3\x80\x80" "第二段。\n\n"
      "[IMG:OEBPS/text/img/a.jpg]\n\nAfter";

  {
    const std::string out = run(document);
    if (out != expected) {
      std::printf("GOT     : [%s]\nEXPECTED: [%s]\n", out.c_str(), expected.c_str());
    }
    assert(out == expected);
    assert(last_body_starts == 1);
    assert(last_title == "Book & Title");
    assert(last_images.size() == 1);
    assert(last_images[0].zip_path == "OEBPS/text/img/a.jpg");
    assert(last_images[0].alt == "cover");
  }
  {
    // Same result when every byte arrives separately: tags, entities and UTF-8
    // all cross chunk boundaries.
    assert(run(document, "OEBPS/text/ch1.xhtml", true) == expected);
  }
  {
    // script/style bodies and comments are dropped, even when they contain
    // markup that looks real.
    const std::string out = run(
        "<body><script>var x = \"<b>bad</b>\";</script>"
        "<style>.x{ content: '</p>'; }</style>"
        "<!-- hidden <p>text</p> -->"
        "<p>Good</p></body>");
    assert(out == "Good");
  }
  {
    // ruby annotations (rt/rp) are dropped, the base text stays.
    const std::string out = run("<body><p><ruby>漢<rt>kan</rt></ruby>字</p></body>");
    assert(out == "\xE3\x80\x80\xE3\x80\x80" "漢字");
  }
  {
    // A Chinese paragraph that opens with a quote still gets the indent.
    const std::string out = run("<body><p>\xE2\x80\x9C\xE4\xBD\xA0\xE5\xA5\xBD"
                                "\xE3\x80\x82\xE2\x80\x9D\xE4\xBB\x96\xE8\xAF\xB4"
                                "\xE3\x80\x82</p></body>");
    assert(out == "\xE3\x80\x80\xE3\x80\x80\xE2\x80\x9C\xE4\xBD\xA0\xE5\xA5\xBD"
                  "\xE3\x80\x82\xE2\x80\x9D\xE4\xBB\x96\xE8\xAF\xB4\xE3\x80\x82");
  }
  {
    // List items and table cells are not paragraphs; no indent is added.
    assert(run("<body><ul><li>\xE9\xA1\xB9\xE7\x9B\xAE</li></ul></body>") ==
           "\xC2\xB7 " "\xE9\xA1\xB9\xE7\x9B\xAE");
    assert(run("<body><table><tr><td>\xE4\xB8\xAD\xE6\x96\x87</td></tr></table></body>") ==
           "\xE4\xB8\xAD\xE6\x96\x87");
  }
  {
    // Table text is kept; cells are separated by a space and rows by breaks.
    const std::string out = run(
        "<body><table><tr><td>A</td><td>B</td></tr>"
        "<tr><td>C</td><td>D</td></tr></table></body>");
    assert(out.find("A B") != std::string::npos);
    assert(out.find("C D") != std::string::npos);
  }
  {
    // Lists get a bullet and one item per line.
    const std::string out = run("<body><ul><li>One</li><li>Two</li></ul></body>");
    assert(out == "· One\n\n· Two");
  }
  {
    // <br> is a single newline inside a paragraph.
    const std::string out = run("<body><p>A<br/>B</p></body>");
    assert(out == "A\nB");
  }
  {
    // SVG <image> is extracted; other SVG content is ignored.
    const std::string out = run(
        "<body><svg xmlns=\"http://www.w3.org/2000/svg\">"
        "<rect width=\"10\" height=\"10\"/>"
        "<image xlink:href=\"../img/b.jpg\"/>"
        "</svg><p>After</p></body>");
    assert(out == "[IMG:OEBPS/img/b.jpg]\n\nAfter");
    assert(last_images.size() == 1);
  }
  {
    // Remote and data images are skipped; a missing src is ignored.
    const std::string out = run(
        "<body><img src=\"https://example.com/a.jpg\"/>"
        "<img src=\"data:image/png;base64,AA\"/>"
        "<img alt=\"no src\"/><p>Text</p></body>");
    assert(out == "Text");
    assert(last_images.empty());
  }
  {
    // A document with no visible body text never starts a body (no empty
    // chapter marker for an empty spine item).
    const std::string out = run("<html><head><title>T</title></head><body><p> </p></body></html>");
    assert(out.empty());
    assert(last_body_starts == 0);
  }
  {
    // CDATA is text (not markup).
    const std::string out = run("<body><p>A<![CDATA[<b>&x</b>]]>B</p></body>");
    assert(out == "A<b>&x</b>B");
  }

  std::printf("PASS epub html\n");
  return 0;
}
