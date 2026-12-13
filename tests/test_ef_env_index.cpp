// EasyFlash ENV 的 RAM 索引回归测试
//
// 直接编译 SDK 里的 easy_flash_V4.X/src/ef_env.c，用一块 RAM 冒充 flash，
// 因此测的就是固件里跑的同一份代码（同一套 GC / 恢复 / 索引逻辑）。
//
// 索引是"提示"，不是真相来源：任何命中都必须先 read_env() 校验（magic、
// CRC32、ENV_WRITE、键名），校验失败就退回全量扫描。这个测试专门盯四件事：
//
//   1. 索引跟着 create / 覆盖写 / 删除 / GC 搬迁一起更新，读到的值永远是最新的
//   2. 索引表写满时整体降级为全量扫描，行为不变
//   3. flash 内容被绕过 EasyFlash 篡改时，宁可返回"找不到"，也不返回错值
//   4. 掉电后重新挂载（ef_load_env 重建索引）能读到掉电前的内容
//
// 同一份源码会用三个不同的 EF_ENV_INDEX_SIZE 各编译一次（见 run_host_tests.sh），
// 其中 0 就是打补丁前的纯扫描实现，用来当基准对照。

#include <cstdio>
#include <cstring>
#include <cstdlib>
#include <string>
#include <vector>

#include "easyflash.h"

/* easyflash.h 不导出 ef_env_init()（它只被 easyflash.c 用到），
 * 但测试要直接驱动 ENV 层，所以在这里补一个声明。 */
extern "C" EfErrCode ef_env_init(ef_env const *default_env, size_t default_env_size);

namespace {

int g_failures = 0;

void check(bool ok, const char *what, const char *detail = "") {
  if (ok) return;
  std::printf("\n  FAIL: %s %s\n", what, detail);
  ++g_failures;
}

}  // namespace

// ── 假 flash ────────────────────────────────────────────────────────────
// 只用一块静态数组，不需要真正掉电语义：ef_env.c 的所有写都经过
// ef_port_write()/ef_port_erase()，这两个函数就是唯一的真相入口。
static uint8_t g_flash[ENV_AREA_SIZE];

uint32_t g_ef_start_addr = 0;

static char kUserKey[] = "user";
static char kUserValue[] = "user";
static const ef_env kDefaults[] = {{kUserKey, kUserValue, 0}};

EfErrCode ef_port_init(ef_env const **default_env, size_t *default_env_size) {
  *default_env = kDefaults;
  *default_env_size = sizeof(kDefaults) / sizeof(kDefaults[0]);
  return EF_NO_ERR;
}

EfErrCode ef_port_read(uint32_t addr, uint32_t *buf, size_t size) {
  if (addr + size > sizeof(g_flash)) return EF_READ_ERR;
  std::memcpy(buf, g_flash + addr, size);
  return EF_NO_ERR;
}

EfErrCode ef_port_write(uint32_t addr, const uint32_t *buf, size_t size) {
  if (addr + size > sizeof(g_flash)) return EF_WRITE_ERR;
  std::memcpy(g_flash + addr, buf, size);
  return EF_NO_ERR;
}

EfErrCode ef_port_erase(uint32_t addr, size_t size) {
  if (addr + size > sizeof(g_flash)) return EF_ERASE_ERR;
  std::memset(g_flash + addr, 0xFF, size);
  return EF_NO_ERR;
}

void ef_port_env_lock(void) {}
void ef_port_env_unlock(void) {}

void ef_log_debug(const char *, const long, const char *, ...) {}
void ef_log_info(const char *, ...) {}
void ef_print(const char *, ...) {}

// ── 测试辅助 ────────────────────────────────────────────────────────────

namespace {

std::string key_of(int i) {
  char buf[32];
  std::snprintf(buf, sizeof(buf), "reader.k%03d", i);
  return buf;
}

std::string value_of(int i, int generation) {
  char buf[64];
  std::snprintf(buf, sizeof(buf), "value-%d-gen-%d", i, generation);
  return buf;
}

// 返回空字符串表示"读不到"，与固件的 reader_err_t 语义一致。
std::string read_key(const std::string &key) {
  char buf[128] = {0};
  const size_t got = ef_get_env_blob(key.c_str(), buf, sizeof(buf) - 1, nullptr);
  if (got == 0) return std::string();
  return std::string(buf, got);
}

void write_key(const std::string &key, const std::string &value) {
  ef_set_env_blob(key.c_str(), value.c_str(), value.size());
}

// 全片擦干净后重新初始化，等价于"刚烧完固件第一次上电"。
void power_on_clean(void) {
  std::memset(g_flash, 0xFF, sizeof(g_flash));
  if (ef_env_init(kDefaults, sizeof(kDefaults) / sizeof(kDefaults[0])) != EF_NO_ERR) {
    std::printf("\n  FAIL: ef_env_init on a blank flash\n");
    std::exit(1);
  }
}

}  // namespace

