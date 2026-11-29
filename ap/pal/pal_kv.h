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

/** 删除一个键。 */
reader_err_t pal_kv_erase(const char *ns, const char *key);

/** 把待写数据刷入 flash（EasyFlash 的 set_env 已自动落盘，这里保留接口语义）。 */
reader_err_t pal_kv_commit(void);

#ifdef __cplusplus
}
#endif
