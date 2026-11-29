#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace reader::epub {

enum class XmlToken { Eof, StartTag, EndTag, Text };

struct XmlAttribute {
  std::string name;   // local name (namespace prefix stripped)
  std::string value;  // entity-decoded
};

// Tolerant pull tokenizer for the small XML documents inside an EPUB
// (container.xml, the OPF, NCX). Comments, processing instructions and the
// DOCTYPE are skipped; CDATA becomes Text. It does not validate nesting or
// namespaces beyond stripping prefixes, because real EPUBs in the wild are
// frequently sloppy and reading the book matters more than rejecting it.
class XmlReader {
 public:
  explicit XmlReader(std::string_view document) : document_(document) {}

  XmlToken next();
  std::string_view name() const { return name_; }          // local name
  std::string_view raw_name() const { return raw_name_; }
  bool self_closing() const { return self_closing_; }
  std::string_view text() const { return text_; }
  const std::vector<XmlAttribute>& attributes() const { return attributes_; }
  const XmlAttribute* attribute(std::string_view local_name) const;
  bool at_end() const { return position_ >= document_.size(); }

 private:
  void parse_text();
  XmlToken parse_tag();
  void parse_attributes();

  std::string_view document_;
  size_t position_ = 0;
  std::string raw_name_;
  std::string name_;
  std::string text_;
  std::vector<XmlAttribute> attributes_;
  bool self_closing_ = false;
};

// Decodes XML predefined entities, numeric character references and the common
// HTML named entities. Unknown entities are copied literally. Always succeeds
// (malformed references become U+FFFD), returning true for API symmetry.
bool decode_entities(std::string_view in, std::string& out);

// Appends one Unicode scalar as UTF-8. Invalid scalars become U+FFFD.
void append_utf8(uint32_t codepoint, std::string& out);

std::string percent_decode(std::string_view in);

// Resolves a package-relative href against the document that contains it.
// Strips the fragment and query (had_fragment reports the former), rejects
// remote/data/absolute URLs, percent-decodes and normalises `.`/`..`. Returns
// false when no local document path remains (remote URL, fragment-only, or a
// path that escapes the archive root).
bool resolve_url(std::string_view base_doc, std::string_view href, std::string& out,
                 bool* had_fragment = nullptr);

// Local part of an XML name (`epub:type` -> `type`).
std::string_view local_name(std::string_view name);

}  // namespace reader::epub
