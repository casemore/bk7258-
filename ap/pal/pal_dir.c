// Copyright 2020-2021 Beken
//
// READER PAL —— 目录枚举实现（bk_vfs）

#include "pal_dir.h"

#include <string.h>
#include <sys/stat.h>

#include <os/mem.h>
#include <os/str.h>

#include "bk_vfs_shim.h"
#include "pal_log.h"

#define TAG "pal.dir"

struct pal_dir {
    DIR *dir;
    char path[PAL_DIR_PATH_MAX];
};

pal_dir_t *pal_dir_open(const char *path)
{
    if (path == NULL) {
        return NULL;
    }

    DIR *dir = bk_vfs_opendir(path);
    if (dir == NULL) {
        PAL_LOGW(TAG, "opendir(%s) failed", path);
        return NULL;
    }

    pal_dir_t *out = (pal_dir_t *)os_malloc(sizeof(pal_dir_t));
    if (out == NULL) {
        bk_vfs_closedir(dir);
        return NULL;
    }
    out->dir = dir;
    os_strncpy(out->path, path, sizeof(out->path) - 1);
    out->path[sizeof(out->path) - 1] = '\0';
    return out;
}

bool pal_dir_read(pal_dir_t *dir, pal_dir_entry_t *entry)
{
    if (dir == NULL || entry == NULL) {
        return false;
    }

    struct dirent *item = bk_vfs_readdir(dir->dir);
    if (item == NULL) {
        return false;
    }

    /* SDK 的 struct dirent 里 d_name 是 128 字节（bk_std_header.h 的
     * MAX_PATH_LEN），本文件的 shim 声明得更宽是为了兼容旧代码。
     * 这里显式只读 128 字节，避免越过 SDK 结构体。 */
    size_t name_len = strnlen(item->d_name, 128);
    if (name_len >= sizeof(entry->name)) name_len = sizeof(entry->name) - 1;
    memcpy(entry->name, item->d_name, name_len);
    entry->name[name_len] = '\0';

    char full[PAL_DIR_PATH_MAX + PAL_DIR_NAME_MAX + 2];
    os_snprintf(full, sizeof(full), "%s/%s", dir->path, entry->name);

    struct stat info;
    if (bk_vfs_stat(full, &info) != 0) {
        entry->size = 0;
        entry->is_dir = false;
        return true;
    }
    entry->size = (uint32_t)info.st_size;
    entry->is_dir = S_ISDIR(info.st_mode) != 0;
    return true;
}

void pal_dir_close(pal_dir_t *dir)
{
    if (dir == NULL) {
        return;
    }
    bk_vfs_closedir(dir->dir);
    os_free(dir);
}

reader_err_t pal_dir_mkdir(const char *path)
{
    if (path == NULL) {
        return READER_ERR_INVALID_ARG;
    }
    if (bk_vfs_mkdir(path, 0755) != 0) {
        PAL_LOGW(TAG, "mkdir(%s) failed", path);
        return READER_FAIL;
    }
    return READER_OK;
}

reader_err_t pal_dir_remove(const char *path)
{
    if (path == NULL) {
        return READER_ERR_INVALID_ARG;
    }
    if (bk_vfs_rmdir(path) != 0) {
        PAL_LOGW(TAG, "rmdir(%s) failed", path);
        return READER_FAIL;
    }
    return READER_OK;
}
