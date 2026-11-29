// Copyright 2020-2021 Beken
//
// READER PAL —— 内存抽象
//
// ESP:  heap_caps_malloc(size, MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT)
// BK :  psram_malloc(size)
// ESP:  heap_caps_malloc(size, MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT)
// BK :  os_malloc(size)
//
// 额外提供 PSRAM 回收钩子：ESP 版用它解决"字体加载失败但 PSRAM 总量够"
// 的碎片问题（先释放灰度影/阅读帧再重试）。BK 侧同样适用。

#pragma once

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

void *pal_psram_malloc(size_t size);
void *pal_psram_zalloc(size_t size);
void  pal_psram_free(void *ptr);

void *pal_internal_malloc(size_t size);
void *pal_internal_zalloc(size_t size);
void  pal_internal_free(void *ptr);

size_t pal_psram_free_size(void);
size_t pal_psram_largest_free_block(void);
size_t pal_internal_free_size(void);
size_t pal_internal_largest_free_block(void);

/* 当 PSRAM 分配失败时调用一次，调用方应释放可回收的大块内存后重试。 */
typedef void (*pal_reclaim_hook_t)(void);
void pal_set_psram_reclaim_hook(pal_reclaim_hook_t hook);

#ifdef __cplusplus
}
#endif
