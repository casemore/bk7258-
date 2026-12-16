// READER WiFi 传书 —— SoftAP + 单连接 HTTP 服务。
//
// 为什么不用 lwIP 自带的 httpd：
//   1. 本 SDK 的 httpd 需要 CONFIG_LWIP_HTTPD，且文件系统走 fsdata/fs.c，
//      要额外生成只读 fsdata，和 FatFS 的读写目录是两套东西；
//   2. 上传需要 multipart + 流式落盘 + 507 空间判断，httpd 的 POST 支持
//      在本版本默认关闭，打开还要额外配置；
//   3. 本项目只需要 4 个路由，自己写一个单连接、固定 16KB 缓冲的服务器
//      更小、更可控，也方便把纯解析逻辑拿去宿主机单测。
//
// 线程模型：
//   * start/stop 由 UI 任务调用；
//   * server_task 只做 accept -> 读请求 -> 写 SD -> 回应，单连接串行；
//   * UI 通过 poll_ui() 拉取状态，只在变化时重绘墨水屏。

#include "wifi_file_service.h"

#include <algorithm>
#include <cerrno>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <vector>

#include "config.h"
#include "filename_codec.h"
#include "pal/pal_dir.h"
#include "pal/pal_file.h"
#include "pal/pal_log.h"
#include "pal/pal_mem.h"
#include "pal/pal_net.h"
#include "pal/pal_rtos.h"
#include "pal/pal_time.h"
#include "pal/pal_wifi.h"
#include "reader_sdcard.h"
#include "wifi_http_util.h"
#include "wifi_web_ui.h"

namespace reader::wifi {
namespace {

constexpr char TAG[] = "wifi.file";

constexpr uint16_t kHttpPort = 80;
constexpr size_t kIoBufferSize = 64 * 1024;     // PSRAM：一次收满 64KB 再落盘，减少 syscall/短读
constexpr size_t kMaxHeaderBytes = 8 * 1024;
constexpr size_t kMaxLineBytes = 1024;
constexpr size_t kMaxUploadBytes = 256u * 1024u * 1024u;
constexpr uint64_t kReserveBytes = 256u * 1024u;
constexpr uint32_t kClientIdleTimeoutMs = 30000;
constexpr uint32_t kClientConnectedGraceMs = 30000;
/* 状态上报粒度：每 512KB 重绘一次墨水屏。128KB 时传 6MB 会触发 52 次
 * 整屏局刷（每次 BUSY 约 550ms），白白占掉半分钟。
 *
 * 光有字节阈值还不够：这块卡写盘慢的时候，512KB 可能不到 1s 就走完了，
 * 于是又变成每秒钟刷一次屏。再加一个最小时间间隔 —— 墨水屏一行进度不值得
 * 几百毫秒的刷新，更不值得和 SDIO/PSRAM 抢带宽。 */
constexpr uint32_t kProgressReportBytes = 512u * 1024u;
constexpr uint32_t kProgressMinIntervalMs = 2000;
constexpr size_t kFileWriteChunk = 32u * 1024u;  // FatFS 单次写入上限
constexpr size_t kMaxJsonBodyBytes = 4u * 1024u;  // mkdir/rename/delete 的 JSON 上限
constexpr size_t kMaxListEntries = 200;           // 单目录列表上限

// ── 共享状态 ─────────────────────────────────────────────────────

reader_mutex_t g_lock = nullptr;

// True from start_service() until the HTTP task has released everything. The
// HTTP task clears it as its last shared-state write, so start_service() can
// wait for a previous session to finish tearing down.
volatile bool g_active = false;
volatile bool g_stop = false;
pal_net_fd_t g_listen = PAL_NET_INVALID_FD;
volatile pal_net_fd_t g_client_fd = PAL_NET_INVALID_FD;

uint8_t *g_io = nullptr;

char g_ssid[33] = {};
char g_password[65] = {};
char g_ip[16] = {};
char g_message[96] = {};

bool g_client_seen = false;
uint32_t g_last_client_ms = 0;

ServiceStatus g_last_ui;
bool g_last_ui_valid = false;

void copy_text(char *dst, size_t cap, const char *src) {
  if (cap == 0) return;
  std::snprintf(dst, cap, "%s", (src != nullptr) ? src : "");
}

/* 状态行只有 96 字节；把长文件名压到 48 字节，且不切断 UTF-8 字符。 */
std::string status_name(const std::string &name) {
  constexpr size_t kMaxBytes = 48;
  if (name.size() <= kMaxBytes) return name;
  size_t cut = kMaxBytes;
  while (cut > 0 && (static_cast<unsigned char>(name[cut]) & 0xC0) == 0x80) --cut;
  return name.substr(0, cut);
}

bool ensure_sync(void) {
  if (g_lock == nullptr) g_lock = reader_mutex_create();
  return g_lock != nullptr;
}

void set_message(const char *fmt, ...) {
  char tmp[sizeof(g_message)];
  va_list args;
  va_start(args, fmt);
  std::vsnprintf(tmp, sizeof(tmp), fmt, args);
  va_end(args);

  if (g_lock == nullptr) {
    copy_text(g_message, sizeof(g_message), tmp);
    return;
  }
  reader_mutex_lock(g_lock);
  copy_text(g_message, sizeof(g_message), tmp);
  reader_mutex_unlock(g_lock);
}

void mark_client_seen(void) {
  if (g_lock == nullptr) return;
  reader_mutex_lock(g_lock);
  g_client_seen = true;
  g_last_client_ms = pal_now_ms();
  reader_mutex_unlock(g_lock);
}

// ── HTTP 请求/响应 ───────────────────────────────────────────────

struct HttpRequest {
  RequestLine line;
  std::string content_type;
  size_t content_length = 0;
  bool has_content_length = false;
  bool chunked = false;
};

struct Response {
  int status = 200;
  const char *reason = "OK";
  const char *type = "application/json";
  std::string body;
};

Response make_error(int status, const char *reason, const char *message) {
  Response response;
  response.status = status;
  response.reason = reason;
  response.body = "{\"status\":\"error\",\"error\":\"";
  response.body += json_escape(message);
  response.body += "\"}";
  return response;
}

void send_response(pal_net_fd_t fd, const Response &response, bool head_only) {
  char header[320];
  const int length = std::snprintf(
      header, sizeof(header),
      "HTTP/1.1 %d %s\r\n"
      "Content-Type: %s\r\n"
      "Content-Length: %u\r\n"
      "Cache-Control: no-store\r\n"
      "Connection: close\r\n"
      "\r\n",
      response.status, response.reason, response.type,
      static_cast<unsigned>(response.body.size()));
  if (length <= 0 || static_cast<size_t>(length) >= sizeof(header)) return;

  if (pal_net_send_all(fd, header, static_cast<size_t>(length)) != READER_OK) return;
  if (!head_only && !response.body.empty()) {
    (void)pal_net_send_all(fd, response.body.data(), response.body.size());
  }
}

// ── 带 Content-Length 限制的读取器 ───────────────────────────────

struct Conn {
  pal_net_fd_t fd = PAL_NET_INVALID_FD;
  uint8_t *buf = nullptr;
  size_t cap = 0;
  size_t pos = 0;
  size_t len = 0;
  size_t body_total = 0;
  size_t body_consumed = 0;
  /* 诊断：把"等网络"和"写 SD"分开计，判断瓶颈在哪一侧。 */
  uint32_t recv_calls = 0;
  uint32_t recv_bytes = 0;
  uint32_t recv_ms = 0;
  /* 空闲超时按"最后一次真正收到字节"计时。以前是把每次 1s 的 socket 超时
   * 累加 1000ms，一旦驱动层的实际超时不是 1s（或中途被信号打断），这个
   * 计数就和墙钟对不上，15s 的判定会提前或延后触发。 */
  uint32_t last_rx_ms = 0;
  /* 接收侧形态统计：区分"对端一直喂小块"（空口/拥塞窗口）和"一阵一阵
   * 地断"（窗口卡住）。见 trace_rx()。 */
  uint32_t recv_ok = 0;
  uint32_t recv_idle = 0;
  uint32_t recv_max = 0;
  uint32_t trace_ms = 0;
  uint32_t trace_bytes = 0;

