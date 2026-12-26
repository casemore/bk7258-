// Copyright 2020-2021 Beken
#include "pal_rtos.h"

#include <os/os.h>

#include "pal_log.h"

#define TAG "pal.rtos"

int reader_task_create_on_core(int core, reader_task_fn_t fn, const char *name,
                            uint32_t stack_bytes, void *arg, int priority)
{
    if (fn == NULL) {
        return -1;
    }
    beken_thread_t thread = NULL;
    bk_err_t ret;

    /* core 0/1 与 ESP 的 pinned core 编号一致 */
    if (core == 0) {
        ret = rtos_core0_create_thread(&thread, (uint8_t)priority, name,
                                       (beken_thread_function_t)fn, stack_bytes, arg);
    } else {
        ret = rtos_core1_create_thread(&thread, (uint8_t)priority, name,
                                       (beken_thread_function_t)fn, stack_bytes, arg);
    }

    if (ret != kNoErr) {
        PAL_LOGE(TAG, "create task %s on core %d failed: %d", name, core, ret);
        return -1;
    }
    return 0;
}

int reader_task_create(reader_task_fn_t fn, const char *name,
                    uint32_t stack_bytes, void *arg, int priority)
{
    if (fn == NULL) {
        return -1;
    }
    beken_thread_t thread = NULL;
    bk_err_t ret = rtos_create_thread(&thread, (uint8_t)priority, name,
                                      (beken_thread_function_t)fn, stack_bytes, arg);
    if (ret != kNoErr) {
        PAL_LOGE(TAG, "create task %s failed: %d", name, ret);
        return -1;
    }
    return 0;
}

void reader_task_delete_self(void)
{
    rtos_delete_thread(NULL);
}

int reader_current_core(void)
{
    /* rtos_get_core_id() 返回 1 或 2（CPU_ID_OFFSET=1），归一化为 0/1 */
    int id = rtos_get_core_id();
    return (id > 0) ? (id - 1) : 0;
}

/* ---------------- 队列 ---------------- */

reader_queue_t reader_queue_create(uint32_t depth, uint32_t item_size)
{
    if (depth == 0 || depth > PAL_QUEUE_MAX_DEPTH || item_size == 0) {
        PAL_LOGE(TAG, "queue_create: bad args depth=%u item=%u",
                 (unsigned)depth, (unsigned)item_size);
        return NULL;
    }

    /* BK SMP 的 rtos_init_queue 按消息大小、消息数的顺序调用。
     * FreeRTOS 在队列内部按值复制，生产者和消费者无需共享槽位。 */
    beken_queue_t queue = NULL;
    if (item_size > UINT32_MAX / depth ||
        rtos_init_queue(&queue, "reader_q", item_size, depth) != kNoErr) {
        return NULL;
    }
    return (reader_queue_t)queue;
}

void reader_queue_delete(reader_queue_t queue)
{
    if (queue != NULL) {
        beken_queue_t q = (beken_queue_t)queue;
        rtos_deinit_queue(&q);
    }
}

bool reader_queue_send(reader_queue_t queue, const void *item, uint32_t wait_ms)
{
    if (queue == NULL || item == NULL) return false;
    beken_queue_t q = (beken_queue_t)queue;
    uint32_t timeout = (wait_ms == PAL_WAIT_FOREVER) ? BEKEN_WAIT_FOREVER : wait_ms;
    return rtos_push_to_queue(&q, (void *)item, timeout) == kNoErr;
}

bool reader_queue_recv(reader_queue_t queue, void *item, uint32_t wait_ms)
{
    if (queue == NULL || item == NULL) return false;
    beken_queue_t q = (beken_queue_t)queue;
    uint32_t timeout = (wait_ms == PAL_WAIT_FOREVER) ? BEKEN_WAIT_FOREVER : wait_ms;
    return rtos_pop_from_queue(&q, item, timeout) == kNoErr;
}

/* ---------------- 信号量 ---------------- */

reader_sem_t reader_sem_create(uint32_t initial_count)
{
    beken_semaphore_t sem = NULL;
    if (rtos_init_semaphore_ex(&sem, 1, initial_count) != kNoErr) {
        return NULL;
    }
    return (reader_sem_t)sem;
}

void reader_sem_delete(reader_sem_t sem)
{
    if (sem != NULL) {
        beken_semaphore_t s = (beken_semaphore_t)sem;
        rtos_deinit_semaphore(&s);
    }
}

bool reader_sem_take(reader_sem_t sem, uint32_t wait_ms)
{
    if (sem == NULL) {
        return false;
    }
    beken_semaphore_t s = (beken_semaphore_t)sem;
    uint32_t timeout = (wait_ms == PAL_WAIT_FOREVER) ? BEKEN_WAIT_FOREVER : wait_ms;
    return rtos_get_semaphore(&s, timeout) == kNoErr;
}

bool reader_sem_give(reader_sem_t sem)
{
    if (sem == NULL) {
        return false;
    }
    beken_semaphore_t s = (beken_semaphore_t)sem;
    return rtos_set_semaphore(&s) == kNoErr;
}

/* ---------------- 互斥量 ---------------- */

reader_mutex_t reader_mutex_create(void)
{
    beken_mutex_t m = NULL;
    if (rtos_init_mutex(&m) != kNoErr) {
        return NULL;
    }
    return (reader_mutex_t)m;
}

void reader_mutex_delete(reader_mutex_t mutex)
{
    if (mutex != NULL) {
        beken_mutex_t m = (beken_mutex_t)mutex;
        rtos_deinit_mutex(&m);
    }
}

bool reader_mutex_lock(reader_mutex_t mutex)
{
    if (mutex == NULL) {
        return false;
    }
    beken_mutex_t m = (beken_mutex_t)mutex;
    return rtos_lock_mutex(&m) == kNoErr;
}

bool reader_mutex_unlock(reader_mutex_t mutex)
{
    if (mutex == NULL) {
        return false;
    }
    beken_mutex_t m = (beken_mutex_t)mutex;
    return rtos_unlock_mutex(&m) == kNoErr;
}
