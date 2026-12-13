// 宿主机单测用的 PAL KV 最小实现（内存版）。
//
// 真实现（ap/pal/pal_kv.c）走 EasyFlash，依赖 SDK 的 os/os.h，宿主机编不过。
// 这里只提供 display_settings.cpp 需要的 u8 读写，让"依赖显示设置的渲染代码"
// 能在宿主上验证。语义与真实现一致：键不存在返回 READER_ERR_NOT_FOUND。
//
// 只供 tests/ 链接，不进入固件。

#include <cstring>
#include <map>
#include <string>

#include "pal/pal_err.h"
#include "pal/pal_kv.h"

namespace {

std::map<std::string, uint8_t>& u8_store() {
  static std::map<std::string, uint8_t> store;
  return store;
}

std::map<std::string, std::string>& blob_store() {
  static std::map<std::string, std::string> store;
  return store;
}

std::string make_key(const char* ns, const char* key) {
  return std::string(ns != nullptr ? ns : "") + "." +
         (key != nullptr ? key : "");
}

}  // namespace

extern "C" {

reader_err_t pal_kv_init(void) { return READER_OK; }

reader_err_t pal_kv_get_u8(const char* ns, const char* key, uint8_t* value) {
  if (value == nullptr) return READER_ERR_INVALID_ARG;
  const auto it = u8_store().find(make_key(ns, key));
  if (it == u8_store().end()) return READER_ERR_NOT_FOUND;
  *value = it->second;
  return READER_OK;
}

reader_err_t pal_kv_set_u8(const char* ns, const char* key, uint8_t value) {
  u8_store()[make_key(ns, key)] = value;
  return READER_OK;
}

reader_err_t pal_kv_get_blob(const char* ns, const char* key, void* out,
                             size_t* size) {
  if (out == nullptr || size == nullptr) return READER_ERR_INVALID_ARG;
  const auto it = blob_store().find(make_key(ns, key));
  if (it == blob_store().end()) return READER_ERR_NOT_FOUND;

  // ★ 必须与真实现（ap/pal/pal_kv.c）语义一致：
  //   真实现把 *size 当缓冲区容量传给 bk_get_env_enhance()，容量不足时
  //   返回的字节数小于实际长度，`n <= 0` 直接判 NOT_FOUND。
  //   这里如果"容量不足也返回 OK"，就会掩盖调用方传 size=0 的 bug ——
  //   电池标定"重启失效"正是这么漏掉的。
  const size_t wanted = *size;
  const size_t actual = it->second.size();
  if (wanted < actual) return READER_ERR_INVALID_SIZE;

  std::memcpy(out, it->second.data(), actual);
  *size = actual;
  return READER_OK;
}

reader_err_t pal_kv_set_blob(const char* ns, const char* key, const void* data,
                             size_t size) {
  if (data == nullptr && size != 0) return READER_ERR_INVALID_ARG;
  blob_store()[make_key(ns, key)] =
      std::string(static_cast<const char*>(data), size);
  return READER_OK;
}

reader_err_t pal_kv_erase(const char* ns, const char* key) {
  u8_store().erase(make_key(ns, key));
  blob_store().erase(make_key(ns, key));
  return READER_OK;
}

/* 内存版没有"缓冲后统一提交"的概念：deferred 直接落盘，commit 是空操作。
 * 语义与真实现等价（调用方写 deferred 之后总会 commit 一次），只是少了
 * EasyFlash 的整区重写，正好也是宿主机想要的。 */
reader_err_t pal_kv_set_u8_deferred(const char* ns, const char* key,
                                    uint8_t value) {
  return pal_kv_set_u8(ns, key, value);
}

reader_err_t pal_kv_set_blob_deferred(const char* ns, const char* key,
                                      const void* data, size_t size) {
  return pal_kv_set_blob(ns, key, data, size);
}

reader_err_t pal_kv_erase_deferred(const char* ns, const char* key) {
  return pal_kv_erase(ns, key);
}

reader_err_t pal_kv_commit(void) { return READER_OK; }

}  // extern "C"
