// Copyright 2020-2021 Beken
//
// READER: SD 卡挂载 / 目录枚举
//
// 移植自 /home/mixpaff/READER/main/sd_card.cpp + file_browser.cpp 的存储部分。
// ESP 侧用 esp_vfs_fat_sdmmc_mount()/sdmmc_host_init()，BK 侧统一走 bk_vfs。

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

#define READER_SD_MOUNT_POINT "/sdcard"

/** 挂载 SD 卡（幂等：已挂载时直接返回成功）。成功返回 0。 */
int reader_sdcard_mount(void);

/** 卸载 SD 卡。成功返回 0。 */
int reader_sdcard_unmount(void);

/** 当前是否已挂载。 */
bool reader_sdcard_is_mounted(void);

/** 卡容量（字节）；未挂载或读取失败返回 0。 */
uint64_t reader_sdcard_capacity_bytes(void);

/** 剩余空间（字节）；未挂载或读取失败返回 0。 */
uint64_t reader_sdcard_free_bytes(void);

/**
 * 列出目录并把名称打印到串口日志。
 * 用于 A0 阶段验证：FatFS 长文件名 / 中文名 / 子目录识别是否正常。
 *
 * @param path      目录绝对路径，例如 "/sdcard"
 * @param max_items 最多列出多少项（0 表示不限）
 * @return 列出的条目数；失败返回 -1
 */
int reader_sdcard_list(const char *path, int max_items);

#ifdef __cplusplus
}
#endif
