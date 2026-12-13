// 电池标定的持久化往返测试。
//
// 背景：现场出现过"标定当时生效、重启回到默认"。根因是
//   size_t size = 0;
//   pal_kv_get_blob(ns, key, &value, &size);   // 读 0 字节 -> NOT_FOUND
// 而宿主机 stub 当时"容量不足也返回 OK"，把 bug 掩盖了。
//
// 这个测试同时验证两件事：
//   1. stub 与真实现语义一致（容量不足必须失败）；
//   2. 正确的调用方式（size = sizeof(value)）能完成往返。
//
// 只链 host_pal_kv.cpp，不碰 SDK。

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstring>

#include "pal/pal_err.h"
#include "pal/pal_kv.h"

namespace {

constexpr char kNs[] = "battery";
constexpr char kScaleKey[] = "scale_permille";
constexpr char kOffsetKey[] = "offset_mv";

void test_round_trip() {
  const int32_t scale = 2065;
  const int32_t offset = 0;

  assert(pal_kv_set_blob(kNs, kScaleKey, &scale, sizeof(scale)) == READER_OK);
  assert(pal_kv_set_blob(kNs, kOffsetKey, &offset, sizeof(offset)) == READER_OK);

  int32_t got_scale = 0;
  size_t size = sizeof(got_scale);
  assert(pal_kv_get_blob(kNs, kScaleKey, &got_scale, &size) == READER_OK);
  assert(got_scale == scale);
  assert(size == sizeof(scale));

  int32_t got_offset = 12345;
  size = sizeof(got_offset);
  assert(pal_kv_get_blob(kNs, kOffsetKey, &got_offset, &size) == READER_OK);
  assert(got_offset == offset);
}

// 这是那个真实 bug：size 传 0 必须失败，不能"看起来成功"。
void test_zero_size_must_fail() {
  const int32_t scale = 2065;
  assert(pal_kv_set_blob(kNs, kScaleKey, &scale, sizeof(scale)) == READER_OK);

  int32_t got = 0;
  size_t size = 0;   // ← 曾经就是这么写的
  const reader_err_t result = pal_kv_get_blob(kNs, kScaleKey, &got, &size);
  assert(result != READER_OK);
  assert(got == 0);  // 没被写入
}

// 缓冲区比实际短也要失败，不能截断成"成功"。
void test_short_buffer_must_fail() {
  const int32_t scale = 2065;
  assert(pal_kv_set_blob(kNs, kScaleKey, &scale, sizeof(scale)) == READER_OK);

  uint8_t small[2] = {0};
  size_t size = sizeof(small);
  assert(pal_kv_get_blob(kNs, kScaleKey, small, &size) != READER_OK);
}

void test_missing_key() {
  int32_t got = 0;
  size_t size = sizeof(got);
  assert(pal_kv_get_blob(kNs, "never_written", &got, &size) == READER_ERR_NOT_FOUND);
}

}  // namespace

int main() {
  test_round_trip();
  test_zero_size_must_fail();
  test_short_buffer_must_fail();
  test_missing_key();
  std::printf("battery calibration persistence ok\n");
  return 0;
}
