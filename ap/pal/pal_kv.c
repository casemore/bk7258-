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

reader_err_t pal_kv_set_u8(const char *ns, const char *key, uint8_t value)
{
    char full[PAL_KV_KEY_MAX];
    if (!build_key(ns, key, full, sizeof(full))) {
        return READER_ERR_INVALID_ARG;
    }
    if (bk_set_env_enhance(full, &value, (int)sizeof(value)) != 0) {
        PAL_LOGE(TAG, "set %s failed", full);
        return READER_FAIL;
    }
    bk_save_env();
    return READER_OK;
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

reader_err_t pal_kv_set_blob(const char *ns, const char *key, const void *data, size_t size)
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
    bk_save_env();
    return READER_OK;
}

reader_err_t pal_kv_erase(const char *ns, const char *key)
{
    char full[PAL_KV_KEY_MAX];
    if (!build_key(ns, key, full, sizeof(full))) {
        return READER_ERR_INVALID_ARG;
    }
    bk_set_env(full, "");
    bk_save_env();
    return READER_OK;
}

reader_err_t pal_kv_commit(void)
{
    bk_save_env();
    return READER_OK;
}
