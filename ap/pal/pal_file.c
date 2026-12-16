// Copyright 2020-2021 Beken
#include "pal_file.h"

#include <fcntl.h>
#include <sys/stat.h>
#include <unistd.h>

#include "bk_vfs_shim.h"
#include "pal_log.h"
#include "pal_mem.h"

#define TAG "pal.file"

struct pal_file {
    int fd;
    int writable;
};

static pal_file_t *make_file(const char *path, int flags, int writable)
{
    if (path == NULL) {
        return NULL;
    }

    pal_file_t *file = (pal_file_t *)pal_internal_malloc(sizeof(pal_file_t));
    if (file == NULL) {
        return NULL;
    }

    file->fd = bk_vfs_open(path, flags);
    if (file->fd < 0) {
        PAL_LOGE(TAG, "open(%s) failed", path);
        pal_internal_free(file);
        return NULL;
    }
    file->writable = writable;
    return file;
}

pal_file_t *pal_file_open_read(const char *path)
{
    return make_file(path, O_RDONLY, 0);
}

pal_file_t *pal_file_open_write(const char *path)
{
    return make_file(path, O_WRONLY | O_CREAT | O_TRUNC, 1);
}

reader_err_t pal_file_close(pal_file_t *file)
{
    if (file == NULL) {
        return READER_ERR_INVALID_ARG;
    }

    reader_err_t result = READER_OK;
    if (file->writable) {
        /* .ridx 采用"写临时文件再 rename"的原子替换，close 前必须落盘。
         * 掉电时最坏结果是索引需要重建，原 TXT 不会被改。 */
        if (bk_vfs_fsync(file->fd) != 0) {
            PAL_LOGW(TAG, "fsync failed");
            result = READER_FAIL;
        }
    }

    bk_vfs_close(file->fd);
    pal_internal_free(file);
    return result;
}

int64_t pal_file_size(pal_file_t *file)
{
    if (file == NULL) {
        return -1;
    }
    const off_t end = bk_vfs_lseek(file->fd, 0, SEEK_END);
    if (end < 0) {
        return -1;
    }
    bk_vfs_lseek(file->fd, 0, SEEK_SET);
    return (int64_t)end;
}

reader_err_t pal_file_seek(pal_file_t *file, uint64_t offset)
{
    if (file == NULL) {
        return READER_ERR_INVALID_ARG;
    }
    return bk_vfs_lseek(file->fd, (off_t)offset, SEEK_SET) == (off_t)offset
               ? READER_OK
               : READER_FAIL;
}

size_t pal_file_read(pal_file_t *file, void *buf, size_t count)
{
    if (file == NULL || buf == NULL) {
        return 0;
    }
    const ssize_t n = bk_vfs_read(file->fd, buf, count);
    return (n > 0) ? (size_t)n : 0;
}

size_t pal_file_write(pal_file_t *file, const void *buf, size_t count)
{
    if (file == NULL || buf == NULL) {
        return 0;
    }
    const ssize_t n = bk_vfs_write(file->fd, buf, count);
    return (n > 0) ? (size_t)n : 0;
}

int pal_file_read_exact(pal_file_t *file, void *buf, size_t count)
{
    uint8_t *out = (uint8_t *)buf;
    size_t done = 0;
    while (done < count) {
        const size_t n = pal_file_read(file, out + done, count - done);
        if (n == 0) {
            return 0;
        }
        done += n;
    }
    return 1;
}

reader_err_t pal_file_resize(pal_file_t *file, uint64_t size)
{
    if (file == NULL) {
        return READER_ERR_INVALID_ARG;
    }
    /* bk_vfs_ftruncate 按"目标长度 vs 当前长度"分两种情况：
     *   更大 -> f_expand(contiguous) 预分配连续簇；
     *   更小 -> f_truncate 截断。
     * 两种情况正是这里需要的语义。 */
    if (bk_vfs_ftruncate(file->fd, (off_t)size) != 0) {
        PAL_LOGW(TAG, "resize(%llu) failed", (unsigned long long)size);
        return READER_FAIL;
    }
    return READER_OK;
}

reader_err_t pal_file_sync(pal_file_t *file)
{
    if (file == NULL) {
        return READER_ERR_INVALID_ARG;
    }
    return bk_vfs_fsync(file->fd) == 0 ? READER_OK : READER_FAIL;
}

reader_err_t pal_file_rename(const char *from, const char *to)
{
    if (from == NULL || to == NULL) {
        return READER_ERR_INVALID_ARG;
    }
    if (bk_vfs_rename(from, to) != 0) {
        PAL_LOGW(TAG, "rename(%s -> %s) failed", from, to);
        return READER_FAIL;
    }
    return READER_OK;
}

reader_err_t pal_file_remove(const char *path)
{
    if (path == NULL) {
        return READER_ERR_INVALID_ARG;
    }
    if (bk_vfs_unlink(path) != 0) {
        return READER_FAIL;
    }
    return READER_OK;
}

bool pal_file_exists(const char *path)
{
    if (path == NULL) {
        return false;
    }
    struct stat info;
    return bk_vfs_stat(path, &info) == 0;
}

reader_err_t pal_file_stat(const char *path, pal_stat_t *out)
{
    if (path == NULL || out == NULL) {
        return READER_ERR_INVALID_ARG;
    }
    struct stat info;
    if (bk_vfs_stat(path, &info) != 0) {
        return READER_ERR_NOT_FOUND;
    }
    out->size = (uint64_t)info.st_size;
    out->is_dir = (S_ISDIR(info.st_mode) != 0);
    return READER_OK;
}
