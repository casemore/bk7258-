#include <ft2build.h>
#include FT_FREETYPE_H

#include <algorithm>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <sstream>
#include <stdexcept>
#include <string>
#include <unordered_set>
#include <vector>

struct Options {
  std::string font;
  std::string output;
  std::string name = "font_generated";
  std::string format = "c";
  std::string render = "mono";
  std::string hinting = "";  // resolved after parsing: force for mono, default otherwise
  int face_index = 0;
  int size = 32;
  int threshold = 128;
  bool all = false;
  bool minimal = false;
  std::vector<std::string> texts;
  std::vector<std::string> chars;
  std::vector<std::pair<uint32_t, uint32_t>> ranges;
};

struct Glyph {
  uint32_t codepoint;
  int width;
  int height;
  int bearing_x;
  int bearing_y;
  int advance;
  std::vector<uint8_t> bitmap;
};

static void usage(const char* argv0) {
  std::cout << "Usage: " << argv0 << " --font FONT --output PATH [options]\n"
            << "  --font PATH              TTF, OTF, or TTC font\n"
            << "  --output PATH            output basename (.h/.c added for c format)\n"
            << "  --name IDENT             C identifier (default: font_generated)\n"
            << "  --size PX                FreeType EM pixel size (default: 32)\n"
            << "  --format c|header|rfont  C source, header-only, or SD binary (default: c)\n"
            << "  --render mono|threshold|gray4|gray3  1bpp, packed 2bpp, or packed 2bpp\n"
            << "                                       carrying only 3 levels (default: mono)\n"
            << "  --hinting default|none|auto|native  FreeType hinting mode\n"
            << "                                       (default: force for mono/gray3, default otherwise)\n"
            << "  --threshold 0..255       threshold mode cutoff (default: 128)\n"
            << "  --face-index N           TTC face index (default: 0)\n"
            << "  --text PATH              add all UTF-8 codepoints from text file\n"
            << "  --chars TEXT             add UTF-8 characters\n"
            << "  --range U+XXXX-U+YYYY    add a Unicode range (repeatable)\n"
            << "  --all                    add every character in the font\n"
            << "  --minimal                omit built-in CJK ranges\n"
            << "  --help                   show this help\n";
}

static uint32_t parse_codepoint(std::string s) {
  if (s.size() > 2 && s[0] == 'U' && s[1] == '+') s = s.substr(2);
  size_t pos = 0;
  unsigned long value = std::stoul(s, &pos, 16);
  if (pos != s.size() || value > 0x10ffffUL) throw std::runtime_error("invalid Unicode codepoint: " + s);
  return static_cast<uint32_t>(value);
}

static std::pair<uint32_t, uint32_t> parse_range(const std::string& value) {
  const auto dash = value.find('-');
  if (dash == std::string::npos) {
    const auto cp = parse_codepoint(value);
    return {cp, cp};
  }
  auto first = parse_codepoint(value.substr(0, dash));
  auto last = parse_codepoint(value.substr(dash + 1));
  if (first > last) throw std::runtime_error("range start is greater than end");
  return {first, last};
}

static bool next_utf8(const std::string& text, size_t& pos, uint32_t& cp) {
  if (pos >= text.size()) return false;
  const uint8_t c = static_cast<uint8_t>(text[pos++]);
  if (c < 0x80) { cp = c; return true; }
  int extra = 0;
  uint32_t value = 0;
  if ((c & 0xe0) == 0xc0) { extra = 1; value = c & 0x1f; }
  else if ((c & 0xf0) == 0xe0) { extra = 2; value = c & 0x0f; }
  else if ((c & 0xf8) == 0xf0) { extra = 3; value = c & 0x07; }
  else { cp = 0xfffd; return true; }
  if (pos + static_cast<size_t>(extra) > text.size()) { pos = text.size(); cp = 0xfffd; return true; }
  for (int i = 0; i < extra; ++i) {
    const uint8_t d = static_cast<uint8_t>(text[pos]);
    if ((d & 0xc0) != 0x80) { cp = 0xfffd; return true; }
    value = (value << 6) | (d & 0x3f);
    ++pos;
  }
  const bool overlong = (extra == 1 && value < 0x80) || (extra == 2 && value < 0x800) || (extra == 3 && value < 0x10000);
  if (overlong || value > 0x10ffff || (value >= 0xd800 && value <= 0xdfff)) cp = 0xfffd;
  else cp = value;
  return true;
}

