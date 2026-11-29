// READER WiFi 传书 —— HTTP / multipart 纯函数实现。
//
// 这些函数没有平台依赖，宿主机单测见 tests/test_wifi_http.cpp。

#include "wifi_http_util.h"

#include <algorithm>
#include <cctype>
#include <cstring>

namespace reader::wifi {
namespace {

constexpr size_t kMaxUploadNameBytes = 120;

char lower_ascii(char c) {
  return static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
}

bool is_space(char c) { return c == ' ' || c == '\t'; }

std::string_view trim_ascii(std::string_view text) {
  size_t begin = 0;
  size_t end = text.size();
  while (begin < end && is_space(text[begin])) ++begin;
  while (end > begin && is_space(text[end - 1])) --end;
  return text.substr(begin, end - begin);
}

bool starts_with_ci(std::string_view text, std::string_view prefix) {
  if (text.size() < prefix.size()) return false;
  for (size_t i = 0; i < prefix.size(); ++i) {
    if (lower_ascii(text[i]) != lower_ascii(prefix[i])) return false;
  }
  return true;
}

/* 在分号处切分，但引号内的分号不切（文件名可能含 ';'）。 */
std::vector<std::string_view> split_semicolon(std::string_view text) {
  std::vector<std::string_view> parts;
  size_t begin = 0;
  bool quoted = false;
  bool escaped = false;
  for (size_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    if (escaped) {
      escaped = false;
      continue;
    }
    if (c == '\\' && quoted) {
      escaped = true;
      continue;
    }
    if (c == '"') {
      quoted = !quoted;
      continue;
    }
    if (c == ';' && !quoted) {
      parts.push_back(text.substr(begin, i - begin));
      begin = i + 1;
    }
  }
  parts.push_back(text.substr(begin));
  return parts;
}

std::string unquote(std::string_view value) {
  value = trim_ascii(value);
  if (value.size() >= 2 && value.front() == '"' && value.back() == '"') {
    value = value.substr(1, value.size() - 2);
  }
  /* 只还原 \" 和 \\。Windows 路径里的 \fakepath\ 必须原样保留，
   * 否则 sanitize 之前就丢掉了路径分隔符（见 test_wifi_http）。 */
  std::string out;
  out.reserve(value.size());
  for (size_t i = 0; i < value.size(); ++i) {
    const char c = value[i];
    if (c == '\\' && i + 1 < value.size() &&
        (value[i + 1] == '"' || value[i + 1] == '\\')) {
      out.push_back(value[i + 1]);
      ++i;
    } else {
      out.push_back(c);
    }
  }
  return out;
}

int hex_value(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

bool is_digit(char c) { return c >= '0' && c <= '9'; }

char lower_char(char c) {
  return (c >= 'A' && c <= 'Z') ? static_cast<char>(c - 'A' + 'a') : c;
}

void append_codepoint_utf8(std::string &out, uint32_t cp) {
  if (cp < 0x80) {
    out.push_back(static_cast<char>(cp));
  } else if (cp < 0x800) {
    out.push_back(static_cast<char>(0xC0 | (cp >> 6)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else if (cp < 0x10000) {
    out.push_back(static_cast<char>(0xE0 | (cp >> 12)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  } else {
    out.push_back(static_cast<char>(0xF0 | (cp >> 18)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 12) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | ((cp >> 6) & 0x3F)));
    out.push_back(static_cast<char>(0x80 | (cp & 0x3F)));
  }
}

bool parse_hex4(std::string_view text, size_t pos, uint32_t &value) {
  if (pos + 4 > text.size()) return false;
  uint32_t out = 0;
  for (size_t i = 0; i < 4; ++i) {
    const int digit = hex_value(text[pos + i]);
    if (digit < 0) return false;
    out = (out << 4) | static_cast<uint32_t>(digit);
  }
  value = out;
  return true;
}

/* 解析一个 JSON 字符串（text[pos] 必须是 '"'）。 */
bool parse_json_string(std::string_view text, size_t pos, std::string &out,
                       size_t &end) {
  out.clear();
  if (pos >= text.size() || text[pos] != '"') return false;
  ++pos;
  while (pos < text.size()) {
    const char c = text[pos];
    if (c == '"') {
      end = pos + 1;
      return true;
    }
    if (static_cast<unsigned char>(c) < 0x20) return false;
    if (c != '\\') {
      out.push_back(c);
      ++pos;
      continue;
    }
    if (pos + 1 >= text.size()) return false;
    const char esc = text[pos + 1];
    pos += 2;
    switch (esc) {
      case '"': out.push_back('"'); break;
      case '\\': out.push_back('\\'); break;
      case '/': out.push_back('/'); break;
      case 'b': out.push_back('\b'); break;
      case 'f': out.push_back('\f'); break;
      case 'n': out.push_back('\n'); break;
      case 'r': out.push_back('\r'); break;
      case 't': out.push_back('\t'); break;
      case 'u': {
        uint32_t cp = 0;
        if (!parse_hex4(text, pos, cp)) return false;
        pos += 4;
        /* UTF-16 代理对 */
        if (cp >= 0xD800 && cp <= 0xDBFF && pos + 6 <= text.size() &&
            text[pos] == '\\' && text[pos + 1] == 'u') {
          uint32_t low = 0;
          if (parse_hex4(text, pos + 2, low) && low >= 0xDC00 && low <= 0xDFFF) {
            cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
            pos += 6;
          }
        }
        append_codepoint_utf8(out, cp);
        break;
      }
      default:
        return false;
    }
  }
  return false;
}

/* 查找顶层 key 对应的值起始位置（跳过冒号后的空白）。 */
bool json_find_value(std::string_view json, std::string_view key, size_t &pos) {
  size_t i = 0;
  while (i < json.size()) {
    if (json[i] != '"') {
      ++i;
      continue;
    }
    std::string token;
    size_t after = 0;
    if (!parse_json_string(json, i, token, after)) return false;
    size_t colon = after;
    while (colon < json.size() && is_space(json[colon])) ++colon;
    if (colon < json.size() && json[colon] == ':') {
      if (token == key) {
        size_t value = colon + 1;
        while (value < json.size() && is_space(json[value])) ++value;
        pos = value;
        return true;
      }
      i = colon + 1;
    } else {
      i = after;
    }
  }
  return false;
}

}  // namespace

bool parse_request_line(std::string_view line, RequestLine &out) {
  out = RequestLine{};

  size_t pos = 0;
  auto next_token = [&](std::string_view &token) {
    while (pos < line.size() && is_space(line[pos])) ++pos;
    const size_t begin = pos;
    while (pos < line.size() && !is_space(line[pos])) ++pos;
    token = line.substr(begin, pos - begin);
    return !token.empty();
  };

  std::string_view method;
  std::string_view target;
  std::string_view version;
  if (!next_token(method) || !next_token(target)) return false;
  (void)next_token(version);  // HTTP/1.0 / HTTP/1.1；缺省也接受

  if (iequals_ascii(method, "GET")) {
    out.method = HttpMethod::Get;
  } else if (iequals_ascii(method, "POST")) {
    out.method = HttpMethod::Post;
  } else if (iequals_ascii(method, "HEAD")) {
    out.method = HttpMethod::Head;
  } else if (iequals_ascii(method, "DELETE")) {
    out.method = HttpMethod::Delete;
  } else {
    out.method = HttpMethod::Other;
  }

  /* 代理/部分客户端会发绝对 URI：http://host:port/path?query */
  if (starts_with_ci(target, "http://")) {
    const size_t slash = target.find('/', 7);
    target = (slash == std::string_view::npos) ? std::string_view("/")
                                               : target.substr(slash);
  } else if (starts_with_ci(target, "https://")) {
    const size_t slash = target.find('/', 8);
    target = (slash == std::string_view::npos) ? std::string_view("/")
                                               : target.substr(slash);
  }

  if (target.empty() || target.front() != '/') return false;

  const size_t query = target.find('?');
  if (query == std::string_view::npos) {
    out.path.assign(target);
  } else {
    out.path.assign(target.substr(0, query));
    out.query.assign(target.substr(query + 1));
  }
  if (out.path.empty()) out.path = "/";
  return true;
}

bool parse_header_line(std::string_view line, std::string_view &name,
                       std::string_view &value) {
  const size_t colon = line.find(':');
  if (colon == std::string_view::npos || colon == 0) return false;
  name = trim_ascii(line.substr(0, colon));
  value = trim_ascii(line.substr(colon + 1));
  return !name.empty();
}

bool iequals_ascii(std::string_view a, std::string_view b) {
  if (a.size() != b.size()) return false;
  for (size_t i = 0; i < a.size(); ++i) {
    if (lower_ascii(a[i]) != lower_ascii(b[i])) return false;
  }
  return true;
}

bool multipart_boundary(std::string_view content_type, std::string &boundary) {
  boundary.clear();
  const auto parts = split_semicolon(content_type);
  if (parts.empty() || !iequals_ascii(trim_ascii(parts[0]), "multipart/form-data")) {
    return false;
  }
  for (size_t i = 1; i < parts.size(); ++i) {
    const std::string_view part = trim_ascii(parts[i]);
    const size_t eq = part.find('=');
    if (eq == std::string_view::npos) continue;
    if (!iequals_ascii(trim_ascii(part.substr(0, eq)), "boundary")) continue;
    const std::string value = unquote(part.substr(eq + 1));
    if (value.empty() || value.size() > 200) return false;
    boundary = value;
    return true;
  }
  return false;
}

bool content_disposition_filename(std::string_view value, std::string &filename) {
  filename.clear();
  const auto parts = split_semicolon(value);
  bool have_extended = false;
  std::string extended;
  std::string plain;

  for (size_t i = 1; i < parts.size(); ++i) {
    const std::string_view part = trim_ascii(parts[i]);
    const size_t eq = part.find('=');
    if (eq == std::string_view::npos) continue;
    const std::string_view key = trim_ascii(part.substr(0, eq));
    const std::string_view raw_value = trim_ascii(part.substr(eq + 1));

    if (iequals_ascii(key, "filename*")) {
      /* RFC 5987: UTF-8''%E4%B8%AD.txt */
      const std::string decoded = unquote(raw_value);
      const size_t first = decoded.find('\'');
      const size_t second =
          first == std::string::npos ? std::string::npos : decoded.find('\'', first + 1);
      if (second != std::string::npos) {
        extended = url_decode(std::string_view(decoded).substr(second + 1));
        have_extended = true;
      }
    } else if (iequals_ascii(key, "filename")) {
      plain = unquote(raw_value);
    }
  }

  if (have_extended) {
    filename = extended;
  } else {
    filename = plain;
  }
  return !filename.empty();
}

std::string sanitize_upload_filename(std::string_view raw) {
  /* 浏览器可能传 C:\fakepath\book.txt 或 ../../book.txt：只保留最后一段。 */
  const size_t slash = raw.find_last_of("/\\");
  if (slash != std::string_view::npos) raw = raw.substr(slash + 1);

  std::string out;
  out.reserve(raw.size());
  for (char c : raw) {
    const unsigned char u = static_cast<unsigned char>(c);
    if (u < 0x20 || u == 0x7F) continue;
    switch (c) {
      case '<':
      case '>':
      case ':':
      case '"':
      case '/':
      case '\\':
      case '|':
      case '?':
      case '*':
        out.push_back('_');
        break;
      default:
        out.push_back(c);
        break;
    }
  }

  auto trim_edges = [](std::string &text) {
    size_t begin = 0;
    size_t end = text.size();
    while (begin < end && (text[begin] == ' ' || text[begin] == '.')) ++begin;
    while (end > begin && (text[end - 1] == ' ' || text[end - 1] == '.')) --end;
    if (begin != 0 || end != text.size()) text = text.substr(begin, end - begin);
  };

  trim_edges(out);

  if (out.size() > kMaxUploadNameBytes) {
    size_t cut = kMaxUploadNameBytes;
    /* 不要把 UTF-8 多字节字符切成两半：如果落点是续字节，退到首字节。 */
    while (cut > 0 && (static_cast<unsigned char>(out[cut]) & 0xC0) == 0x80) --cut;
    out.resize(cut);
    trim_edges(out);
  }

  if (out.empty()) out = "upload";
  return out;
}

bool upload_extension_allowed(std::string_view filename) {
  const size_t dot = filename.find_last_of('.');
  if (dot == std::string_view::npos || dot == 0) return false;
  const std::string_view ext = filename.substr(dot);
  return iequals_ascii(ext, ".txt") || iequals_ascii(ext, ".bmp") ||
         iequals_ascii(ext, ".jpg") || iequals_ascii(ext, ".jpeg") ||
         iequals_ascii(ext, ".epub");
}

std::string append_name_suffix(std::string_view filename, unsigned n) {
  const std::string suffix = " (" + std::to_string(n) + ")";
  const size_t dot = filename.find_last_of('.');
  std::string out;
  if (dot == std::string_view::npos || dot == 0) {
    out.assign(filename);
    out += suffix;
    return out;
  }
  out.reserve(filename.size() + suffix.size());
  out.append(filename.substr(0, dot));
  out += suffix;
  out.append(filename.substr(dot));
  return out;
}

std::string url_decode(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (size_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    if (c == '+') {
      out.push_back(' ');
      continue;
    }
    if (c == '%' && i + 2 < text.size()) {
      const int hi = hex_value(text[i + 1]);
      const int lo = hex_value(text[i + 2]);
      if (hi >= 0 && lo >= 0) {
        out.push_back(static_cast<char>((hi << 4) | lo));
        i += 2;
        continue;
      }
    }
    out.push_back(c);
  }
  return out;
}

std::string url_decode_path(std::string_view text) {
  std::string out;
  out.reserve(text.size());
  for (size_t i = 0; i < text.size(); ++i) {
    const char c = text[i];
    if (c == '%' && i + 2 < text.size()) {
      const int hi = hex_value(text[i + 1]);
      const int lo = hex_value(text[i + 2]);
      if (hi >= 0 && lo >= 0) {
        out.push_back(static_cast<char>((hi << 4) | lo));
        i += 2;
        continue;
      }
    }
    out.push_back(c);
  }
  return out;
}

bool query_param(std::string_view query, std::string_view key, std::string &value) {
  size_t pos = 0;
  while (pos <= query.size()) {
    const size_t amp = query.find('&', pos);
    const std::string_view part =
        (amp == std::string_view::npos) ? query.substr(pos)
                                        : query.substr(pos, amp - pos);
    const size_t eq = part.find('=');
    const std::string_view name = (eq == std::string_view::npos) ? part
                                                                 : part.substr(0, eq);
    if (name == key) {
      value = (eq == std::string_view::npos)
                  ? std::string()
                  : url_decode(part.substr(eq + 1));
      return true;
    }
    if (amp == std::string_view::npos) break;
    pos = amp + 1;
  }
  return false;
}

bool query_param_path(std::string_view query, std::string_view key,
                      std::string &value) {
  size_t pos = 0;
  while (pos <= query.size()) {
    const size_t amp = query.find('&', pos);
    const std::string_view part =
        (amp == std::string_view::npos) ? query.substr(pos)
                                        : query.substr(pos, amp - pos);
    const size_t eq = part.find('=');
    const std::string_view name = (eq == std::string_view::npos) ? part
                                                                 : part.substr(0, eq);
    if (name == key) {
      value = (eq == std::string_view::npos)
                  ? std::string()
                  : url_decode_path(part.substr(eq + 1));
      return true;
    }
    if (amp == std::string_view::npos) break;
    pos = amp + 1;
  }
  return false;
}

bool normalize_virtual_path(std::string_view input, std::string &out) {
  out.clear();
  if (input.empty() || input.front() != '/') return false;

  std::vector<std::string_view> segments;
  size_t pos = 1;
  while (pos <= input.size()) {
    const size_t slash = input.find('/', pos);
    const size_t end = (slash == std::string_view::npos) ? input.size() : slash;
    const std::string_view segment = input.substr(pos, end - pos);

    if (segment.empty()) {
      /* 唯一允许的空段是末尾的 '/'（"/"、"/a/"）。 */
      if (end < input.size()) return false;
    } else {
      if (segment == "." || segment == "..") return false;
      if (segment.size() > 255) return false;
      for (char c : segment) {
        const unsigned char u = static_cast<unsigned char>(c);
        /* 控制字符（含 NUL）、反斜杠、FatFS 非法字符 */
        if (u < 0x20 || u == 0x7F || c == '\\' || c == ':' || c == '*' ||
            c == '?' || c == '"' || c == '<' || c == '>' || c == '|') {
          return false;
        }
      }
      segments.push_back(segment);
    }

    if (slash == std::string_view::npos) break;
    pos = slash + 1;
  }

  /* 兼容 "/sdcard/..." 形式的调用：首段恰好是挂载点名称时剥掉。 */
  if (!segments.empty() && segments.front() == "sdcard") {
    segments.erase(segments.begin());
  }

  for (const std::string_view segment : segments) {
    out.push_back('/');
    out.append(segment);
  }
  if (out.empty()) out = "/";
  return true;
}

std::string vfs_path_from_virtual(std::string_view normalized) {
  std::string out = "/sdcard";
  if (normalized != "/" && !normalized.empty()) out.append(normalized);
  return out;
}

std::string virtual_parent_path(std::string_view normalized) {
  if (normalized == "/" || normalized.empty()) return "/";
  const size_t slash = normalized.find_last_of('/');
  if (slash == 0 || slash == std::string_view::npos) return "/";
  return std::string(normalized.substr(0, slash));
}

bool is_text_filename(std::string_view filename) {
  const size_t dot = filename.find_last_of('.');
  if (dot == std::string_view::npos || dot == 0) return false;
  return iequals_ascii(filename.substr(dot), ".txt");
}

std::string json_escape(std::string_view text) {
  std::string out;
  out.reserve(text.size() + 8);
  static const char kHex[] = "0123456789abcdef";
  for (char c : text) {
    switch (c) {
      case '"': out += "\\\""; break;
      case '\\': out += "\\\\"; break;
      case '\n': out += "\\n"; break;
      case '\r': out += "\\r"; break;
      case '\t': out += "\\t"; break;
      default:
        if (static_cast<unsigned char>(c) < 0x20) {
          out += "\\u00";
          out.push_back(kHex[(c >> 4) & 0x0F]);
          out.push_back(kHex[c & 0x0F]);
        } else {
          out.push_back(c);
        }
        break;
    }
  }
  return out;
}

bool json_get_string(std::string_view json, std::string_view key,
                     std::string &out) {
  size_t pos = 0;
  if (!json_find_value(json, key, pos)) return false;
  size_t end = 0;
  return parse_json_string(json, pos, out, end);
}

bool json_get_bool(std::string_view json, std::string_view key, bool &out) {
  size_t pos = 0;
  if (!json_find_value(json, key, pos)) return false;
  const std::string_view rest = json.substr(pos);
  if (rest.size() >= 4 && rest.substr(0, 4) == "true") {
    out = true;
    return true;
  }
  if (rest.size() >= 5 && rest.substr(0, 5) == "false") {
    out = false;
    return true;
  }
  return false;
}

std::string percent_encode(std::string_view text) {
  static const char kHex[] = "0123456789ABCDEF";
  std::string out;
  out.reserve(text.size() + text.size() / 2 + 4);
  for (char c : text) {
    const unsigned char u = static_cast<unsigned char>(c);
    const bool unreserved =
        (u >= 'A' && u <= 'Z') || (u >= 'a' && u <= 'z') ||
        (u >= '0' && u <= '9') || u == '-' || u == '_' || u == '.' || u == '~';
    if (unreserved) {
      out.push_back(c);
    } else {
      out.push_back('%');
      out.push_back(kHex[u >> 4]);
      out.push_back(kHex[u & 0x0F]);
    }
  }
  return out;
}

bool natural_less(std::string_view a, std::string_view b) {
  size_t i = 0;
  size_t j = 0;
  while (i < a.size() && j < b.size()) {
    if (is_digit(a[i]) && is_digit(b[j])) {
      size_t ia = i;
      size_t jb = j;
      while (ia < a.size() && is_digit(a[ia])) ++ia;
      while (jb < b.size() && is_digit(b[jb])) ++jb;

      size_t sa = i;
      size_t sb = j;
      while (sa + 1 < ia && a[sa] == '0') ++sa;
      while (sb + 1 < jb && b[sb] == '0') ++sb;

      const size_t la = ia - sa;
      const size_t lb = jb - sb;
      if (la != lb) return la < lb;
      const int cmp = a.substr(sa, la).compare(b.substr(sb, lb));
      if (cmp != 0) return cmp < 0;
      /* 数值相同：原始写法更短的在前（"1" < "01"）。 */
      if (ia - i != jb - j) return (ia - i) < (jb - j);
      i = ia;
      j = jb;
      continue;
    }

    const char ca = lower_char(a[i]);
    const char cb = lower_char(b[j]);
    if (ca != cb) {
      return static_cast<unsigned char>(ca) < static_cast<unsigned char>(cb);
    }
    ++i;
    ++j;
  }
  return i == a.size() && j != b.size();
}

void sort_list_entries(std::vector<ListEntry> &entries) {
  std::stable_sort(entries.begin(), entries.end(),
                   [](const ListEntry &a, const ListEntry &b) {
                     if (a.is_dir != b.is_dir) return a.is_dir;
                     return natural_less(a.name, b.name);
                   });
}

std::string build_list_json(std::string_view path,
                            const std::vector<ListEntry> &entries) {
  std::string out = "{\"path\":\"";
  out += json_escape(path);
  out += "\",\"entries\":[";
  for (size_t i = 0; i < entries.size(); ++i) {
    if (i != 0) out.push_back(',');
    out += "{\"name\":\"";
    out += json_escape(entries[i].name);
    out += "\",\"size\":";
    out += std::to_string(static_cast<unsigned long long>(entries[i].size));
    out += ",\"isDir\":";
    out += entries[i].is_dir ? "true" : "false";
    out += ",\"isText\":";
    out += entries[i].is_text ? "true" : "false";
    out += "}";
  }
  out += "]}";
  return out;
}

BoundaryScanner::BoundaryScanner(std::string delimiter)
    : delim_(std::move(delimiter)) {
  fail_.assign(delim_.size(), 0);
  if (delim_.empty()) {
    found_ = true;
    return;
  }
  size_t k = 0;
  for (size_t i = 1; i < delim_.size(); ++i) {
    while (k > 0 && delim_[i] != delim_[k]) k = fail_[k - 1];
    if (delim_[i] == delim_[k]) ++k;
    fail_[i] = k;
  }
}

size_t BoundaryScanner::feed(const uint8_t *data, size_t len, EmitFn emit,
                             void *user) {
  if (found_ || delim_.empty()) return 0;

  /* 关键：没有挂起前缀时要整段吐出，不能逐字节 emit。
   * 逐字节版本会让调用方对每个字节做一次 FatFS f_write：6.8 MB 的上传变成
   * 666 万次写入调用、82 秒（实测 80 KB/s），而网络侧只等了 360 ms。 */
  const uint8_t first = static_cast<uint8_t>(delim_[0]);
  size_t i = 0;

  while (i < len) {
    const uint8_t c = data[i];

    if (matched_ == 0) {
      /* 没有待确认的前缀：跳过下一个可能的分隔符首字节之前的所有内容，
       * 一次性交给 emit。 */
      const void *hit =
          std::memchr(data + i, first, static_cast<size_t>(len - i));
      if (hit == nullptr) {
        emit(user, data + i, len - i);
        return len;
      }
      const size_t at = static_cast<size_t>(static_cast<const uint8_t *>(hit) - data);
      if (at > i) {
        emit(user, data + i, at - i);
        i = at;
      }
      ++matched_;  /* 首字节已确认匹配 */
      ++i;
      if (matched_ == delim_.size()) {
        found_ = true;
        return i;
      }
      continue;
    }

    /* 有挂起前缀（delim_[0..matched_-1]）：逐字节推进匹配。 */
    if (c == static_cast<uint8_t>(delim_[matched_])) {
      ++matched_;
      ++i;
      if (matched_ == delim_.size()) {
        found_ = true;
        return i;
      }
      continue;
    }

    /* 失配：把扣住的、不再可能属于分隔符的部分吐出，再用同一个字节
     * 按回退后的状态重新判断（i 不前进）。 */
    const size_t k = fail_[matched_ - 1];
    emit(user, reinterpret_cast<const uint8_t *>(delim_.data()), matched_ - k);
    matched_ = k;
  }
  return len;
}

void BoundaryScanner::flush(EmitFn emit, void *user) {
  if (found_ || matched_ == 0) return;
  emit(user, reinterpret_cast<const uint8_t *>(delim_.data()), matched_);
  matched_ = 0;
}

}  // namespace reader::wifi
