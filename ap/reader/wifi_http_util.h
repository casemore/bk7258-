// READER WiFi 传书 —— HTTP / multipart 纯函数
//
// 这里只放不依赖 SDK 的解析逻辑，便于在宿主机上单测：
//   * 请求行 / 头部
//   * multipart boundary 与 Content-Disposition filename
//   * 上传文件名清洗、扩展名白名单、重名后缀
//   * 流式 boundary 扫描器（把文件内容从 multipart 包里切出来）
//   * SD 虚拟路径校验、URL 解码、JSON 读取/组装、目录项排序

#pragma once

#include <cstddef>
#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

namespace reader::wifi {

enum class HttpMethod { Get, Post, Head, Delete, Other };

struct RequestLine {
  HttpMethod method = HttpMethod::Other;
  std::string path;
  std::string query;
};

/** 解析 "GET /api/list?x=1 HTTP/1.1"。允许多个空格和绝对 URI。 */
bool parse_request_line(std::string_view line, RequestLine &out);

/** 解析 "Name: value"（不含行尾 CRLF）；name/value 会去掉首尾空白。 */
bool parse_header_line(std::string_view line, std::string_view &name,
                       std::string_view &value);

/** 大小写不敏感的 ASCII 比较。 */
bool iequals_ascii(std::string_view a, std::string_view b);

/** 从 Content-Type 中取 multipart boundary（支持带引号）。 */
bool multipart_boundary(std::string_view content_type, std::string &boundary);

/** 从 Content-Disposition 头值中取 filename / filename*。 */
bool content_disposition_filename(std::string_view value, std::string &filename);

/**
 * 清洗上传文件名（输入是 UTF-8）：
 *   * 去掉路径（C:\fakepath\a.txt、../../a.txt -> a.txt）
 *   * 去掉控制字符，把 FatFS 非法字符替换为 '_'
 *   * 去掉首尾空格和点
 *   * 按 UTF-8 边界截断到 120 字节
 * 返回空串表示没有可用的文件名。
 */
std::string sanitize_upload_filename(std::string_view raw);

/** 只允许 .txt / .bmp / .jpg / .jpeg / .epub（大小写不敏感）。 */
bool upload_extension_allowed(std::string_view filename);

/** 在扩展名前插入 " (n)"：book.txt -> book (1).txt。 */
std::string append_name_suffix(std::string_view filename, unsigned n);

/** application/x-www-form-urlencoded 风格的解码（%XX 与 '+'）。 */
std::string url_decode(std::string_view text);

/** 路径参数的解码：%XX 解码，但 '+' 保持原样（文件名里可能有 '+'）。 */
std::string url_decode_path(std::string_view text);

/** 从 query 串中取参数；找到返回 true（'+' 按空格处理）。 */
bool query_param(std::string_view query, std::string_view key, std::string &value);

/** 从 query 串中取路径参数；找到返回 true（'+' 原样保留）。 */
bool query_param_path(std::string_view query, std::string_view key, std::string &value);

/** JSON 字符串转义（不含两侧引号）。 */
std::string json_escape(std::string_view text);

/**
 * 校验并规范化 SD 卡虚拟路径。
 *
 * 输入是以 '/' 开头的路径，"/" 表示 SD 根目录。为方便调用方，也接受
 * "/sdcard" / "/sdcard/..." 前缀（首段恰好是 sdcard 时视为挂载点）。
 *
 * 拒绝：空串、非 '/' 开头、反斜杠、NUL、控制字符、空段（"//"）、
 *       "." / ".." 段、单段超过 255 字节、FatFS 非法字符。
 * 成功时 out 是规范化路径：根为 "/"，其余无尾随 '/'。
 */
bool normalize_virtual_path(std::string_view input, std::string &out);

/** 规范化虚拟路径 -> VFS 路径："/" -> "/sdcard"，"/a" -> "/sdcard/a"。 */
std::string vfs_path_from_virtual(std::string_view normalized);

/** 规范化虚拟路径的父目录；根目录的父目录仍是 "/"。 */
std::string virtual_parent_path(std::string_view normalized);

/** 是否是 .txt（大小写不敏感）。 */
bool is_text_filename(std::string_view filename);

/**
 * 从 JSON 对象中取顶层字符串字段（支持 \" \\ \/ \b \f \n \r \t \uXXXX）。
 * 只做本服务需要的简单解析，不是通用 JSON 解析器。
 */
bool json_get_string(std::string_view json, std::string_view key, std::string &out);

/** 从 JSON 对象中取布尔字段。 */
bool json_get_bool(std::string_view json, std::string_view key, bool &out);

/** 百分号编码（RFC 3986 unreserved 之外的字节都编码），用于 Content-Disposition。 */
std::string percent_encode(std::string_view text);

/** 目录列表的一项（name 为 UTF-8）。 */
struct ListEntry {
  std::string name;
  uint64_t size = 0;
  bool is_dir = false;
  bool is_text = false;
};

/** 自然序比较：book2 < book10；大小写不敏感，只对 ASCII 字母折叠。 */
bool natural_less(std::string_view a, std::string_view b);

/** 目录在前，同类型按自然序。 */
void sort_list_entries(std::vector<ListEntry> &entries);

/** 序列化为 {"path":...,"entries":[{name,size,isDir,isText},...]}。 */
std::string build_list_json(std::string_view path,
                            const std::vector<ListEntry> &entries);

/**
 * 流式 boundary 扫描器。
 *
 * 构造时传入分隔符（包含前导 CRLF，例如 "\r\n--BOUNDARY"）。
 * feed() 逐字节匹配，把不属于分隔符的字节通过 emit 回调吐出；
 * 一旦完整匹配到分隔符就停止，并把 found() 置 true。这样调用方
 * 不需要把整个 multipart body 读进内存，也不需要额外拷贝。
 */
class BoundaryScanner {
 public:
  typedef void (*EmitFn)(void *user, const uint8_t *data, size_t len);

  explicit BoundaryScanner(std::string delimiter);

  /**
   * @return 消耗的字节数（找到分隔符时可能小于 len）。
   */
  size_t feed(const uint8_t *data, size_t len, EmitFn emit, void *user);

  /** 输入结束时调用：把仍未确认的挂起字节吐出来。找到分隔符后无意义。 */
  void flush(EmitFn emit, void *user);

  bool found() const { return found_; }
  bool empty() const { return delim_.empty(); }

 private:
  std::string delim_;
  std::vector<size_t> fail_;  // KMP 失败函数
  size_t matched_ = 0;
  bool found_ = false;
};

}  // namespace reader::wifi