static std::string read_all(const std::string& path) {
  std::ifstream in(path, std::ios::binary);
  if (!in) throw std::runtime_error("cannot read " + path);
  return std::string((std::istreambuf_iterator<char>(in)), std::istreambuf_iterator<char>());
}

static std::string guard_name(std::string name) {
  for (char& c : name) if (!std::isalnum(static_cast<unsigned char>(c))) c = '_';
  return name + "_H";
}

static void add_utf8(std::unordered_set<uint32_t>& set, const std::string& text) {
  size_t pos = 0; uint32_t cp = 0;
  while (next_utf8(text, pos, cp)) set.insert(cp);
}

static Options parse_args(int argc, char** argv) {
  Options o;
  for (int i = 1; i < argc; ++i) {
    const std::string a = argv[i];
    auto need = [&](const char* flag) -> std::string {
      if (i + 1 >= argc) throw std::runtime_error(std::string(flag) + " needs a value");
      return argv[++i];
    };
    if (a == "--help" || a == "-h") { usage(argv[0]); std::exit(0); }
    else if (a == "--font") o.font = need("--font");
    else if (a == "--output") o.output = need("--output");
    else if (a == "--name") o.name = need("--name");
    else if (a == "--format") o.format = need("--format");
    else if (a == "--render") o.render = need("--render");
    else if (a == "--hinting") o.hinting = need("--hinting");
    else if (a == "--threshold") o.threshold = std::stoi(need("--threshold"));
    else if (a == "--size") o.size = std::stoi(need("--size"));
    else if (a == "--face-index") o.face_index = std::stoi(need("--face-index"));
    else if (a == "--text") o.texts.push_back(need("--text"));
    else if (a == "--chars") o.chars.push_back(need("--chars"));
    else if (a == "--range") o.ranges.push_back(parse_range(need("--range")));
    else if (a == "--all") o.all = true;
    else if (a == "--minimal") o.minimal = true;
    else throw std::runtime_error("unknown option: " + a);
  }
  if (o.font.empty() || o.output.empty()) throw std::runtime_error("--font and --output are required");
  if (o.size <= 0 || o.size > 512) throw std::runtime_error("--size must be 1..512");
  if (o.threshold < 0 || o.threshold > 255) throw std::runtime_error("--threshold must be 0..255");
  if (o.format != "c" && o.format != "header" && o.format != "rfont")
    throw std::runtime_error("--format must be c, header, or rfont");
  if (o.render != "mono" && o.render != "threshold" && o.render != "gray4" &&
      o.render != "gray3")
    throw std::runtime_error("--render must be mono, threshold, gray4, or gray3");
  if (!o.hinting.empty() && o.hinting != "default" && o.hinting != "none" &&
      o.hinting != "auto" && o.hinting != "force" && o.hinting != "native")
    throw std::runtime_error("--hinting must be default, none, auto/force, or native");
  // 1bpp mono benefits from FreeType's auto-hinter: the native CFF hinter used
  // by Source Han fonts does not grid-fit vertical stems the way 1bpp needs.
  // Gray4 keeps FreeType's normal native-hinter preference.
  //
  // gray3 targets TextAA, which only has three visible levels (black / one
  // gray / white). Its single gray level cannot carry a half-covered stem the
  // way gray4's two can, so the auto-hinter's stem grid-fitting matters here
  // for the same reason it does in mono: stems land on whole pixels instead of
  // being split into an ambiguous gray. Quantizing 255 coverage levels straight
  // to 3 also avoids the double quantization that re-quantizing a gray4 font
  // in the renderer would cause.
  if (o.hinting.empty())
    o.hinting = (o.render == "mono" || o.render == "gray3") ? "force" : "default";
  return o;
}