  size_t buffered() const { return len - pos; }
  size_t body_unread() const { return body_total - body_consumed; }

  bool fill(void) {
    size_t have = buffered();
    if (body_unread() <= have) return false;

    if (pos != 0) {
      if (have != 0) std::memmove(buf, buf + pos, have);
      len = have;
      pos = 0;
    }

    size_t want = cap - len;
    const size_t available = body_unread() - have;
    if (want > available) want = available;
    if (want == 0) return false;

    for (;;) {
      if (g_stop) return false;
      const uint32_t t0 = pal_now_ms();
      const int n = pal_net_recv(fd, buf + len, want);
      const uint32_t now = pal_now_ms();
      recv_ms += now - t0;
      ++recv_calls;
      if (n > 0) {
        len += static_cast<size_t>(n);
        recv_bytes += static_cast<uint32_t>(n);
        last_rx_ms = now;
        ++recv_ok;
        if (static_cast<uint32_t>(n) > recv_max) {
          recv_max = static_cast<uint32_t>(n);
        }
        return true;
      }
      if (n == 0) return false;  // 对端关闭
      ++recv_idle;
      if (static_cast<uint32_t>(now - last_rx_ms) >= kClientIdleTimeoutMs) {
        return false;
      }
    }
  }

  const uint8_t *peek(size_t &count) {
    if (pos == len && !fill()) {
      count = 0;
      return nullptr;
    }
    count = len - pos;
    return buf + pos;
  }

