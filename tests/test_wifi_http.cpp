// Host unit tests for reader::wifi HTTP / multipart helpers.
//
// 这些代码同时被固件和宿主机测试编译，覆盖：
//   * 请求行 / 头部解析
//   * multipart boundary、Content-Disposition filename
//   * 上传文件名清洗 / 扩展名白名单 / 重名后缀
//   * 流式 boundary 扫描器（跨块、假前缀、flush）

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <string>
#include <string_view>
#include <vector>

#include "wifi_http_util.h"

using namespace reader::wifi;

namespace {

std::string scan_all(BoundaryScanner &scanner, std::string_view input,
                     size_t chunk) {
  std::string emitted;
  const auto emit = [](void *user, const uint8_t *data, size_t len) {
    static_cast<std::string *>(user)->append(
        reinterpret_cast<const char *>(data), len);
  };

  for (size_t pos = 0; pos < input.size(); pos += chunk) {
    const size_t n = std::min(chunk, input.size() - pos);
    const size_t used = scanner.feed(
        reinterpret_cast<const uint8_t *>(input.data() + pos), n, emit, &emitted);
    if (scanner.found()) {
      /* 找到分隔符时 used 可能小于 n；把剩余部分留在调用方。
       * 本测试只关心 boundary 之前的文件内容。 */
      (void)used;
      scanner.flush(emit, &emitted);
      return emitted;
    }
  }
  scanner.flush(emit, &emitted);
  return emitted;
}

void test_request_line() {
  RequestLine line;
  assert(parse_request_line("GET /api/list?path=%2Fsdcard HTTP/1.1", line));
  assert(line.method == HttpMethod::Get);
  assert(line.path == "/api/list");
  assert(line.query == "path=%2Fsdcard");

  assert(parse_request_line("POST /api/upload  HTTP/1.1", line));
  assert(line.method == HttpMethod::Post);
  assert(line.path == "/api/upload");
  assert(line.query.empty());

  assert(parse_request_line("HEAD /api/status HTTP/1.1", line));
  assert(line.method == HttpMethod::Head);

  assert(parse_request_line("DELETE /api/delete?path=%2Fa.txt HTTP/1.1", line));
  assert(line.method == HttpMethod::Delete);
  assert(line.path == "/api/delete");
  assert(line.query == "path=%2Fa.txt");

  /* 绝对 URI（代理风格） */
  assert(parse_request_line("GET http://192.168.188.1/api/list?a=1 HTTP/1.1", line));
  assert(line.path == "/api/list");
  assert(line.query == "a=1");

  assert(parse_request_line("GET / HTTP/1.1", line));
  assert(line.path == "/");

  assert(!parse_request_line("", line));
  assert(!parse_request_line("GET", line));
  assert(!parse_request_line("GET api/list HTTP/1.1", line));
}

void test_headers() {
  std::string_view name;
  std::string_view value;
  assert(parse_header_line("Content-Length: 1234", name, value));
  assert(name == "Content-Length");
  assert(value == "1234");

  assert(parse_header_line("Content-Type:  multipart/form-data; boundary=x ", name,
                           value));
  assert(name == "Content-Type");
  assert(value == "multipart/form-data; boundary=x");

  assert(!parse_header_line("no colon here", name, value));
  assert(!parse_header_line(": empty", name, value));

  assert(iequals_ascii("Content-Length", "content-length"));
  assert(!iequals_ascii("Content-Length", "content-lengt"));
}

void test_multipart_boundary() {
  std::string boundary;
  assert(multipart_boundary(
      "multipart/form-data; boundary=----WebKitFormBoundaryAbCd", boundary));
  assert(boundary == "----WebKitFormBoundaryAbCd");

  assert(multipart_boundary(
      "Multipart/Form-Data; charset=utf-8; boundary=\"abcDEF123\"", boundary));
  assert(boundary == "abcDEF123");

  assert(!multipart_boundary("application/json", boundary));
  assert(!multipart_boundary("multipart/form-data", boundary));
  assert(!multipart_boundary("multipart/form-data; boundary=", boundary));
}

void test_disposition_filename() {
  std::string name;
  assert(content_disposition_filename(
      "form-data; name=\"file\"; filename=\"book.txt\"", name));
  assert(name == "book.txt");

  assert(content_disposition_filename(
      "form-data; name=\"file\"; filename=\"C:\\fakepath\\三体.txt\"", name));
  assert(name == "C:\\fakepath\\三体.txt");

  /* RFC 5987：filename* 优先 */
  assert(content_disposition_filename(
      "form-data; name=\"file\"; filename=\"x.txt\"; "
      "filename*=UTF-8''%E4%B8%89%E4%BD%93.txt",
      name));
  assert(name == "三体.txt");

  /* 引号内的分号不能当分隔符 */
  assert(content_disposition_filename(
      "form-data; filename=\"a;b.txt\"", name));
  assert(name == "a;b.txt");

  assert(!content_disposition_filename("form-data; name=\"file\"", name));
}

void test_sanitize_filename() {
  assert(sanitize_upload_filename("book.txt") == "book.txt");
  assert(sanitize_upload_filename("../../etc/passwd.txt") == "passwd.txt");
  assert(sanitize_upload_filename("C:\\fakepath\\book.txt") == "book.txt");
  assert(sanitize_upload_filename("  a<b>c:d\"e|f?g*.txt  ") == "a_b_c_d_e_f_g_.txt");
  assert(sanitize_upload_filename("bad\x01name.txt") == "badname.txt");
  assert(sanitize_upload_filename("...") == "upload");
  assert(sanitize_upload_filename("") == "upload");
  assert(sanitize_upload_filename("三体.txt") == "三体.txt");

  /* 120 字节上限，且不能把 UTF-8 字符切成两半。
   * 118 个 'a' 之后是 "三"(E4 B8 89)，第 120 字节正好落在它的续字节上，
   * 必须整字回退到 118。 */
  std::string long_name(118, 'a');
  long_name += "三体.txt";
  const std::string cut = sanitize_upload_filename(long_name);
  assert(cut.size() == 118);
  assert(cut == std::string(118, 'a'));
}

void test_extension_and_suffix() {
  assert(upload_extension_allowed("book.txt"));
  assert(upload_extension_allowed("BOOK.TXT"));
  assert(upload_extension_allowed("cover.bmp"));
  assert(upload_extension_allowed("cover.BMP"));
  // JPEG 可以直接从文件浏览打开，也允许 WiFi 上传。
  assert(upload_extension_allowed("photo.jpg"));
  assert(upload_extension_allowed("PHOTO.JPEG"));
  assert(!upload_extension_allowed("photo.png"));
  // EPUB 通过 WiFi 上传后由文件浏览打开，缓存建在 SD 上。
  assert(upload_extension_allowed("book.epub"));
  assert(upload_extension_allowed("三体.EPUB"));
  assert(!upload_extension_allowed("book.pdf"));
  assert(!upload_extension_allowed("book.epub.zip"));
  assert(!upload_extension_allowed("book.txt.exe"));
  assert(!upload_extension_allowed("book"));
  assert(!upload_extension_allowed(".txt"));

  assert(append_name_suffix("book.txt", 1) == "book (1).txt");
  assert(append_name_suffix("book.txt", 12) == "book (12).txt");
  assert(append_name_suffix("book", 2) == "book (2)");
  assert(append_name_suffix(".txt", 3) == ".txt (3)");
}

void test_query_and_json() {
  assert(url_decode("a%20b+c%2Fd") == "a b c/d");
  assert(url_decode("100%") == "100%");

  std::string value;
  assert(query_param("a=1&path=%2Fsdcard&b=2", "path", value));
  assert(value == "/sdcard");
  assert(!query_param("a=1&b=2", "path", value));

  assert(json_escape("a\"b\\c\n\t") == "a\\\"b\\\\c\\n\\t");
  assert(json_escape("三体.txt") == "三体.txt");
}

void test_boundary_scanner() {
  const std::string delimiter = "\r\n--BOUND";
  const std::string body = "hello world\r\n--BOUND";

  {
    BoundaryScanner scanner(delimiter);
    assert(scan_all(scanner, body, body.size()) == "hello world");
    assert(scanner.found());
  }

  for (size_t chunk : {1u, 2u, 3u, 5u, 7u}) {
    BoundaryScanner scanner(delimiter);
    assert(scan_all(scanner, body, chunk) == "hello world");
    assert(scanner.found());
  }

  /* 假前缀必须原样吐回 */
  {
    BoundaryScanner scanner(delimiter);
    const std::string input = "ab\r\n--BOUNXcd\r\n--BOUND";
    assert(scan_all(scanner, input, 4) == "ab\r\n--BOUNXcd");
    assert(scanner.found());
  }

  /* 没有分隔符：内容全部吐出，末尾挂起的前缀由 flush 吐出 */
  {
    BoundaryScanner scanner(delimiter);
    const std::string input = "abc\r\n--BO";
    const std::string out = scan_all(scanner, input, 3);
    assert(out == input);
    assert(!scanner.found());
  }

  /* 分隔符前的内容本身就包含 CRLF */
  {
    BoundaryScanner scanner(delimiter);
    const std::string input = "line1\r\nline2\r\n--BOUND";
    assert(scan_all(scanner, input, 2) == "line1\r\nline2");
    assert(scanner.found());
  }

  /* 分隔符正好从块边界开始 */
  {
    BoundaryScanner scanner(delimiter);
    const std::string input = "x\r\n--BOUND";
    assert(scan_all(scanner, input, 1) == "x");
    assert(scanner.found());
  }

  /* 回归：正文必须整段吐出，不能逐字节 emit。
   * 逐字节版本让 6.8 MB 的上传变成 666 万次 FatFS f_write（实测 80 KB/s），
   * 而这里断言的是"64 KB 正文一次 emit 交出去"。 */
  {
    BoundaryScanner scanner(delimiter);
    const std::string blob(64 * 1024, 'a');
    size_t calls = 0;
    size_t bytes = 0;
    const auto count = [](void *user, const uint8_t *, size_t len) {
      size_t *stats = static_cast<size_t *>(user);
      stats[0] += 1;
      stats[1] += len;
    };
    size_t stats[2] = {0, 0};
    scanner.feed(reinterpret_cast<const uint8_t *>(blob.data()), blob.size(), count, stats);
    calls = stats[0];
    bytes = stats[1];
    assert(bytes == blob.size());
    assert(calls == 1);
  }

  /* 大正文 + 结尾分隔符：emit 次数也必须是常数级 */
  {
    BoundaryScanner scanner(delimiter);
    const std::string input = std::string(64 * 1024, 'b') + delimiter;
    size_t stats[2] = {0, 0};
    const auto count = [](void *user, const uint8_t *, size_t len) {
      size_t *s = static_cast<size_t *>(user);
      s[0] += 1;
      s[1] += len;
    };
    const size_t used = scanner.feed(
        reinterpret_cast<const uint8_t *>(input.data()), input.size(), count, stats);
    assert(scanner.found());
    assert(used == input.size());
    assert(stats[1] == 64 * 1024);
    assert(stats[0] <= 2);
  }
}

void test_path_validation() {
  std::string out;

  assert(normalize_virtual_path("/", out) && out == "/");
  assert(normalize_virtual_path("/novel", out) && out == "/novel");
  assert(normalize_virtual_path("/novel/", out) && out == "/novel");
  assert(normalize_virtual_path("/novel/a.txt", out) && out == "/novel/a.txt");

  /* 兼容挂载点前缀 */
  assert(normalize_virtual_path("/sdcard", out) && out == "/");
  assert(normalize_virtual_path("/sdcard/novel", out) && out == "/novel");

  /* 中文路径按字节校验，UTF-8 不能被误伤 */
  assert(normalize_virtual_path("/三体/第一部.txt", out) &&
         out == "/三体/第一部.txt");

  assert(!normalize_virtual_path("", out));
  assert(!normalize_virtual_path("novel", out));
  assert(!normalize_virtual_path("/..", out));
  assert(!normalize_virtual_path("/a/../b", out));
  assert(!normalize_virtual_path("/a/./b", out));
  assert(!normalize_virtual_path("/a//b", out));
  assert(!normalize_virtual_path("/a\\b", out));
  assert(!normalize_virtual_path("/a:b.txt", out));
  assert(!normalize_virtual_path(std::string_view("/a\0b", 4), out));
  assert(!normalize_virtual_path("/a\x01" "b", out));

  std::string too_long(256, 'a');
  assert(!normalize_virtual_path("/" + too_long, out));
  std::string just_fits(255, 'a');
  assert(normalize_virtual_path("/" + just_fits, out));

  assert(vfs_path_from_virtual("/") == "/sdcard");
  assert(vfs_path_from_virtual("/novel") == "/sdcard/novel");
  assert(virtual_parent_path("/") == "/");
  assert(virtual_parent_path("/novel") == "/");
  assert(virtual_parent_path("/novel/a.txt") == "/novel");

  assert(is_text_filename("book.txt"));
  assert(is_text_filename("BOOK.TXT"));
  assert(!is_text_filename("cover.bmp"));
  assert(!is_text_filename("book"));
}

void test_url_decode_path() {
  assert(url_decode_path("%2Fnovel%2Fa%20b.txt") == "/novel/a b.txt");
  assert(url_decode_path("a+b.txt") == "a+b.txt");
  assert(url_decode("a+b.txt") == "a b.txt");
  assert(url_decode_path("%E4%B8%89%E4%BD%93.txt") == "三体.txt");
  assert(url_decode_path("%%2F") == "%/");

  std::string value;
  assert(query_param_path("dir=%2Fnovel%2F%E4%B8%89&x=1", "dir", value));
  assert(value == "/novel/三");
  assert(query_param_path("dir=a+b", "dir", value));
  assert(value == "a+b");
}

void test_json_body() {
  std::string value;

  assert(json_get_string("{\"path\":\"/novel\"}", "path", value));
  assert(value == "/novel");
  assert(json_get_string("{ \"from\" : \"/a.txt\" , \"to\":\"/b.txt\" }", "to",
                         value));
  assert(value == "/b.txt");

  /* 不把值里恰好同名的字符串误当 key */
  assert(json_get_string("{\"x\":\"path\",\"path\":\"/real\"}", "path", value));
  assert(value == "/real");

  /* 转义 */
  assert(json_get_string("{\"path\":\"/a\\\"b\\\\c\"}", "path", value));
  assert(value == "/a\"b\\c");
  assert(json_get_string("{\"path\":\"/\\u4e09\\u4f53.txt\"}", "path", value));
  assert(value == "/三体.txt");

  assert(!json_get_string("{\"path\":\"/novel\"}", "other", value));
  assert(!json_get_string("{\"path\":123}", "path", value));

  bool flag = false;
  assert(json_get_bool("{\"recursive\":true}", "recursive", flag) && flag);
  assert(json_get_bool("{\"recursive\": false }", "recursive", flag) && !flag);
  assert(!json_get_bool("{\"recursive\":1}", "recursive", flag));

  assert(percent_encode("三体 a.txt") ==
         "%E4%B8%89%E4%BD%93%20a.txt");
  assert(percent_encode("book-1.txt") == "book-1.txt");
}

void test_list_entries() {
  assert(natural_less("a2.txt", "a10.txt"));
  assert(natural_less("book.txt", "Book2.txt"));
  assert(natural_less("第2章", "第10章"));
  assert(!natural_less("a10.txt", "a2.txt"));
  assert(!natural_less("a", "a"));
  assert(natural_less("a1", "a01"));

  std::vector<ListEntry> entries = {
      {"b.txt", 10, false, true},
      {"a10.txt", 5, false, true},
      {"a2.txt", 5, false, true},
      {"novel", 0, true, false},
      {"album", 0, true, false},
  };
  sort_list_entries(entries);
  assert(entries[0].name == "album");
  assert(entries[1].name == "novel");
  assert(entries[2].name == "a2.txt");
  assert(entries[3].name == "a10.txt");
  assert(entries[4].name == "b.txt");

  const std::string json = build_list_json("/novel", entries);
  const std::string expected =
      "{\"path\":\"/novel\",\"entries\":["
      "{\"name\":\"album\",\"size\":0,\"isDir\":true,\"isText\":false},"
      "{\"name\":\"novel\",\"size\":0,\"isDir\":true,\"isText\":false},"
      "{\"name\":\"a2.txt\",\"size\":5,\"isDir\":false,\"isText\":true},"
      "{\"name\":\"a10.txt\",\"size\":5,\"isDir\":false,\"isText\":true},"
      "{\"name\":\"b.txt\",\"size\":10,\"isDir\":false,\"isText\":true}]}";
  assert(json == expected);

  std::vector<ListEntry> escaped = {{"a\"b.txt", 1, false, true}};
  assert(build_list_json("/", escaped) ==
         "{\"path\":\"/\",\"entries\":[{\"name\":\"a\\\"b.txt\",\"size\":1,"
         "\"isDir\":false,\"isText\":true}]}");
}

}  // namespace

int main() {
  test_request_line();
  test_headers();
  test_multipart_boundary();
  test_disposition_filename();
  test_sanitize_filename();
  test_extension_and_suffix();
  test_query_and_json();
  test_boundary_scanner();
  test_path_validation();
  test_url_decode_path();
  test_json_body();
  test_list_entries();
  std::printf("test_wifi_http: all checks passed\n");
  return 0;
}
