// Copyright 2020-2021 Beken
#include "pal_mem.h"

#include <os/mem.h>
#include <os/os.h>

#include "pal_log.h"

#define TAG "pal.mem"

static pal_reclaim_hook_t s_reclaim_hook = NULL;

void pal_set_psram_reclaim_hook(pal_reclaim_hook_t hook)
{
    s_reclaim_hook = hook;
}

void *pal_psram_zalloc(size_t size)
{
    return psram_zalloc(size);
}

void *pal_psram_malloc(size_t size)
{
    void *p = psram_malloc(size);
    if (p == NULL && s_reclaim_hook != NULL) {
        PAL_LOGW(TAG, "psram_malloc(%u) failed, running reclaim hook", (unsigned)size);
        pal_reclaim_hook_t hook = s_reclaim_hook;
        s_reclaim_hook = NULL;   /* 防止递归 */
        hook();
        s_reclaim_hook = hook;
        p = psram_malloc(size);
    }
    return p;
}

void pal_psram_free(void *ptr)
{
    if (ptr != NULL) {
        os_free(ptr);
    }
}

void *pal_internal_malloc(size_t size)
{
    return os_malloc(size);
}

void *pal_internal_zalloc(size_t size)
{
    return os_zalloc(size);
}

void pal_internal_free(void *ptr)
{
    if (ptr != NULL) {
        os_free(ptr);
    }
}

size_t pal_psram_free_size(void)
{
    return rtos_get_psram_free_heap_size();
}

/* Beken 没有暴露"最大连续块"接口，退化为总量：
 * 判断碎片时应结合 CheckBlockSizeValid() 使用。 */
size_t pal_psram_largest_free_block(void)
{
    return rtos_get_psram_free_heap_size();
}

size_t pal_internal_free_size(void)
{
    return rtos_get_free_heap_size();
}

size_t pal_internal_largest_free_block(void)
{
    return rtos_get_free_heap_size();
}
