// Regression test: a chapter title preceded by a blank line must not leave the
// blank line alone on a page.
//
// The chapter-title rule used to break the page as soon as `lines > 0`. When a
// book puts an empty line before the title (most TXT conversions do), that one
// empty line was laid out first, the title check then fired, and the page was
// committed holding nothing but "\n" -- a blank page before every chapter.
// Reported on 实教28.txt: page 348 was a 2-byte page whose only content was the
// newline before "第二十八卷 三年级篇 5 ○石上的战略".
//
// Invariant: no page may be visually blank, and every chapter title must still
// start at the top of its page.
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <vector>

#include "config.h"
#include "text_layout.h"
#include "txt_reader.h"

namespace {

bool visually_blank(const std::string& page) {
  for (char ch : page) {
    if (ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n') return false;
  }
  return true;
}

void write_file(const char* path, const std::string& data) {
  FILE* file = std::fopen(path, "wb");
  assert(file != nullptr);
  assert(std::fwrite(data.data(), 1, data.size(), file) == data.size());
  std::fclose(file);
}

// UTF-16LE book: chapters separated by a blank line before the title, which is
// the shape that produced the blank page.
std::string make_book(size_t chapters) {
  std::string out;
  const uint16_t bom = 0xfeff;
  out.append(reinterpret_cast<const char*>(&bom), 2);
  auto add = [&out](const char* utf8) {
    // ASCII-only test text, so the transcode is a plain widening.
    for (const char* p = utf8; *p != '\0'; ++p) {
      const uint16_t unit = static_cast<unsigned char>(*p);
      out.append(reinterpret_cast<const char*>(&unit), 2);
    }
  };
  for (size_t c = 0; c < chapters; ++c) {
    char line[128];
    for (int para = 0; para < 18; ++para) {
      std::snprintf(line, sizeof line,
                    "Line %d of body text for chapter %d, long enough to fill a row.\n", para,
                    int(c));
      add(line);
    }
    // Blank line before the title: this is what used to become its own page.
    add("\n");
    std::snprintf(line, sizeof line, "Chapter %d Title\n\n", int(c));
    add(line);
    for (int para = 0; para < 24; ++para) {
      std::snprintf(line, sizeof line,
                    "Content %d after the title in chapter %d, filling rows as usual.\n", para,
                    int(c));
      add(line);
    }
  }
  return out;
}

void check(const char* path) {
  reader::text::Reader reader;
  assert(reader.open(path) == READER_OK);
  reader::text::PageIndex index;
  assert(reader.build_index(index) == READER_OK);

  size_t blanks = 0;
  std::string joined;
  for (uint32_t p = 0; p < reader.page_count(); ++p) {
    std::string page;
    assert(reader.read_page(p, page) == READER_OK);
    if (visually_blank(page)) {
      if (blanks == 0) {
        std::printf("blank page %u (span %llu bytes)\n", p,
                    (unsigned long long)((p + 1 < reader.page_count() ? reader.page_offset(p + 1)
                                                                      : index.file_size) -
                                         reader.page_offset(p)));
      }
      ++blanks;
    }
    joined += page;
  }

  // Every chapter title must still be the first thing on its page.
  size_t misaligned = 0;
  for (const auto& chapter : reader.chapters()) {
    if (chapter.page >= reader.page_count()) continue;
    std::string page;
    assert(reader.read_page(chapter.page, page) == READER_OK);
    // Skip leading whitespace: the title is the first visible line.
    size_t at = 0;
    while (at < page.size() && (page[at] == ' ' || page[at] == '\n' || page[at] == '\r')) ++at;
    const std::string head = page.substr(at, chapter.title.size() + 2);
    if (head.find(chapter.title.substr(0, 8)) == std::string::npos) {
      if (misaligned == 0) {
        std::printf("chapter page %u does not start with '%s'\n", chapter.page,
                    chapter.title.c_str());
      }
      ++misaligned;
    }
  }

  std::printf("pages=%u chapters=%zu blank=%zu misaligned=%zu\n", reader.page_count(),
              reader.chapters().size(), blanks, misaligned);
  assert(blanks == 0);
  assert(misaligned == 0);
  assert(!reader.chapters().empty());
}

}  // namespace

int main() {
  const char* path = "/tmp/reader_blank_line_chapter.txt";
  write_file(path, make_book(24));
  std::remove((std::string(path) + ".ridx").c_str());
  check(path);
  std::remove(path);
  std::remove((std::string(path) + ".ridx").c_str());
  std::printf("PASS blank line before chapter\n");
  return 0;
}
