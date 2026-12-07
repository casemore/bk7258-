// Copyright 2020-2021 Beken
#include "pal_kv.h"

#include <os/os.h>
#include <os/str.h>

#include "bk_ef.h"
#include "pal_log.h"

#define TAG "pal.kv"

/* EasyFlash 的 key 长度上限；"ns.key" 的拼接必须留足空间。 */
#define PAL_KV_KEY_MAX 48

static bool s_kv_ready = false;

/* ── 延迟提交 ──────────────────────────────────────────────────────
 *
 * bk_save_env() 是整区提交：把 ENV 区（2 x 4KB）里所有键搬到另一个扇区，
 * 再擦掉旧的。EasyFlash 的 ENV 区只有 8KB，写几次就耗尽空扇区，触发一次
 * 全量 GC —— 日志里那串 "Moved the ENV (xxx)" 就是它，34 个键逐个搬迁，
 * 每个 100~130ms，合计 4 秒多。
 *
 * 而调用方常常是"一个逻辑动作写多个键"：
 *   - recent_files::write_all() 写 count + p00..p09，共 11 次；
 *   - progress::save() 在新建书目时写 count + pNN，共 2 次；
 *   - font_settings::save() 写 face + size，共 2 次。
 * 每次 set 都独立 save_env，等于把 11 次整区重写叠加起来。
 *
 * 改成：set_* 只把数据写进 EasyFlash 的内存缓冲，标记 dirty；由
 * pal_kv_commit() 统一提交一次。pal_kv_set_*_deferred() 供"批量写完再提交"
 * 的调用方使用，pal_kv_set_* 保持"立即落盘"语义（单个键的场景，行为不变）。 */
static bool s_kv_dirty = false;

static bool build_key(const char *ns, const char *key, char *out, size_t out_size)
{
    if (ns == NULL || key == NULL || out == NULL) {
        return false;
    }
    int n = os_snprintf(out, out_size, "%s.%s", ns, key);
    return (n > 0) && ((size_t)n < out_size);
}

reader_err_t pal_kv_init(void)
{
    if (s_kv_ready) {
        return READER_OK;
    }

    /* EasyFlash 在 bk_init() 里已按 easyflash_ap 分区初始化；
     * 这里只做一次可用性探测，避免重复 init。 */
    if (bk_get_env("reader.probe") == NULL) {
        /* 键不存在是正常情况：EasyFlash 已就绪且返回 NULL。 */
    }

    s_kv_ready = true;
    PAL_LOGI(TAG, "EasyFlash KV ready");
    return READER_OK;
}

reader_err_t pal_kv_get_u8(const char *ns, const char *key, uint8_t *value)
{
    if (value == NULL) {
        return READER_ERR_INVALID_ARG;
    }
    char full[PAL_KV_KEY_MAX];
    if (!build_key(ns, key, full, sizeof(full))) {
        return READER_ERR_INVALID_ARG;
    }

    uint8_t tmp = 0;
    int n = bk_get_env_enhance(full, &tmp, (int)sizeof(tmp));
    if (n != (int)sizeof(tmp)) {
        return READER_ERR_NOT_FOUND;
    }
    *value = tmp;
    return READER_OK;
}

/* 只写缓冲，不提交。成功时把 s_kv_dirty 置位。 */
reader_err_t pal_kv_set_u8_deferred(const char *ns, const char *key, uint8_t value)
{
    char full[PAL_KV_KEY_MAX];
    if (!build_key(ns, key, full, sizeof(full))) {
        return READER_ERR_INVALID_ARG;
    }
    if (bk_set_env_enhance(full, &value, (int)sizeof(value)) != 0) {
        PAL_LOGE(TAG, "set %s failed", full);
        return READER_FAIL;
    }
    s_kv_dirty = true;
    return READER_OK;
}

reader_err_t pal_kv_set_u8(const char *ns, const char *key, uint8_t value)
{
    const reader_err_t result = pal_kv_set_u8_deferred(ns, key, value);
    if (result != READER_OK) return result;
    return pal_kv_commit();
}

reader_err_t pal_kv_get_blob(const char *ns, const char *key, void *out, size_t *size)
{
    if (out == NULL || size == NULL) {
        return READER_ERR_INVALID_ARG;
    }
    char full[PAL_KV_KEY_MAX];
    if (!build_key(ns, key, full, sizeof(full))) {
        return READER_ERR_INVALID_ARG;
    }

    int n = bk_get_env_enhance(full, out, (int)*size);
    if (n <= 0) {
        return READER_ERR_NOT_FOUND;
    }
    *size = (size_t)n;
    return READER_OK;
}

/* 只写缓冲，不提交。 */
reader_err_t pal_kv_set_blob_deferred(const char *ns, const char *key,
                                      const void *data, size_t size)
{
    if (data == NULL || size == 0) {
        return READER_ERR_INVALID_ARG;
    }
    char full[PAL_KV_KEY_MAX];
    if (!build_key(ns, key, full, sizeof(full))) {
        return READER_ERR_INVALID_ARG;
    }
    if (bk_set_env_enhance(full, data, (int)size) != 0) {
        PAL_LOGE(TAG, "set blob %s (%u bytes) failed", full, (unsigned)size);
        return READER_FAIL;
    }
    s_kv_dirty = true;
    return READER_OK;
}

reader_err_t pal_kv_set_blob(const char *ns, const char *key, const void *data, size_t size)
{
    const reader_err_t result = pal_kv_set_blob_deferred(ns, key, data, size);
    if (result != READER_OK) return result;
    return pal_kv_commit();
}

reader_err_t pal_kv_erase_deferred(const char *ns, const char *key)
{
    char full[PAL_KV_KEY_MAX];
    if (!build_key(ns, key, full, sizeof(full))) {
        return READER_ERR_INVALID_ARG;
    }
    bk_set_env(full, "");
    s_kv_dirty = true;
    return READER_OK;
}

reader_err_t pal_kv_erase(const char *ns, const char *key)
{
    const reader_err_t result = pal_kv_erase_deferred(ns, key);
    if (result != READER_OK) return result;
    return pal_kv_commit();
}

/* 把缓冲里累积的改动一次性提交。没有改动时是空操作，不碰 flash ——
 * 这一点很重要：调用方可以放心地在每个逻辑保存结束时不加判断地调用。 */
reader_err_t pal_kv_commit(void)
{
    if (!s_kv_dirty) return READER_OK;
    if (bk_save_env() != 0) {
        PAL_LOGE(TAG, "save env failed");
        return READER_FAIL;
    }
    s_kv_dirty = false;
    return READER_OK;
}