  bool consume(size_t count) {
    if (count > len - pos) return false;
    pos += count;
    body_consumed += count;
    return true;
  }
};

/* 每 2 秒打一条接收侧形态摘要。判读方法：
 *
 *   * 每次 recv 只拿到几 KB、且 idle（1s 超时）计数为 0
 *     → 对端一直小步喂数据，典型的空口丢包把拥塞窗口压在 3~4 个 MSS；
 *   * 大块数据之间夹着大量 idle
 *     → 是我们这边的接收窗口没开（内存不足丢包 / 收包路径被卡住），
 *       配合第二行的 lwip err / heap 读数确认。
 *
 * 写盘侧的数字在 upload / upload aborted 那两条汇总里，两边一对比就知道
 * 瓶颈在空口还是在 SD。 */
void trace_rx(Conn &conn) {
  const uint32_t now = pal_now_ms();
  if (conn.trace_ms == 0) {
    conn.trace_ms = now;
    conn.trace_bytes = conn.recv_bytes;
    return;
  }
  const uint32_t span = now - conn.trace_ms;
  if (span < 2000) return;

  const uint32_t delta = conn.recv_bytes - conn.trace_bytes;
  conn.trace_ms = now;
  conn.trace_bytes = conn.recv_bytes;

  pal_net_diag_t diag;
  pal_net_get_diag(&diag);
  const uint32_t avg = (conn.recv_ok != 0) ? (conn.recv_bytes / conn.recv_ok) : 0;
  PAL_LOGI(TAG,
           "rx %u B / %u ms = %u KB/s | reads %u ok (avg %u, max %u) / %u idle",
           static_cast<unsigned>(delta), static_cast<unsigned>(span),
           static_cast<unsigned>(delta * 1000ull / (span != 0 ? span : 1) / 1024ull),
           static_cast<unsigned>(conn.recv_ok), static_cast<unsigned>(avg),
           static_cast<unsigned>(conn.recv_max),
           static_cast<unsigned>(conn.recv_idle));
  /* 第二行专看 lwIP 记账：err 停在原地才算真的不丢包了；
   * used 逼近 MEM_SIZE 或 rx_used 逼近 MAX_RX → 预算不够；
   * heap/psram 逼近 0 → 是真的堆耗尽（而不是记账上限）。 */
  PAL_LOGI(TAG,
           "lwip used %u/%u (rx %u/%u tx %u) | err %u (rx %u tx %u) | heap %uK psram %uK",
           static_cast<unsigned>(diag.used), 150000u,
           static_cast<unsigned>(diag.rx_used), 120000u,
           static_cast<unsigned>(diag.tx_used),
           static_cast<unsigned>(diag.mem_err), static_cast<unsigned>(diag.rx_err),
           static_cast<unsigned>(diag.tx_err),
           static_cast<unsigned>(diag.heap_free / 1024u),
           static_cast<unsigned>(diag.psram_free / 1024u));
}

bool read_line(Conn &conn, std::string &line, size_t max_len) {
  line.clear();
  for (;;) {
    size_t available = 0;
    const uint8_t *data = conn.peek(available);
    if (data == nullptr) return false;

    size_t used = 0;
    for (; used < available; ++used) {
      const char c = static_cast<char>(data[used]);
      if (c == '\n') {
        if (!conn.consume(used + 1)) return false;
        if (!line.empty() && line.back() == '\r') line.pop_back();
        return true;
      }
      line.push_back(c);
      if (line.size() > max_len) return false;
    }
    if (!conn.consume(used)) return false;
  }
}

bool read_exact(Conn &conn, uint8_t *dst, size_t count) {
  size_t done = 0;
  while (done < count) {
    size_t available = 0;
    const uint8_t *data = conn.peek(available);
    if (data == nullptr) return false;
    const size_t take = std::min(count - done, available);
    std::memcpy(dst + done, data, take);
    if (!conn.consume(take)) return false;
    done += take;
  }
  return true;
}

// ── 请求头 ───────────────────────────────────────────────────────

bool read_head(pal_net_fd_t fd, uint8_t *buf, size_t cap, size_t &total,
               size_t &head_end) {
  total = 0;
  head_end = 0;
  const size_t limit = std::min(cap, kMaxHeaderBytes);
  const uint32_t start_ms = pal_now_ms();

  while (total < limit) {
    if (g_stop) return false;
    const int n = pal_net_recv(fd, buf + total, limit - total);
    if (n > 0) {
      const size_t old_total = total;
      total += static_cast<size_t>(n);
      const size_t from = (old_total > 3) ? (old_total - 3) : 0;
      for (size_t i = from; i + 3 < total; ++i) {
        if (buf[i] == '\r' && buf[i + 1] == '\n' && buf[i + 2] == '\r' &&
            buf[i + 3] == '\n') {
          head_end = i + 4;
          return true;
        }
      }
    } else if (n == 0) {
      return false;
    } else if (static_cast<uint32_t>(pal_now_ms() - start_ms) >=
               kClientIdleTimeoutMs) {
      return false;
    }
  }
  return false;
}

bool parse_head(const uint8_t *buf, size_t head_end, HttpRequest &request) {
  const size_t content_len = head_end >= 4 ? head_end - 4 : 0;
  const std::string_view head(reinterpret_cast<const char *>(buf), content_len);

  const size_t first_eol = head.find("\r\n");
  if (first_eol == std::string_view::npos) return false;
  if (!parse_request_line(head.substr(0, first_eol), request.line)) return false;

  size_t pos = first_eol + 2;
  while (pos < head.size()) {
    const size_t eol = head.find("\r\n", pos);
    const std::string_view line =
        (eol == std::string_view::npos) ? head.substr(pos)
                                        : head.substr(pos, eol - pos);
    pos = (eol == std::string_view::npos) ? head.size() : eol + 2;
    if (line.empty()) continue;

    std::string_view name;
    std::string_view value;
    if (!parse_header_line(line, name, value)) continue;

    if (iequals_ascii(name, "content-length")) {
      std::string text(value);
      char *end = nullptr;
      errno = 0;
      const unsigned long long parsed = std::strtoull(text.c_str(), &end, 10);
      if (end == text.c_str() || *end != '\0' || errno != 0) return false;
      if (parsed > static_cast<unsigned long long>(SIZE_MAX)) return false;
      request.content_length = static_cast<size_t>(parsed);
      request.has_content_length = true;
    } else if (iequals_ascii(name, "content-type")) {
      request.content_type.assign(value);
    } else if (iequals_ascii(name, "transfer-encoding")) {
      request.chunked = true;
    }
  }
  return true;
}

// ── GET 路由 ─────────────────────────────────────────────────────

std::string build_status_json(void) {
  ServiceStatus status;
  service_status(&status);

  const uint64_t free_bytes = reader_sdcard_free_bytes();
  const uint64_t total_bytes = reader_sdcard_capacity_bytes();

  std::string out = "{\"ssid\":\"";
  out += json_escape(status.ssid);
  out += "\",\"ip\":\"";
  out += json_escape(status.ip);
  out += "\",\"free\":";
  out += std::to_string(static_cast<unsigned long long>(free_bytes));
  out += ",\"total\":";
  out += std::to_string(static_cast<unsigned long long>(total_bytes));
  out += ",\"connected\":";
  out += status.client_connected ? "true" : "false";
  out += ",\"message\":\"";
  out += json_escape(status.message);
  out += "\"}";
  return out;
}

// ── 路径 / 目录辅助 ─────────────────────────────────────────────

/* HTTP 侧是 UTF-8，FatFS 侧是 GBK（FF_CODE_PAGE=936）。 */
std::string to_vfs_path(const std::string &virtual_path) {
  return text::utf8_to_gbk(vfs_path_from_virtual(virtual_path));
}

bool stat_vfs(const std::string &path, bool &is_dir, uint64_t &size) {
  /* 挂载点本身必须特殊处理：bk_vfs_stat("/sdcard") 在 Beken VFS 里走
   * bk_sub_path() 把挂载点剥成空子路径，再交给 FatFS 的 f_stat("")，
   * 一定失败（而 opendir("/sdcard") 是好的，文件浏览界面就是靠它列目录）。
   * 所以根目录不能 stat，直接当作存在的目录。 */
  if (path == SD_MOUNT_POINT) {
    is_dir = true;
    size = 0;
    return true;
  }

  pal_stat_t info;
  if (pal_file_stat(path.c_str(), &info) != READER_OK) return false;
  is_dir = info.is_dir;
  size = info.size;
  return true;
}

bool is_dot_entry(const char *name) {
  return name == nullptr || name[0] == '\0' || std::strcmp(name, ".") == 0 ||
         std::strcmp(name, "..") == 0;
}

bool dir_has_entries(const std::string &path) {
  pal_dir_t *dir = pal_dir_open(path.c_str());
  if (dir == nullptr) return true;  // 打不开时按非空处理，避免误删
  pal_dir_entry_t entry;
  bool found = false;
  while (pal_dir_read(dir, &entry)) {
    if (!is_dot_entry(entry.name)) {
      found = true;
      break;
    }
  }
  pal_dir_close(dir);
  return found;
}

/* 迭代式后序遍历删除目录树；栈在堆上，避免 WiFi 任务 8KB 栈递归过深。 */
bool remove_tree(const std::string &root) {
  struct Pending {
    std::string path;
    bool expanded;
  };
  std::vector<Pending> stack;
  stack.push_back(Pending{root, false});

  while (!stack.empty()) {
    Pending item = std::move(stack.back());
    stack.pop_back();

    bool is_dir = false;
    uint64_t size = 0;
    if (!stat_vfs(item.path, is_dir, size)) return false;

    if (!is_dir) {
      if (pal_file_remove(item.path.c_str()) != READER_OK) return false;
      continue;
    }

    if (item.expanded) {
      if (pal_dir_remove(item.path.c_str()) != READER_OK) return false;
      continue;
    }

    std::vector<std::string> children;
    pal_dir_t *dir = pal_dir_open(item.path.c_str());
    if (dir == nullptr) return false;
    pal_dir_entry_t entry;
    while (pal_dir_read(dir, &entry)) {
      if (is_dot_entry(entry.name)) continue;
      children.push_back(item.path + "/" + entry.name);
    }
    pal_dir_close(dir);

    stack.push_back(Pending{item.path, true});
    for (std::string &child : children) {
      stack.push_back(Pending{std::move(child), false});
    }
  }
  return true;
}

Response handle_list(const HttpRequest &request) {
  std::string raw = "/";
  (void)query_param_path(request.line.query, "path", raw);
  std::string virtual_path;
  if (!normalize_virtual_path(raw, virtual_path)) {
    return make_error(400, "Bad Request", "路径非法");
  }

  const std::string fs_path = to_vfs_path(virtual_path);
  bool is_dir = false;
  uint64_t size = 0;
  if (!stat_vfs(fs_path, is_dir, size)) {
    return make_error(404, "Not Found", "目录不存在");
  }
  if (!is_dir) {
    return make_error(400, "Bad Request", "不是目录");
  }

  std::vector<ListEntry> entries;
  pal_dir_t *dir = pal_dir_open(fs_path.c_str());
  if (dir == nullptr) {
    return make_error(404, "Not Found", "无法打开目录");
  }
  pal_dir_entry_t entry;
  while (entries.size() < kMaxListEntries && pal_dir_read(dir, &entry)) {
    if (is_dot_entry(entry.name) || entry.name[0] == '.') continue;
    ListEntry item;
    item.name = text::gbk_to_utf8(entry.name);
    if (item.name.empty()) continue;
    item.is_dir = entry.is_dir;
    item.size = entry.is_dir ? 0 : entry.size;
    item.is_text = !entry.is_dir && is_text_filename(item.name);
    entries.push_back(std::move(item));
  }
  pal_dir_close(dir);

  sort_list_entries(entries);

  Response response;
  response.body = build_list_json(virtual_path, entries);
  return response;
}

Response handle_config(void) {
  Response response;
  /* 本机没有 ESP 版的休眠壁纸功能；保留字段以兼容 ESP 的网页脚本。 */
  response.body = "{\"wallpaper\":\"\",\"mount_point\":\"/sdcard\"}";
  return response;
}

// ── 上传 ─────────────────────────────────────────────────────────

struct PartSink {
  pal_file_t *file = nullptr;
  std::string final_path;
  std::string temp_path;
  std::string display_name;
  std::string short_name;
  size_t written = 0;
  size_t total_hint = 0;
  size_t next_report = 0;
  bool error = false;
  int error_status = 500;
  const char *error_message = "写入失败";
  /* 诊断：落盘耗时（含 FatFS 与 SD 写）。 */
  uint32_t write_calls = 0;
  uint32_t write_ms = 0;
  /* 聚合缓冲：multipart 扫描器交出来的段可能只有几十字节（分隔符首字节
   * 是 '\r'），直接 f_write 会让 FatFS 只按 512B 单扇区写，实测卡在
   * 1 MB/s。攒满 64KB 再写，FatFS 才会走多扇区（CMD25）传输。 */
  uint8_t *stage = nullptr;
  size_t staged = 0;
  /* 已向 FatFS 预分配的字节数（见 sink_preallocate）。 */
  uint64_t reserved = 0;
  uint32_t last_report_ms = 0;
};

constexpr size_t kStageBytes = 64u * 1024u;

/* 把新建的 .part 文件一次性预分配到 expect 字节（Content-Length 是上界）。
 *
 * 为什么必须这么做：f_write 扩展文件时是"分配一个簇 -> 写一个簇"，每分配
 * 一个簇都要动 FAT，而 FAT 扇区和数据扇区在卡上是两处不同的位置。Beken
 * SDIO 驱动为了省掉 CMD12，会记住上一次传输的结束地址，地址不连续就补发
 * 一次 CMD12 停传输；这颗 1GB SDSC 卡的 CMD12 要几十毫秒，于是变成"每写
 * 一个簇停一次"，实测吞吐只有 200 KB/s 左右，传大文件要几分钟，中途还容易
 * 撞上卡忙超时直接报错。
 *
 * 预分配之后整条簇链一次建好且物理连续，顺序写不再分配簇，驱动全程走多块
 * 传输。注意 FatFS 的 f_expand() 只对"空文件"生效（obj.objsize == 0），
 * 所以必须在写第一个字节之前一次调用到位，不能分批补。
 *
 * 预分配不写零，文件尾部会留旧数据；写完由 commit_sink() 截断到真实长度。
 * 找不到足够大的连续区间时返回失败，调用方退回"边写边分配"的老路径。 */
bool sink_preallocate(PartSink *sink) {
  if (sink->file == nullptr || sink->total_hint == 0) return false;

  /* Content-Length 含 multipart 头尾，比文件本身略大（约 200 字节）；
   * 直接按它预分配，保证覆盖全部数据，收尾时再截断掉那点多余。 */
  const uint64_t target = static_cast<uint64_t>(sink->total_hint);

  const uint32_t t0 = pal_now_ms();
  if (pal_file_resize(sink->file, target) != READER_OK) {
    PAL_LOGW(TAG, "preallocate %llu B failed; writing without reservation",
             static_cast<unsigned long long>(target));
    return false;
  }
  sink->reserved = target;
  /* f_expand(opt=1) 会把文件指针移到末尾，复位到 0 开始顺序写。 */
  (void)pal_file_seek(sink->file, 0);
  PAL_LOGI(TAG, "preallocated %llu B in %u ms",
           static_cast<unsigned long long>(target),
           static_cast<unsigned>(pal_now_ms() - t0));
  return true;
}

void stage_flush(PartSink *sink) {
  if (sink->file == nullptr || sink->staged == 0) {
    sink->staged = 0;
    return;
  }
  const uint32_t t0 = pal_now_ms();
  const size_t n = pal_file_write(sink->file, sink->stage, sink->staged);
  sink->write_ms += pal_now_ms() - t0;
  ++sink->write_calls;
  if (n != sink->staged) {
    sink->error = true;
    sink->error_status = 507;
    sink->error_message = "SD 卡写入失败或空间不足";
  }
  sink->staged = 0;
}

void sink_emit(void *user, const uint8_t *data, size_t len) {
  if (len == 0) return;
  PartSink *sink = static_cast<PartSink *>(user);
  if (sink->error) return;

  if (sink->file != nullptr) {
    size_t offset = 0;
    if (sink->stage != nullptr) {
      /* 先攒进 64KB 聚合缓冲，尽量让 FatFS 走多扇区写。 */
      while (offset < len && !sink->error) {
        const size_t take = std::min(kStageBytes - sink->staged, len - offset);
        std::memcpy(sink->stage + sink->staged, data + offset, take);
        sink->staged += take;
        offset += take;
        if (sink->staged == kStageBytes) stage_flush(sink);
      }
      if (sink->error) return;
    } else {
      /* 没有缓冲（PSRAM 分配失败）：退回直接写，慢但不失败。 */
      while (offset < len) {
        const size_t chunk = std::min(kFileWriteChunk, len - offset);
        const uint32_t t0 = pal_now_ms();
        const size_t n = pal_file_write(sink->file, data + offset, chunk);
        sink->write_ms += pal_now_ms() - t0;
        ++sink->write_calls;
        if (n != chunk) {
          sink->error = true;
          sink->error_status = 507;
          sink->error_message = "SD 卡写入失败或空间不足";
          return;
        }
        offset += chunk;
      }
    }
  }
  sink->written += len;

  if (sink->file != nullptr && sink->written >= sink->next_report) {
    const uint32_t now = pal_now_ms();
    const bool due =
        sink->last_report_ms == 0 ||
        static_cast<uint32_t>(now - sink->last_report_ms) >= kProgressMinIntervalMs;
    if (due) {
      unsigned percent = 0;
      if (sink->total_hint != 0) {
        percent = static_cast<unsigned>(
            (static_cast<uint64_t>(sink->written) * 100u) / sink->total_hint);
        if (percent > 100) percent = 100;
      }
      set_message("上传中: %s %u%%", sink->short_name.c_str(), percent);
      sink->next_report = sink->written + kProgressReportBytes;
      sink->last_report_ms = now;
    }
  }
}

bool make_upload_path(const std::string &dir_virtual, const std::string &utf8_name,
                      std::string &final_path, std::string &temp_path,
                      std::string &saved_name) {
  std::string base = SD_MOUNT_POINT;
  if (dir_virtual != "/") base += text::utf8_to_gbk(dir_virtual);

  for (unsigned n = 0; n < 1000; ++n) {
    const std::string candidate =
        (n == 0) ? utf8_name : append_name_suffix(utf8_name, n);
    const std::string gbk = text::utf8_to_gbk(candidate);
    std::string path = base + "/" + gbk;
    if (!pal_file_exists(path.c_str())) {
      final_path = path;
      temp_path = path + ".part";
      saved_name = candidate;
      return true;
    }
  }
  return false;
}

void abort_sink(PartSink &sink) {
  if (sink.stage != nullptr) {
    pal_psram_free(sink.stage);
    sink.stage = nullptr;
    sink.staged = 0;
  }
  if (sink.file != nullptr) {
    (void)pal_file_close(sink.file);
    sink.file = nullptr;
  }
  if (!sink.temp_path.empty()) (void)pal_file_remove(sink.temp_path.c_str());
}

bool commit_sink(PartSink &sink) {
  if (sink.file == nullptr) return false;
  stage_flush(&sink);  /* 把聚合缓冲里剩下的尾巴写掉 */
  if (sink.stage != nullptr) {
    pal_psram_free(sink.stage);
    sink.stage = nullptr;
  }
  /* 预分配按 Content-Length 上界取整，实际字节数一般略小。不改回来的话
   * 文件尾部会留着上一个使用者/上一位文件的数据（FatFS 预分配不写零），
   * 阅读器会把它们当正文读进去。截断失败宁可报错，也不要落一个长度错误
   * 的文件。截断前必须先 sync：目录项里的 st_size 是判断"扩"还是"缩"的
   * 依据，不先写回目录项，ftruncate 会误判成扩展而失败。 */
  if (!sink.error && sink.reserved > static_cast<uint64_t>(sink.written)) {
    if (pal_file_sync(sink.file) != READER_OK ||
        pal_file_resize(sink.file, sink.written) != READER_OK) {
      PAL_LOGW(TAG, "truncate to %u failed after reserving %llu",
               static_cast<unsigned>(sink.written),
               static_cast<unsigned long long>(sink.reserved));
      sink.error = true;
      sink.error_status = 500;
      sink.error_message = "写入收尾失败";
    }
  }
  const reader_err_t closed = pal_file_close(sink.file);
  sink.file = nullptr;
  if (sink.error || closed != READER_OK) {
    (void)pal_file_remove(sink.temp_path.c_str());
    return false;
  }
  if (pal_file_rename(sink.temp_path.c_str(), sink.final_path.c_str()) != READER_OK) {
    (void)pal_file_remove(sink.temp_path.c_str());
    return false;
  }
  return true;
}

bool stream_part(Conn &conn, const std::string &boundary, PartSink &sink) {
  BoundaryScanner scanner("\r\n--" + boundary);
  while (!scanner.found()) {
    trace_rx(conn);
    size_t available = 0;
    const uint8_t *data = conn.peek(available);
    if (data == nullptr) return false;

    const size_t used = scanner.feed(data, available, &sink_emit, &sink);
    if (!conn.consume(used)) return false;
    if (sink.error) return false;
  }
  return true;
}

/* 失败时把"跑到哪一步"打出来。以前上传中断只有一句 HTTP 400/507 返回给
 * 手机，串口上什么都没有，只能靠猜是网络断了还是卡写不动。 */
void log_upload_abort(const Conn &conn, uint32_t start_ms, size_t written,
                      uint32_t write_ms, uint32_t write_calls, const char *why) {
  const uint32_t elapsed = pal_now_ms() - start_ms;
  PAL_LOGW(TAG,
           "upload aborted (%s): file %u/%u B, body %u/%u B in %u ms | "
           "recv %u calls %u B %u ms | write %u calls %u ms",
           why, static_cast<unsigned>(written),
           static_cast<unsigned>(conn.body_total),
           static_cast<unsigned>(conn.body_consumed),
           static_cast<unsigned>(conn.body_total), static_cast<unsigned>(elapsed),
           static_cast<unsigned>(conn.recv_calls),
           static_cast<unsigned>(conn.recv_bytes),
           static_cast<unsigned>(conn.recv_ms),
           static_cast<unsigned>(write_calls), static_cast<unsigned>(write_ms));
}

Response handle_upload(pal_net_fd_t fd, const HttpRequest &request, uint8_t *buf,
                       size_t total, size_t head_end) {
  if (request.chunked || !request.has_content_length) {
    return make_error(411, "Length Required", "需要 Content-Length");
  }
  if (request.content_length == 0) {
    return make_error(400, "Bad Request", "空请求体");
  }
  if (request.content_length > kMaxUploadBytes) {
    return make_error(413, "Payload Too Large", "文件过大");
  }

  std::string boundary;
  if (!multipart_boundary(request.content_type, boundary)) {
    return make_error(400, "Bad Request", "需要 multipart/form-data");
  }
  if (!reader_sdcard_is_mounted()) {
    return make_error(507, "Insufficient Storage", "SD 卡未挂载");
  }

  /* 目标目录：默认根目录；兼容 ESP 版用 path= 的写法。 */
  std::string raw_dir = "/";
  if (!query_param_path(request.line.query, "dir", raw_dir)) {
    (void)query_param_path(request.line.query, "path", raw_dir);
  }
  std::string dir_virtual;
  if (!normalize_virtual_path(raw_dir, dir_virtual)) {
    return make_error(400, "Bad Request", "目标目录非法");
  }
  {
    bool dir_is_dir = false;
    uint64_t dir_size = 0;
    if (!stat_vfs(to_vfs_path(dir_virtual), dir_is_dir, dir_size)) {
      return make_error(404, "Not Found", "目标目录不存在");
    }
    if (!dir_is_dir) {
      return make_error(400, "Bad Request", "目标不是目录");
    }
  }

  const uint64_t free_bytes = reader_sdcard_free_bytes();
  if (free_bytes == 0 ||
      static_cast<uint64_t>(request.content_length) + kReserveBytes > free_bytes) {
    return make_error(507, "Insufficient Storage", "SD 卡剩余空间不足");
  }

  /* 实测吞吐用：WiFi 带宽是不是瓶颈，只能靠这个数字判断，不看理论值。 */
  const uint32_t upload_start_ms = pal_now_ms();

  Conn conn;
  conn.fd = fd;
  conn.buf = buf;
  conn.cap = kIoBufferSize;
  conn.pos = head_end;
  conn.len = total;
  conn.body_total = request.content_length;
  conn.body_consumed = 0;
  conn.last_rx_ms = upload_start_ms;
  if (conn.len > conn.cap) conn.len = conn.cap;
  if (conn.buffered() > conn.body_total) {
    conn.len = conn.pos + conn.body_total;
  }

  /* 当前正在写的文件：失败日志要带上它已经落盘多少字节。 */
  PartSink *current_sink = nullptr;
  auto fail = [&](int status, const char *reason, const char *message) {
    log_upload_abort(conn, upload_start_ms,
                     current_sink != nullptr ? current_sink->written : 0,
                     current_sink != nullptr ? current_sink->write_ms : 0,
                     current_sink != nullptr ? current_sink->write_calls : 0,
                     message);
    return make_error(status, reason, message);
  };

  /* 允许 multipart 的 preamble，但限制行数避免被垃圾数据拖住。 */
  std::string line;
  bool got_first_boundary = false;
  for (int i = 0; i < 16; ++i) {
    if (!read_line(conn, line, 512)) {
      return fail(400, "Bad Request", "multipart 起始行缺失");
    }
    if (line == "--" + boundary) {
      got_first_boundary = true;
      break;
    }
  }
  if (!got_first_boundary) {
    return fail(400, "Bad Request", "multipart boundary 不匹配");
  }

  std::vector<std::string> saved_names;
  std::vector<size_t> saved_sizes;
  bool saw_file_part = false;
  bool done = false;
  uint32_t write_ms_total = 0;
  uint32_t write_calls_total = 0;

  while (!done) {
    std::string filename;
    for (;;) {
      if (!read_line(conn, line, kMaxLineBytes)) {
        return fail(400, "Bad Request", "multipart 头部缺失");
      }
      if (line.empty()) break;

      std::string_view name;
      std::string_view value;
      if (!parse_header_line(line, name, value)) continue;
      if (iequals_ascii(name, "content-disposition")) {
        std::string extracted;
        if (content_disposition_filename(value, extracted)) filename = extracted;
      }
    }

    const bool is_file_part = !filename.empty();
    if (is_file_part) saw_file_part = true;

    std::string clean_name;
    if (is_file_part) clean_name = sanitize_upload_filename(filename);
    if (is_file_part && !upload_extension_allowed(clean_name)) {
      return fail(415, "Unsupported Media Type",
                  "只接受 .txt / .bmp / .jpg / .jpeg / .epub");
    }

    PartSink sink;
    current_sink = &sink;
    if (is_file_part) {
      if (!make_upload_path(dir_virtual, clean_name, sink.final_path,
                            sink.temp_path, sink.display_name)) {
        return fail(500, "Internal Server Error", "无法生成文件名");
      }
      sink.file = pal_file_open_write(sink.temp_path.c_str());
      if (sink.file == nullptr) {
        return fail(500, "Internal Server Error", "无法创建临时文件");
      }
      sink.short_name = status_name(sink.display_name);
      sink.total_hint = request.content_length;
      sink.next_report = kProgressReportBytes;
      /* 64KB PSRAM 聚合缓冲；分配失败时 sink_emit 自动退回直写路径。 */
      sink.stage = static_cast<uint8_t *>(pal_psram_malloc(kStageBytes));
      sink.last_report_ms = pal_now_ms();
      /* 必须在写第一个字节之前一次到位：FatFS 的 f_expand() 只对空文件生效。 */
      sink_preallocate(&sink);
      set_message("上传中: %s 0%%", sink.short_name.c_str());
    }

    if (!stream_part(conn, boundary, sink)) {
      const size_t stalled_bytes = sink.written;
      const uint32_t stalled_write_ms = sink.write_ms;
      const uint32_t stalled_write_calls = sink.write_calls;
      if (sink.file != nullptr) abort_sink(sink);
      current_sink = nullptr;
      log_upload_abort(conn, upload_start_ms, stalled_bytes, stalled_write_ms,
                       stalled_write_calls,
                       sink.error ? sink.error_message : "网络中断或超时");
      if (sink.error) {
        return make_error(sink.error_status, "Insufficient Storage",
                          sink.error_message);
      }
      return make_error(400, "Bad Request", "上传中断或格式错误");
    }

    if (is_file_part) {
      if (sink.error) {
        abort_sink(sink);
        current_sink = nullptr;
        log_upload_abort(conn, upload_start_ms, sink.written, sink.write_ms,
                         sink.write_calls, sink.error_message);
        return make_error(sink.error_status, "Insufficient Storage",
                          sink.error_message);
      }
      if (!commit_sink(sink)) {
        current_sink = nullptr;
        log_upload_abort(conn, upload_start_ms, sink.written, sink.write_ms,
                         sink.write_calls, sink.error_message);
        return make_error(500, "Internal Server Error", "保存文件失败");
      }
      current_sink = nullptr;
      saved_names.push_back(sink.display_name);
      saved_sizes.push_back(sink.written);
      write_ms_total += sink.write_ms;
      write_calls_total += sink.write_calls;
      set_message("已保存: %s", sink.short_name.c_str());
    }

    uint8_t tail[2];
    if (!read_exact(conn, tail, 2)) {
      return fail(400, "Bad Request", "multipart 结束标记缺失");
    }
    if (tail[0] == '-' && tail[1] == '-') {
      done = true;
    } else if (tail[0] == '\r' && tail[1] == '\n') {
      /* 下一个 part */
    } else {
      return fail(400, "Bad Request", "multipart 结束标记非法");
    }
  }

  if (!saw_file_part || saved_names.empty()) {
    return fail(400, "Bad Request", "没有收到文件");
  }

  /* 吞吐实测：整个 multipart 请求（含边界/头部开销）从收到第一个字节到落盘完成。
   * 分项拆开才看得出瓶颈：recv 是等网络，write 是 SD/FatFS 落盘。 */
  {
    const uint32_t elapsed_ms = pal_now_ms() - upload_start_ms;
    uint64_t total_bytes = 0;
    for (const size_t saved : saved_sizes) total_bytes += saved;
    const uint32_t kb_per_s = (elapsed_ms != 0)
                                  ? static_cast<uint32_t>(total_bytes * 1000ull /
                                                          elapsed_ms / 1024ull)
                                  : 0;
    const uint32_t write_kb_per_s =
        (write_ms_total != 0) ? static_cast<uint32_t>(total_bytes * 1000ull /
                                                      write_ms_total / 1024ull)
                              : 0;
    PAL_LOGI(TAG,
             "upload: %llu B in %u ms = %u KB/s | recv %u calls %u B %u ms | "
             "write %u calls %u ms (%u KB/s)",
             static_cast<unsigned long long>(total_bytes), static_cast<unsigned>(elapsed_ms),
             static_cast<unsigned>(kb_per_s), static_cast<unsigned>(conn.recv_calls),
             static_cast<unsigned>(conn.recv_bytes), static_cast<unsigned>(conn.recv_ms),
             static_cast<unsigned>(write_calls_total), static_cast<unsigned>(write_ms_total),
             static_cast<unsigned>(write_kb_per_s));
  }

  std::string body = "{\"status\":\"ok\",\"files\":[";
  for (size_t i = 0; i < saved_names.size(); ++i) {
    if (i != 0) body += ",";
    body += "{\"name\":\"";
    body += json_escape(saved_names[i]);
    body += "\",\"size\":";
    body += std::to_string(static_cast<unsigned long>(saved_sizes[i]));
    body += "}";
  }
  body += "]}";

  Response response;
  response.status = 200;
  response.reason = "OK";
  response.body = std::move(body);
  return response;
}

// ── 下载 ─────────────────────────────────────────────────────────

std::string basename_of(const std::string &path) {
  const size_t slash = path.find_last_of('/');
  return (slash == std::string::npos) ? path : path.substr(slash + 1);
}

std::string ascii_filename_fallback(const std::string &utf8) {
  std::string out;
  out.reserve(utf8.size());
  for (char c : utf8) {
    const unsigned char u = static_cast<unsigned char>(c);
    if (u < 0x20 || u >= 0x7F || c == '"' || c == '\\') {
      out.push_back('_');
    } else {
      out.push_back(c);
    }
  }
  if (out.empty()) out = "download";
  return out;
}

void handle_download(pal_net_fd_t fd, const HttpRequest &request, bool head_only) {
  std::string raw;
  if (!query_param_path(request.line.query, "path", raw) || raw.empty()) {
    send_response(fd, make_error(400, "Bad Request", "缺少 path"), head_only);
    return;
  }
  std::string virtual_path;
  if (!normalize_virtual_path(raw, virtual_path) || virtual_path == "/") {
    send_response(fd, make_error(400, "Bad Request", "路径非法"), head_only);
    return;
  }

  const std::string fs_path = to_vfs_path(virtual_path);
  bool is_dir = false;
  uint64_t size = 0;
  if (!stat_vfs(fs_path, is_dir, size)) {
    send_response(fd, make_error(404, "Not Found", "文件不存在"), head_only);
    return;
  }
  if (is_dir) {
    send_response(fd, make_error(400, "Bad Request", "不能下载目录"), head_only);
    return;
  }

  pal_file_t *file = pal_file_open_read(fs_path.c_str());
  if (file == nullptr) {
    send_response(fd, make_error(500, "Internal Server Error", "无法打开文件"),
                  head_only);
    return;
  }

  const std::string name = basename_of(virtual_path);
  std::string header =
      "HTTP/1.1 200 OK\r\n"
      "Content-Type: application/octet-stream\r\n"
      "Content-Length: ";
  header += std::to_string(static_cast<unsigned long long>(size));
  header +=
      "\r\n"
      "Content-Disposition: attachment; filename=\"";
  header += ascii_filename_fallback(name);
  header += "\"; filename*=UTF-8''";
  header += percent_encode(name);
  header +=
      "\r\n"
      "Cache-Control: no-store\r\n"
      "Connection: close\r\n"
      "\r\n";

  if (pal_net_send_all(fd, header.data(), header.size()) != READER_OK) {
    (void)pal_file_close(file);
    return;
  }

  if (!head_only) {
    uint64_t remaining = size;
    while (remaining > 0 && !g_stop) {
      const size_t want =
          static_cast<size_t>(std::min<uint64_t>(kFileWriteChunk, remaining));
      const size_t got = pal_file_read(file, g_io, want);
      if (got == 0) break;
      if (pal_net_send_all(fd, g_io, got) != READER_OK) break;
      remaining -= got;
    }
  }
  (void)pal_file_close(file);
}

// ── 小请求体（JSON）─────────────────────────────────────────────

enum class BodyResult { Ok, TooLarge, Bad };

BodyResult read_json_body(pal_net_fd_t fd, const HttpRequest &request,
                          const uint8_t *buf, size_t total, size_t head_end,
                          std::string &out) {
  out.clear();
  if (request.chunked) return BodyResult::Bad;
  if (!request.has_content_length) return BodyResult::Ok;
  if (request.content_length > kMaxJsonBodyBytes) return BodyResult::TooLarge;

  const size_t available = (total > head_end) ? (total - head_end) : 0;
  const size_t take = std::min(available, request.content_length);
  out.assign(reinterpret_cast<const char *>(buf + head_end), take);

  uint32_t idle_since_ms = pal_now_ms();
  while (out.size() < request.content_length) {
    if (g_stop) return BodyResult::Bad;
    char tmp[512];
    const size_t want =
        std::min(sizeof(tmp), request.content_length - out.size());
    const int n = pal_net_recv(fd, tmp, want);
    if (n > 0) {
      out.append(tmp, static_cast<size_t>(n));
      idle_since_ms = pal_now_ms();
    } else if (n == 0) {
      return BodyResult::Bad;
    } else if (static_cast<uint32_t>(pal_now_ms() - idle_since_ms) >=
               kClientIdleTimeoutMs) {
      return BodyResult::Bad;
    }
  }
  return BodyResult::Ok;
}

Response body_error(BodyResult result) {
  if (result == BodyResult::TooLarge) {
    return make_error(413, "Payload Too Large", "请求体过大");
  }
  return make_error(400, "Bad Request", "请求体不完整");
}

// ── 删除 / 建目录 / 重命名 ──────────────────────────────────────

Response handle_delete(pal_net_fd_t fd, const HttpRequest &request,
                       const uint8_t *buf, size_t total, size_t head_end) {
  std::string raw;
  bool recursive = false;
  bool have_path = query_param_path(request.line.query, "path", raw);

  std::string text;
  if (query_param_path(request.line.query, "recursive", text)) {
    recursive = (text == "1" || iequals_ascii(text, "true"));
  }

  if (!have_path || raw.empty()) {
    std::string body;
    const BodyResult result =
        read_json_body(fd, request, buf, total, head_end, body);
    if (result != BodyResult::Ok) return body_error(result);
    if (!json_get_string(body, "path", raw)) {
      return make_error(400, "Bad Request", "缺少 path");
    }
    bool flag = false;
    if (json_get_bool(body, "recursive", flag)) recursive = flag;
  }

  std::string virtual_path;
  if (!normalize_virtual_path(raw, virtual_path)) {
    return make_error(400, "Bad Request", "路径非法");
  }
  if (virtual_path == "/") {
    return make_error(400, "Bad Request", "不能删除挂载点");
  }

  const std::string fs_path = to_vfs_path(virtual_path);
  bool is_dir = false;
  uint64_t size = 0;
  if (!stat_vfs(fs_path, is_dir, size)) {
    return make_error(404, "Not Found", "目标不存在");
  }

  if (is_dir) {
    if (!recursive) {
      if (dir_has_entries(fs_path)) {
        return make_error(409, "Conflict", "目录非空，需要 recursive=1");
      }
      if (pal_dir_remove(fs_path.c_str()) != READER_OK) {
        return make_error(500, "Internal Server Error", "删除目录失败");
      }
    } else if (!remove_tree(fs_path)) {
      return make_error(500, "Internal Server Error", "删除目录树失败");
    }
  } else if (pal_file_remove(fs_path.c_str()) != READER_OK) {
    return make_error(500, "Internal Server Error", "删除文件失败");
  }

  Response response;
  response.body = "{\"status\":\"ok\",\"path\":\"";
  response.body += json_escape(virtual_path);
  response.body += "\"}";
  return response;
}

Response handle_mkdir(pal_net_fd_t fd, const HttpRequest &request,
                      const uint8_t *buf, size_t total, size_t head_end) {
  std::string raw;
  if (!query_param_path(request.line.query, "path", raw)) {
    std::string body;
    const BodyResult result =
        read_json_body(fd, request, buf, total, head_end, body);
    if (result != BodyResult::Ok) return body_error(result);
    if (!json_get_string(body, "path", raw)) {
      return make_error(400, "Bad Request", "缺少 path");
    }
  }

  std::string virtual_path;
  if (!normalize_virtual_path(raw, virtual_path)) {
    return make_error(400, "Bad Request", "路径非法");
  }
  if (virtual_path == "/") {
    return make_error(409, "Conflict", "目录已存在");
  }

  const std::string fs_path = to_vfs_path(virtual_path);
  if (pal_file_exists(fs_path.c_str())) {
    return make_error(409, "Conflict", "目录已存在");
  }

  const std::string parent_virtual = virtual_parent_path(virtual_path);
  bool parent_is_dir = false;
  uint64_t parent_size = 0;
  if (!stat_vfs(to_vfs_path(parent_virtual), parent_is_dir, parent_size) ||
      !parent_is_dir) {
    return make_error(404, "Not Found", "父目录不存在");
  }

  if (pal_dir_mkdir(fs_path.c_str()) != READER_OK) {
    return make_error(500, "Internal Server Error", "创建目录失败");
  }

  Response response;
  response.body = "{\"status\":\"ok\",\"path\":\"";
  response.body += json_escape(virtual_path);
  response.body += "\"}";
  return response;
}

Response handle_rename(pal_net_fd_t fd, const HttpRequest &request,
                       const uint8_t *buf, size_t total, size_t head_end) {
  std::string from_raw;
  std::string to_raw;
  const bool from_query =
      query_param_path(request.line.query, "from", from_raw);
  const bool to_query = query_param_path(request.line.query, "to", to_raw);

  if (!from_query || !to_query || from_raw.empty() || to_raw.empty()) {
    std::string body;
    const BodyResult result =
        read_json_body(fd, request, buf, total, head_end, body);
    if (result != BodyResult::Ok) return body_error(result);
    if (!json_get_string(body, "from", from_raw) ||
        !json_get_string(body, "to", to_raw)) {
      return make_error(400, "Bad Request", "缺少 from / to");
    }
  }

  std::string from_virtual;
  std::string to_virtual;
  if (!normalize_virtual_path(from_raw, from_virtual) ||
      !normalize_virtual_path(to_raw, to_virtual)) {
    return make_error(400, "Bad Request", "路径非法");
  }
  if (from_virtual == "/" || to_virtual == "/") {
    return make_error(400, "Bad Request", "不能重命名挂载点");
  }

  const std::string from_fs = to_vfs_path(from_virtual);
  const std::string to_fs = to_vfs_path(to_virtual);

  bool is_dir = false;
  uint64_t size = 0;
  if (!stat_vfs(from_fs, is_dir, size)) {
    return make_error(404, "Not Found", "源不存在");
  }
  if (pal_file_exists(to_fs.c_str())) {
    return make_error(409, "Conflict", "目标已存在");
  }

  const std::string parent_virtual = virtual_parent_path(to_virtual);
  bool parent_is_dir = false;
  uint64_t parent_size = 0;
  if (!stat_vfs(to_vfs_path(parent_virtual), parent_is_dir, parent_size) ||
      !parent_is_dir) {
    return make_error(404, "Not Found", "目标父目录不存在");
  }

  if (pal_file_rename(from_fs.c_str(), to_fs.c_str()) != READER_OK) {
    return make_error(500, "Internal Server Error", "重命名失败");
  }

  Response response;
  response.body = "{\"status\":\"ok\",\"from\":\"";
  response.body += json_escape(from_virtual);
  response.body += "\",\"to\":\"";
  response.body += json_escape(to_virtual);
  response.body += "\"}";
  return response;
}

// ── 连接处理 ─────────────────────────────────────────────────────

void handle_connection(pal_net_fd_t fd) {
  uint8_t *buf = g_io;
  size_t total = 0;
  size_t head_end = 0;
  if (buf == nullptr || !read_head(fd, buf, kIoBufferSize, total, head_end)) {
    return;
  }

  HttpRequest request;
  Response response;
  if (!parse_head(buf, head_end, request)) {
    response = make_error(400, "Bad Request", "请求行或头部非法");
  } else {
    const HttpMethod method = request.line.method;
    const std::string &path = request.line.path;
    const bool is_read = method == HttpMethod::Get || method == HttpMethod::Head;

    if (is_read) {
      if (path == "/") {
        response.status = 200;
        response.reason = "OK";
        response.type = "text/html; charset=utf-8";
        response.body = std::string(web_ui_html());
      } else if (path == "/api/status") {
        response.body = build_status_json();
      } else if (path == "/api/list") {
        response = handle_list(request);
      } else if (path == "/api/config") {
        response = handle_config();
      } else if (path == "/api/download") {
        handle_download(fd, request, method == HttpMethod::Head);
        return;
      } else {
        response = make_error(404, "Not Found", "not found");
      }
    } else if (method == HttpMethod::Post) {
      if (path == "/api/upload") {
        response = handle_upload(fd, request, buf, total, head_end);
      } else if (path == "/api/mkdir") {
        response = handle_mkdir(fd, request, buf, total, head_end);
      } else if (path == "/api/rename") {
        response = handle_rename(fd, request, buf, total, head_end);
      } else {
        response = make_error(404, "Not Found", "not found");
      }
    } else if (method == HttpMethod::Delete) {
      if (path == "/api/delete") {
        response = handle_delete(fd, request, buf, total, head_end);
      } else {
        response = make_error(404, "Not Found", "not found");
      }
    } else {
      response = make_error(405, "Method Not Allowed", "不支持的方法");
    }
  }

  send_response(fd, response, request.line.method == HttpMethod::Head);
}

// ── 服务任务 ─────────────────────────────────────────────────────

void server_task(void *arg) {
  (void)arg;
  pal_net_thread_init();

  while (!g_stop) {
    const pal_net_fd_t fd = pal_net_accept(g_listen, 250);
    if (fd == PAL_NET_INVALID_FD) continue;

    g_client_fd = fd;
    mark_client_seen();
    handle_connection(fd);
    pal_net_close(fd);
    g_client_fd = PAL_NET_INVALID_FD;
  }

  /* The HTTP task owns teardown. stop_service() runs on the touch/UI task and
   * must not wait here: a client that stopped reading can keep send() busy for
   * its 3 s timeout and an SD write can take arbitrarily long, and blocking the
   * UI task there froze the WiFi screen with no way back. Release the shared
   * resources here instead, then clear g_active as the last shared-state write
   * so start_service() knows the previous session is completely gone. */
  if (g_listen != PAL_NET_INVALID_FD) {
    pal_net_close(g_listen);
    g_listen = PAL_NET_INVALID_FD;
  }
  g_client_fd = PAL_NET_INVALID_FD;
  (void)pal_wifi_ap_stop();

  if (g_io != nullptr) {
    pal_psram_free(g_io);
    g_io = nullptr;
  }

  if (g_lock != nullptr) {
    reader_mutex_lock(g_lock);
    copy_text(g_message, sizeof(g_message), "已停止");
    g_client_seen = false;
    reader_mutex_unlock(g_lock);
  }
  g_last_ui_valid = false;
  g_active = false;
  PAL_LOGI(TAG, "HTTP service stopped");

  pal_net_thread_cleanup();
  reader_task_delete_self();
}

}  // namespace

// ── 对外接口 ─────────────────────────────────────────────────────

reader_err_t start_service(const char *ssid, const char *password) {
  if (!ensure_sync()) {
    PAL_LOGE(TAG, "cannot create service primitives");
    return READER_ERR_NO_MEM;
  }
  if (g_active) {
    if (!g_stop) return READER_OK;
    /* The previous visit's HTTP task is still winding down: it owns the listen
     * socket, g_io and the SoftAP until it clears g_active. Give it a moment,
     * then refuse the new session rather than running two owners at once. */
    constexpr uint32_t kTeardownWaitMs = 1500;
    for (uint32_t waited = 0; g_active && waited < kTeardownWaitMs; waited += 10) {
      pal_delay_ms(10);
    }
    if (g_active) {
      set_message("上一会话仍在停止，请稍后再试");
      PAL_LOGW(TAG, "previous HTTP session still tearing down");
      return READER_ERR_INVALID_STATE;
    }
  }
  g_stop = false;

  char local_ssid[sizeof(g_ssid)];
  char local_password[sizeof(g_password)];

  if (ssid != nullptr && ssid[0] != '\0') {
    copy_text(local_ssid, sizeof(local_ssid), ssid);
  } else {
    uint8_t mac[6] = {};
    if (pal_wifi_ap_get_mac(mac)) {
      std::snprintf(local_ssid, sizeof(local_ssid), "BKReader-%02X%02X",
                    mac[4], mac[5]);
    } else {
      copy_text(local_ssid, sizeof(local_ssid), "BKReader");
    }
  }

  if (password != nullptr && password[0] != '\0') {
    copy_text(local_password, sizeof(local_password), password);
  } else {
    copy_text(local_password, sizeof(local_password), "reader1234");
  }

  reader_err_t err = pal_wifi_ap_start(local_ssid, local_password, 6);
  if (err != READER_OK) {
    set_message("WiFi 启动失败");
    PAL_LOGE(TAG, "cannot start SoftAP");
    return err;
  }

  char local_ip[sizeof(g_ip)] = "192.168.188.1";
  if (!pal_wifi_ap_get_ip(local_ip, sizeof(local_ip))) {
    PAL_LOGW(TAG, "cannot read AP IP, assuming %s", local_ip);
  }

  g_io = static_cast<uint8_t *>(pal_psram_malloc(kIoBufferSize));
  if (g_io == nullptr) {
    (void)pal_wifi_ap_stop();
    set_message("内存不足");
    PAL_LOGE(TAG, "cannot allocate %u-byte IO buffer", (unsigned)kIoBufferSize);
    return READER_ERR_NO_MEM;
  }

  g_listen = pal_net_tcp_listen(kHttpPort);
  if (g_listen == PAL_NET_INVALID_FD) {
    pal_psram_free(g_io);
    g_io = nullptr;
    (void)pal_wifi_ap_stop();
    set_message("HTTP 启动失败");
    return READER_FAIL;
  }

  if (g_lock != nullptr) {
    reader_mutex_lock(g_lock);
    copy_text(g_ssid, sizeof(g_ssid), local_ssid);
    copy_text(g_password, sizeof(g_password), local_password);
    copy_text(g_ip, sizeof(g_ip), local_ip);
    copy_text(g_message, sizeof(g_message), "等待手机连接");
    g_client_seen = false;
    g_last_client_ms = 0;
    reader_mutex_unlock(g_lock);
  }

  if (reader_task_create(server_task, "wifi_http", 8192, nullptr, 4) != 0) {
    pal_net_close(g_listen);
    g_listen = PAL_NET_INVALID_FD;
    pal_psram_free(g_io);
    g_io = nullptr;
    (void)pal_wifi_ap_stop();
    set_message("HTTP 任务启动失败");
    PAL_LOGE(TAG, "cannot create HTTP task");
    return READER_FAIL;
  }

  g_active = true;

  ServiceStatus status;
  service_status(&status);
  g_last_ui = status;
  g_last_ui_valid = true;

  PAL_LOGI(TAG, "HTTP ready at http://%s (ssid=%s)", g_ip, g_ssid);
  return READER_OK;
}

void stop_service(void) {
  if (!g_active) return;

  g_stop = true;
  const pal_net_fd_t client = g_client_fd;
  if (client != PAL_NET_INVALID_FD) {
    pal_net_shutdown(client);
  }

  /* Do not wait for the HTTP task here. accept (250 ms), recv (1 s) and send
   * (3 s) are bounded, but this runs on the touch/UI task: any delay there
   * freezes the panel on the WiFi screen and swallows further touch input,
   * which is exactly the "cannot exit the WiFi screen" report. The task sees
   * g_stop, drains its current request and performs the teardown above. */
  PAL_LOGI(TAG, "HTTP stop requested (client=%d)", (int)client);
}

bool service_active(void) { return g_active; }

void service_status(ServiceStatus *out) {
  if (out == nullptr) return;
  *out = ServiceStatus{};
  if (g_lock == nullptr) return;

  const uint32_t now_ms = pal_now_ms();
  reader_mutex_lock(g_lock);
  out->active = g_active;
  out->client_connected =
      g_active && g_client_seen &&
      (static_cast<uint32_t>(now_ms - g_last_client_ms) < kClientConnectedGraceMs);
  copy_text(out->ssid, sizeof(out->ssid), g_ssid);
  copy_text(out->password, sizeof(out->password), g_password);
  copy_text(out->ip, sizeof(out->ip), g_ip);
  copy_text(out->message, sizeof(out->message), g_message);
  reader_mutex_unlock(g_lock);
}

bool poll_ui(void) {
  ServiceStatus status;
  service_status(&status);

  const bool changed =
      !g_last_ui_valid || g_last_ui.active != status.active ||
      g_last_ui.client_connected != status.client_connected ||
      std::strcmp(g_last_ui.message, status.message) != 0 ||
      std::strcmp(g_last_ui.ssid, status.ssid) != 0 ||
      std::strcmp(g_last_ui.ip, status.ip) != 0;

  g_last_ui = status;
  g_last_ui_valid = true;
  return changed;
}

}  // namespace reader::wifi