static void emit_byte(std::ostream& out, size_t& column, uint8_t value) {
  if (column == 0) out << "  ";
  out << "0x" << std::hex << std::setw(2) << std::setfill('0') << static_cast<unsigned>(value) << std::dec;
  ++column;
  if (column == 16) { out << ",\n"; column = 0; } else out << ", ";
}

int main(int argc, char** argv) {
  try {
    Options o = parse_args(argc, argv);
    FT_Library library = nullptr;
    if (FT_Init_FreeType(&library)) throw std::runtime_error("FreeType initialization failed");
    FT_Face face = nullptr;
    if (FT_New_Face(library, o.font.c_str(), o.face_index, &face)) throw std::runtime_error("cannot open font face");
    if (FT_Set_Pixel_Sizes(face, 0, static_cast<FT_UInt>(o.size))) throw std::runtime_error("cannot set pixel size");

    std::unordered_set<uint32_t> codepoints;
    for (uint32_t cp = 0x20; cp <= 0x7e; ++cp) codepoints.insert(cp);
    if (!o.minimal) {
    for (uint32_t cp = 0x2000; cp <= 0x206f; ++cp) codepoints.insert(cp);
    for (uint32_t cp = 0x2500; cp <= 0x257f; ++cp) codepoints.insert(cp);
    for (uint32_t cp = 0x25a0; cp <= 0x25ff; ++cp) codepoints.insert(cp);
    for (uint32_t cp = 0x2600; cp <= 0x26ff; ++cp) codepoints.insert(cp);
    for (uint32_t cp = 0x3000; cp <= 0x303f; ++cp) codepoints.insert(cp);
    // Japanese punctuation, hiragana, katakana and phonetic extensions.
    for (uint32_t cp = 0x3040; cp <= 0x309f; ++cp) codepoints.insert(cp);
    for (uint32_t cp = 0x30a0; cp <= 0x30ff; ++cp) codepoints.insert(cp);
    for (uint32_t cp = 0x31f0; cp <= 0x31ff; ++cp) codepoints.insert(cp);
    // Extension A is optional via --range U+3400-U+4DBF; keeping it out of the
    // default set leaves enough PSRAM for the reader frame buffers.
    for (uint32_t cp = 0x4e00; cp <= 0x9fff; ++cp) codepoints.insert(cp);
    for (uint32_t cp = 0xff01; cp <= 0xff9f; ++cp) codepoints.insert(cp);
    }
    codepoints.insert(0xfffd);
    for (const auto& text : o.texts) add_utf8(codepoints, read_all(text));
    for (const auto& text : o.chars) add_utf8(codepoints, text);
    for (const auto& range : o.ranges) for (uint32_t cp = range.first; cp <= range.second; ++cp) codepoints.insert(cp);
    if (o.all) {
      FT_ULong cp = 0; FT_UInt glyph = 0;
      do { cp = FT_Get_Next_Char(face, cp, &glyph); if (glyph) codepoints.insert(static_cast<uint32_t>(cp)); } while (glyph != 0);
    }

    std::vector<uint32_t> sorted(codepoints.begin(), codepoints.end());
    std::sort(sorted.begin(), sorted.end());
    std::vector<Glyph> glyphs;
    size_t missing = 0;
    for (uint32_t cp : sorted) {
      FT_UInt glyph_index = FT_Get_Char_Index(face, cp);
      if (glyph_index == 0) { ++missing; continue; }
      FT_Int32 flags = FT_LOAD_DEFAULT;
      if (o.render == "mono") flags |= FT_LOAD_TARGET_MONO;
      if (o.hinting == "none") flags |= FT_LOAD_NO_HINTING;
      else if (o.hinting == "auto" || o.hinting == "force") flags |= FT_LOAD_FORCE_AUTOHINT;
      else if (o.hinting == "native") flags |= FT_LOAD_NO_AUTOHINT;
      if (FT_Load_Glyph(face, glyph_index, flags) || FT_Render_Glyph(face->glyph, o.render == "mono" ? FT_RENDER_MODE_MONO : FT_RENDER_MODE_NORMAL)) { ++missing; continue; }
      const FT_GlyphSlot slot = face->glyph;
      Glyph g{cp, static_cast<int>(slot->bitmap.width), static_cast<int>(slot->bitmap.rows), slot->bitmap_left, slot->bitmap_top, static_cast<int>(slot->advance.x >> 6), {}};
      const bool gray4 = o.render == "gray4" || o.render == "gray3";
      const bool gray3 = o.render == "gray3";
      const size_t row_bytes = gray4 ? static_cast<size_t>((g.width + 3) / 4)
                                     : static_cast<size_t>((g.width + 7) / 8);
      g.bitmap.assign(row_bytes * static_cast<size_t>(g.height), 0);
      for (int y = 0; y < g.height; ++y) {
        for (int x = 0; x < g.width; ++x) {
          if (gray4) {
            const uint8_t coverage = slot->bitmap.buffer[y * slot->bitmap.pitch + x];
            uint8_t level;
            if (gray3) {
              // TextAA has three visible levels. Quantize FreeType's 255
              // coverage levels straight to 3 so the shape is only quantized
              // once: 0 = white, 1 = the single gray, 3 = black. The 2bpp
              // container still stores 2 bits per pixel (the .rfont header only
              // accepts bpp 1 or 2), but level 2 is never produced.
              level = coverage < 85 ? 0 : (coverage < 170 ? 1 : 3);
            } else {
              level = static_cast<uint8_t>((static_cast<unsigned>(coverage) * 3 + 127) / 255);
            }
            g.bitmap[static_cast<size_t>(y) * row_bytes + static_cast<size_t>(x) / 4] |=
                static_cast<uint8_t>(level << (6 - 2 * (x % 4)));
          } else {
            bool on = false;
            if (o.render == "mono") on = (slot->bitmap.buffer[y * slot->bitmap.pitch + x / 8] & (0x80 >> (x % 8))) != 0;
            else on = slot->bitmap.buffer[y * slot->bitmap.pitch + x] >= o.threshold;
            if (on) g.bitmap[static_cast<size_t>(y) * row_bytes + static_cast<size_t>(x) / 8] |= static_cast<uint8_t>(0x80 >> (x % 8));
          }
        }
      }
      glyphs.push_back(std::move(g));
    }
    if (glyphs.empty()) throw std::runtime_error("font produced no glyphs");

    if (o.format == "rfont") {
      std::string path = o.output;
      if (path.size() < 6 || path.substr(path.size() - 6) != ".rfont") path += ".rfont";
      std::ofstream out(path, std::ios::binary);
      if (!out) throw std::runtime_error("cannot create " + path);
      auto u8 = [&](uint8_t v) { out.put(static_cast<char>(v)); };
      auto u16 = [&](uint16_t v) { u8(v & 0xff); u8((v >> 8) & 0xff); };
      auto u32 = [&](uint32_t v) { u16(v & 0xffff); u16((v >> 16) & 0xffff); };
      auto i16 = [&](int16_t v) { u16(static_cast<uint16_t>(v)); };
      constexpr uint32_t header_size = 40;
      constexpr uint32_t record_size = 24;
      const uint32_t glyphs_offset = header_size;
      const uint32_t bitmap_offset = glyphs_offset + static_cast<uint32_t>(glyphs.size()) * record_size;
      uint32_t bitmap_size = 0;
      for (const auto& g : glyphs) bitmap_size += static_cast<uint32_t>(g.bitmap.size());
      const char magic[8] = {'R','F','O','N','T','1','\0','\0'};
      out.write(magic, sizeof(magic));
      // gray3 stores three levels in the same 2bpp container (the .rfont header
      // only accepts bpp 1 or 2), so it must advertise bpp 2 like gray4.
      u16(1); u8((o.render == "gray4" || o.render == "gray3") ? 2 : 1); u8(0);
      u16(static_cast<uint16_t>(o.size));
      u16(static_cast<uint16_t>(face->size->metrics.height / 64));
      u16(static_cast<uint16_t>(face->size->metrics.ascender / 64));
      i16(static_cast<int16_t>((-face->size->metrics.descender) / 64));
      u32(static_cast<uint32_t>(glyphs.size())); u32(bitmap_size);
      u32(glyphs_offset); u32(bitmap_offset); u32(bitmap_offset + bitmap_size);
      uint32_t offset = 0;
      for (const auto& g : glyphs) {
        u32(g.codepoint); u16(g.width); u16(g.height); i16(g.bearing_x);
        i16(g.bearing_y); i16(g.advance); u16(0); u32(offset);
        u32(static_cast<uint32_t>(g.bitmap.size()));
        offset += static_cast<uint32_t>(g.bitmap.size());
      }
      for (const auto& g : glyphs)
        out.write(reinterpret_cast<const char*>(g.bitmap.data()), g.bitmap.size());
      out.close();
      FT_Done_Face(face); FT_Done_FreeType(library);
      std::cout << "Generated " << glyphs.size() << " glyphs, " << missing
                << " missing, " << path << "\n";
      return 0;
    }

    std::string base = o.output;
    if (base.size() > 2 && base.substr(base.size() - 2) == ".h") base.resize(base.size() - 2);
    if (base.size() > 2 && base.substr(base.size() - 2) == ".c") base.resize(base.size() - 2);
    const std::string header_path = base + ".h";
    const std::string source_path = base + ".c";
    std::ofstream h(header_path);
    if (!h) throw std::runtime_error("cannot create " + header_path);
    const std::string guard = guard_name(o.name);
    h << "#ifndef " << guard << "\n#define " << guard << "\n#include <stdint.h>\n#ifdef __cplusplus\nextern \"C\" {\n#endif\n\n";
    h << "typedef struct { uint32_t codepoint; uint16_t width, height; int16_t bearing_x, bearing_y, advance; uint32_t offset; uint32_t size; } " << o.name << "_glyph_t;\n";
    h << "typedef struct { uint16_t pixel_size, line_height, ascender, descender; uint32_t glyph_count, bitmap_size; const " << o.name << "_glyph_t* glyphs; const uint8_t* bitmap; } " << o.name << "_font_t;\n";
    h << "extern const " << o.name << "_font_t " << o.name << ";\nextern const " << o.name << "_glyph_t " << o.name << "_glyphs[];\nextern const uint8_t " << o.name << "_bitmap[];\n\n#ifdef __cplusplus\n}\n#endif\n#endif\n";
    h.close();
    if (o.format == "c") {
      std::ofstream c(source_path);
      if (!c) throw std::runtime_error("cannot create " + source_path);
      c << "#include \"" << header_path.substr(header_path.find_last_of("/\\") + 1) << "\"\n\n";
      c << "const " << o.name << "_glyph_t " << o.name << "_glyphs[] = {\n";
      uint32_t offset = 0;
      for (const auto& g : glyphs) { c << "  {0x" << std::hex << g.codepoint << std::dec << ", " << g.width << ", " << g.height << ", " << g.bearing_x << ", " << g.bearing_y << ", " << g.advance << ", " << offset << ", " << g.bitmap.size() << "},\n"; offset += static_cast<uint32_t>(g.bitmap.size()); }
      c << "};\n\nconst uint8_t " << o.name << "_bitmap[] = {\n";
      size_t column = 0; for (const auto& g : glyphs) for (uint8_t b : g.bitmap) emit_byte(c, column, b);
      if (column) c << "\n";
      c << "};\n\nconst " << o.name << "_font_t " << o.name << " = {" << o.size << ", " << face->size->metrics.height / 64 << ", " << face->size->metrics.ascender / 64 << ", " << (-face->size->metrics.descender) / 64 << ", " << glyphs.size() << ", " << offset << ", " << o.name << "_glyphs, " << o.name << "_bitmap};\n";
      c.close();
    }
    FT_Done_Face(face); FT_Done_FreeType(library);
    std::cout << "Generated " << glyphs.size() << " glyphs, " << missing << " missing, " << (o.format == "c" ? header_path + " and " + source_path : header_path) << "\n";
    return 0;
  } catch (const std::exception& e) { std::cerr << "fontconv: " << e.what() << "\n"; return 2; }
}
