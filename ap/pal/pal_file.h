// Copyright 2020-2021 Beken
//
// READER PAL —— 文件 I/O
//
// ESP 侧 txt_reader 用 FILE* + fseeko/ftello。Beken 的 bk_vfs 是 fd + lseek 语义，
// newlib 的 FILE* 在 SDK 里被 -nostdlib 去掉了一部分能力，也没有 fseeko。
// 这里用一个极薄的包装，让上层代码保持"打开/定位/读"的写法。

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "pal_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef struct pal_file pal_file_t;

/** 以只读方式打开；失败返回 NULL。 */
pal_file_t *pal_file_open_read(const char *path);

/** 以"写+创建+截断"方式打开；失败返回 NULL。 */
pal_file_t *pal_file_open_write(const char *path);

/** 关闭；成功返回 READER_OK。会 flush 并 fsync。 */
reader_err_t pal_file_close(pal_file_t *file);

/** 文件大小；失败返回 -1。 */
int64_t pal_file_size(pal_file_t *file);

/** 绝对定位；成功返回 READER_OK。 */
reader_err_t pal_file_seek(pal_file_t *file, uint64_t offset);

/** 读取，短读正常返回已读字节数。 */
size_t pal_file_read(pal_file_t *file, void *buf, size_t count);

/** 写入，返回实际写入字节数。 */
size_t pal_file_write(pal_file_t *file, const void *buf, size_t count);

/*** 一次性读满指定长度：返回 true 表示全部读到。 */
int pal_file_read_exact(pal_file_t *file, void *buf, size_t count);

/**
 * 调整文件长度（可直接当"预分配"用）。
 *
 * size > 当前长度时，FatFS 走 f_expand()：一次性向空闲簇表申请一整段
 * **连续**簇，并把 fsize 改成 size。之后按顺序写数据时 f_write 不再需要
 * 分配簇，也就不会在数据流里插入 FAT 写。
 *
 * 这一点对本项目的 WiFi 传书是决定性的：数据写与 FAT 写交替会让 Beken
 * SDIO 每次都判定"非连续传输"，每写一个簇就发一次 CMD12 停传输，而这颗
 * 卡的 CMD12 要几十毫秒，实测吞吐被压到 200 KB/s 量级。
 *
 * 调用方负责在写完后把长度改回真实字节数（size 更小时走 f_truncate）。
 *
 * ★ 缩小时必须先 pal_file_sync()：`bk_vfs_ftruncate` 是按目录项里的
 *   st_size 判断"该扩还是该缩"的，而目录项只有 f_sync 时才更新。不先
 *   sync，它看到的仍是 0 字节，于是又去 f_expand 一个空文件之外的长度，
 *   被 FatFS 直接拒掉（FR_DENIED），文件就白写了。
 *
 * 注意：底层实现会移动文件指针，调用后需要用 pal_file_seek() 复位。
 *
 * @return READER_OK；失败返回 READER_FAIL（卡上找不到足够大的连续区间）。
 */
reader_err_t pal_file_resize(pal_file_t *file, uint64_t size);

/** flush 并把目录项（含当前长度）写回卡上。 */
reader_err_t pal_file_sync(pal_file_t *file);

/** 重命名/移动（FatFS 下同分区原子 rename）。 */
reader_err_t pal_file_rename(const char *from, const char *to);

/** 删除文件。 */
reader_err_t pal_file_remove(const char *path);

/** 文件是否存在（目录也算存在）。 */
bool pal_file_exists(const char *path);

/** stat 结果；目录的 size 通常为 0。 */
typedef struct {
    uint64_t size;
    bool is_dir;
} pal_stat_t;

/**
 * 查询路径信息。
 * @return READER_OK；路径不存在返回 READER_ERR_NOT_FOUND，其它错误 READER_FAIL。
 */
reader_err_t pal_file_stat(const char *path, pal_stat_t *out);

#ifdef __cplusplus
}
#endif