int main() {
  std::printf("EF_ENV_INDEX_SIZE=%d\n", EF_ENV_INDEX_SIZE);

  power_on_clean();

  // ── 1. 基本读写 ────────────────────────────────────────────────────
  const int kKeys = 40;
  for (int i = 0; i < kKeys; ++i) write_key(key_of(i), value_of(i, 1));
  for (int i = 0; i < kKeys; ++i) {
    check(read_key(key_of(i)) == value_of(i, 1), "read back after create", key_of(i).c_str());
  }
  check(read_key("reader.missing").empty(), "unknown key reads as absent");

  // ── 2. 覆盖写：索引必须指向新节点，不能返回旧值 ─────────────────────
  for (int i = 0; i < kKeys; ++i) write_key(key_of(i), value_of(i, 2));
  for (int i = 0; i < kKeys; ++i) {
    const std::string got = read_key(key_of(i));
    check(got == value_of(i, 2), "overwrite returns the newest value", key_of(i).c_str());
    check(got != value_of(i, 1), "overwrite never returns the stale value", key_of(i).c_str());
  }

  // ── 3. 删除 ────────────────────────────────────────────────────────
  for (int i = 0; i < kKeys; i += 3) ef_del_env(key_of(i).c_str());
  for (int i = 0; i < kKeys; ++i) {
    const bool deleted = (i % 3) == 0;
    const std::string got = read_key(key_of(i));
    check(deleted ? got.empty() : got == value_of(i, 2),
          deleted ? "deleted key reads as absent" : "neighbour survives delete",
          key_of(i).c_str());
  }

  // 删除后再写同一个键：必须能重新出现（索引槽位没有残留）
  write_key(key_of(0), value_of(0, 3));
  check(read_key(key_of(0)) == value_of(0, 3), "re-create a deleted key");

  // ── 4. GC 搬迁：反复覆盖写直到触发扇区回收 ─────────────────────────
  // 每轮写 40 个键，写 30 轮 = 1200 个节点，远超 16 个扇区的容量，
  // 必然走到 gc_collect() / move_env()。
  for (int gen = 0; gen < 30; ++gen) {
    for (int i = 0; i < kKeys; ++i) write_key(key_of(i), value_of(i, 100 + gen));
  }
  // 第 3 步删掉的键在第 4 步又被写回来了，所以这里 40 个键全都在。
  for (int i = 0; i < kKeys; ++i) {
    check(read_key(key_of(i)) == value_of(i, 129), "value survives repeated GC",
          key_of(i).c_str());
  }

  // ── 5. 索引表写满 → 整体降级为全量扫描，结果不变 ──────────────────
  const int kOverflow = EF_ENV_INDEX_SIZE * 3 + 16;
  for (int i = 0; i < kOverflow; ++i) write_key(key_of(i), value_of(i, 500));
  for (int i = 0; i < kOverflow; ++i) {
    check(read_key(key_of(i)) == value_of(i, 500),
          "readable after the index table overflows", key_of(i).c_str());
  }

  // ── 6. 掉电重挂：索引必须能从 flash 重建 ───────────────────────────
  // 把索引状态丢掉（重新跑一遍 ef_env_init 不会重建，所以这里模拟的是
  // "重启后第一次读"）：ef_load_env() 会重新扫一遍并填索引。
  {
    const std::string before = read_key(key_of(7));
    check(ef_load_env() == EF_NO_ERR, "ef_load_env after reboot");
    check(read_key(key_of(7)) == before, "value readable after index rebuild");
  }

  // ── 7. 负缓存：读一个不存在的键会记住"不存在"，但不能挡住随后的写入 ──
  // find_env() 在创建节点前也会被调用一次，所以"不存在"必须被记住，否则
  // 种入默认值时要多扫一遍。风险是这条记忆过期：写路径必须覆盖它。
  {
    const std::string key = "reader.negative_cache_probe";
    for (int i = 0; i < 3; ++i) {
      check(read_key(key).empty(), "absent key stays absent");
    }
    write_key(key, "now-present");
    check(read_key(key) == "now-present", "absent marker does not block a later write");

    ef_del_env(key.c_str());
    check(read_key(key).empty(), "deleted after being present");
    write_key(key, "present-again");
    check(read_key(key) == "present-again", "re-write after delete beats the marker");

    // 覆盖写也必须压过旧的"不存在"记忆
    write_key(key, "newest");
    check(read_key(key) == "newest", "overwrite beats the marker");
  }

  // ── 8. flash 被篡改：只允许"读不到"，不允许返回错值 ───────────────
  // 直接改掉某个节点的值区，绕过 EasyFlash。索引仍指向它，但 read_env()
  // 的 CRC32 校验会失败，于是退回扫描 → 扫描同样失败 → 返回"不存在"。
  {
    const std::string key = key_of(kOverflow - 1);
    const std::string before = read_key(key);
    check(!before.empty(), "target key present before tampering");

    // 用 ef_get_env_obj() 拿到节点的精确地址，别在整片 flash 里搜字节：
    // 旧世代留下的同值副本会先被搜到，改的就不是活节点。
    struct env_node_obj node;
    const bool found = ef_get_env_obj(key.c_str(), &node);
    check(found, "node located through ef_get_env_obj");
    if (found) {
      const uint32_t value_addr = node.addr.value;
      for (size_t i = 0; i < 4 && i < node.value_len; ++i) {
        g_flash[value_addr + i] = static_cast<uint8_t>(g_flash[value_addr + i] ^ 0xFF);
      }

      const std::string after = read_key(key);
      check(after != before, "corrupted value is not returned verbatim");
      check(after.empty(), "corrupted node reads as absent instead of stale");
    }
  }

  if (g_failures == 0) {
    std::printf("  ok\n");
    return 0;
  }
  std::printf("  %d failure(s)\n", g_failures);
  return 1;
}
