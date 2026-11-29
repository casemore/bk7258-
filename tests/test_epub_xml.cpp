// Host tests for the tolerant EPUB XML tokenizer, entity decoding and href
// resolution.
//
// Build:
//   g++ -std=c++17 -Wall -Wextra -Werror -Imain tests/test_epub_xml.cpp
//       main/epub_xml.cpp -o /tmp/test_epub_xml && /tmp/test_epub_xml

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>

#include "epub_xml.h"

using reader::epub::XmlReader;
using reader::epub::XmlToken;
using reader::epub::decode_entities;
using reader::epub::local_name;
using reader::epub::percent_decode;
using reader::epub::resolve_url;

int main() {
  {
    const std::string xml =
        "<?xml version=\"1.0\" encoding=\"utf-8\"?>\n"
        "<!DOCTYPE html [ <!ENTITY x \"y\"> ]>\n"
        "<html xmlns=\"http://www.w3.org/1999/xhtml\" xmlns:epub=\"urn:epub\">\n"
        "  <head><title>Book &amp; Title</title></head>\n"
        "  <body>\n"
        "    <h1 class=\"x\" epub:type='toc'>Chapter &#x4E00;</h1>\n"
        "    <!-- a comment with <b>tags</b> -->\n"
        "    <img src=\"images/a.jpg\" alt=\"A &quot;quoted&quot;\"/>\n"
        "    <![CDATA[raw <text> & stuff]]>\n"
        "  </body>\n"
        "</html>\n";

    XmlReader reader(xml);
    std::string starts;
    std::string ends;
    std::string texts;
    bool img_self_closing = false;
    bool saw_html = false;
    for (;;) {
      const XmlToken token = reader.next();
      if (token == XmlToken::Eof) break;
      if (token == XmlToken::StartTag) {
        starts += std::string(reader.name()) + " ";
        if (reader.name() == "html") saw_html = true;
        if (reader.name() == "h1") {
          const auto* type = reader.attribute("type");
          assert(type != nullptr && type->value == "toc");
        }
        if (reader.name() == "img") {
          img_self_closing = reader.self_closing();
          const auto* alt = reader.attribute("alt");
          const auto* src = reader.attribute("src");
          assert(alt != nullptr && alt->value == "A \"quoted\"");
          assert(src != nullptr && src->value == "images/a.jpg");
        }
      } else if (token == XmlToken::EndTag) {
        ends += std::string(reader.name()) + " ";
      } else {
        texts += reader.text();
      }
    }

    assert(saw_html);
    assert(starts.find("html ") != std::string::npos);
    assert(starts.find("h1 ") != std::string::npos);
    assert(starts.find("img ") != std::string::npos);
    assert(ends.find("html ") != std::string::npos);
    assert(img_self_closing);
    assert(texts.find("Book & Title") != std::string::npos);
    assert(texts.find("Chapter \xE4\xB8\x80") != std::string::npos);
    assert(texts.find("raw <text> & stuff") != std::string::npos);
    assert(texts.find("comment") == std::string::npos);
    assert(texts.find("DOCTYPE") == std::string::npos);
    assert(texts.find("xml version") == std::string::npos);
  }
  {
    // A stray '<' is text, not a tag.
    XmlReader reader("a < b and <3");
    std::string all;
    for (;;) {
      const XmlToken token = reader.next();
      if (token == XmlToken::Eof) break;
      if (token == XmlToken::Text) all += reader.text();
    }
    assert(all == "a < b and <3");
  }
  {
    std::string out;
    decode_entities("a &amp; b &#x4E00; &#20013; &unknown; &nbsp;", out);
    assert(out == "a & b \xE4\xB8\x80 \xE4\xB8\xAD &unknown; \xC2\xA0");
    decode_entities("&lt;tag&gt;", out);
    assert(out == "<tag>");
    decode_entities("&bad", out);
    assert(out == "&bad");
    decode_entities("&#x110000;", out);
    assert(out == "\xEF\xBF\xBD");  // out-of-range -> U+FFFD
  }
  {
    std::string out;
    reader::epub::append_utf8(0x4E00, out);
    assert(out == "\xE4\xB8\x80");
    out.clear();
    reader::epub::append_utf8(0xD800, out);
    assert(out == "\xEF\xBF\xBD");
  }
  {
    assert(percent_decode("a%20b%2Fc%zz") == "a b/c%zz");
    assert(percent_decode("%E4%B8%80") == "\xE4\xB8\x80");
  }
  {
    std::string out;
    bool fragment = false;
    assert(resolve_url("OEBPS/text/ch1.xhtml", "img/a.jpg", out));
    assert(out == "OEBPS/text/img/a.jpg");
    assert(resolve_url("OEBPS/text/ch1.xhtml", "../images/a.jpg", out));
    assert(out == "OEBPS/images/a.jpg");
    assert(resolve_url("OEBPS/text/ch1.xhtml", "./../images/a.jpg", out));
    assert(out == "OEBPS/images/a.jpg");
    assert(resolve_url("content.opf", "ch2.xhtml", out));
    assert(out == "ch2.xhtml");

    assert(!resolve_url("OEBPS/text/ch1.xhtml", "/absolute.jpg", out));
    assert(!resolve_url("OEBPS/text/ch1.xhtml", "//host/a.jpg", out));
    assert(!resolve_url("OEBPS/text/ch1.xhtml", "http://host/a.jpg", out));
    assert(!resolve_url("OEBPS/text/ch1.xhtml", "data:image/png;base64,AA", out));
    assert(!resolve_url("OEBPS/text/ch1.xhtml", "file:///a.jpg", out));
    assert(!resolve_url("OEBPS/text/ch1.xhtml", "#fragment", out, &fragment));
    assert(fragment);
    assert(!resolve_url("OEBPS/text/ch1.xhtml", "../../../etc/passwd", out));

    fragment = false;
    assert(resolve_url("OEBPS/text/ch1.xhtml", "a%20b.jpg?x=1#y", out, &fragment));
    assert(out == "OEBPS/text/a b.jpg");
    assert(fragment);
  }
  {
    assert(local_name("epub:type") == "type");
    assert(local_name("href") == "href");
    assert(local_name("dc:title") == "title");
  }

  std::printf("PASS epub xml\n");
  return 0;
}
