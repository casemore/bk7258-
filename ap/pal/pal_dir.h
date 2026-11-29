// Copyright 2020-2021 Beken
//
// READER PAL —— 目录枚举
//
// FatFS 返回的文件名是 OEM 代码页（本项目为 GBK）。这里按字节原样
// 交给上层，由 filename_codec 负责转换成 UTF-8 显示。

#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define PAL_DIR_NAME_MAX 256
/* 目录枚举需要保存完整路径；单个 LFN 段最长 255 字节，再留出挂载点前缀。 */
#define PAL_DIR_PATH_MAX 512

typedef struct pal_dir pal_dir_t;

typedef struct {
    char name[PAL_DIR_NAME_MAX];
    uint32_t size;
    bool is_dir;
} pal_dir_entry_t;

#include "pal_err.h"

/** 打开目录；失败返回 NULL。 */
pal_dir_t *pal_dir_open(const char *path);

/** 读取下一项；目录结束或失败返回 false。 */
bool pal_dir_read(pal_dir_t *dir, pal_dir_entry_t *entry);

void pal_dir_close(pal_dir_t *dir);

/** 创建目录（父目录必须已存在）。成功返回 READER_OK。 */
reader_err_t pal_dir_mkdir(const char *path);

/** 删除空目录。成功返回 READER_OK；非空/失败返回 READER_FAIL。 */
reader_err_t pal_dir_remove(const char *path);

#ifdef __cplusplus
}
#endif
