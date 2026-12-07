// Copyright 2020-2021 Beken
//
// READER PAL —— 键值存储
//
// ESP 侧用 NVS（nvs_open / nvs_get_u8 / nvs_set_blob / nvs_commit）。
// BK7258 没有 NVS，这里用 EasyFlash V4（AP 侧分区 easyflash_ap，已扩到 64K）。
//
// 设计：把 ESP 的 "namespace + key" 拼成 EasyFlash 的单一 key，"ns.key"。
//       这样 ESP 侧原有的键名可以原样保留，将来做数据迁移也直观。

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "pal_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/** 初始化 KV 存储（内部带幂等保护）。返回 READER_OK 表示可用。 */
reader_err_t pal_kv_init(void);

/** 读取 uint8；key 不存在时返回 READER_ERR_NOT_FOUND。 */
reader_err_t pal_kv_get_u8(const char *ns, const char *key, uint8_t *value);

/** 写入 uint8 并立即落盘。 */
reader_err_t pal_kv_set_u8(const char *ns, const char *key, uint8_t value);

/** 读取 blob；size 传入缓冲区大小，返回实际长度。 */
reader_err_t pal_kv_get_blob(const char *ns, const char *key, void *out, size_t *size);

/** 写入 blob 并立即落盘。 */
reader_err_t pal_kv_set_blob(const char *ns, const char *key, const void *data, size_t size);

/** 删除一个键（立即落盘）。 */
reader_err_t pal_kv_erase(const char *ns, const char *key);

/* ── 延迟提交 ──────────────────────────────────────────────────────
 *
 * bk_save_env() 是整区提交：把 ENV 区（2 x 4KB）里所有键搬到另一个扇区再
 * 擦掉旧的。写几次就耗尽空扇区，触发一次全量 GC —— 日志里那串
 * "Moved the ENV (xxx)" 就是它，34 个键逐个搬迁，合计 4 秒多。
 *
 * 批量写同一个逻辑对象时（最近文件列表、书签、字体设置），应该用
 * *_deferred() 写完全部键，再调一次 pal_kv_commit()：
 *   pal_kv_set_u8_deferred("recent", "count", n);
 *   pal_kv_set_blob_deferred("recent", "p00", ...);
 *   ...
 *   pal_kv_commit();          // 只整区提交这一次
 *
 * 单个键的场景继续用 pal_kv_set_*()（内部就是 deferred + commit）。 */
reader_err_t pal_kv_set_u8_deferred(const char *ns, const char *key, uint8_t value);
reader_err_t pal_kv_set_blob_deferred(const char *ns, const char *key,
                                      const void *data, size_t size);
reader_err_t pal_kv_erase_deferred(const char *ns, const char *key);

/** 把累积的改动一次性提交。没有改动时不碰 flash，可无条件调用。 */
reader_err_t pal_kv_commit(void);

#ifdef __cplusplus
}
#endif
