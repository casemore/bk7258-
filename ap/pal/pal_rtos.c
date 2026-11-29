// Copyright 2020-2021 Beken
#include "pal_rtos.h"

#include <os/mem.h>
#include <os/os.h>
#include <string.h>

#include "pal_log.h"

#define TAG "pal.rtos"

/* 队列/信号量的实现：Beken 的 rtos_* 接口使用 32 位消息，不支持任意 item_size。
 * 这里用 beken_queue_t 的 message 形式 + 我们自己的一段拷贝缓冲做一层封装：
 * message 里传"数据的指针"，并配一个固定大小的 mempool 存放实际数据，
 * 从而避免依赖 BK queue 的 item size 语义。 */

/* PAL_QUEUE_MAX_DEPTH 在 pal_rtos.h 里定义（调用方也要用同一个上限）。
 * 这里把它当作固定大小的 used[] 位图尺寸，与结构体布局绑定。 */

typedef struct {
    beken_queue_t queue;
    uint32_t      depth;
    uint32_t      item_size;
    uint8_t      *storage;      /* depth * item_size */
    uint8_t       used[PAL_QUEUE_MAX_DEPTH];
} pal_queue_obj_t;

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

    pal_queue_obj_t *obj = (pal_queue_obj_t *)os_zalloc(sizeof(pal_queue_obj_t));
    if (obj == NULL) {
        return NULL;
    }
    obj->storage = (uint8_t *)os_zalloc(depth * item_size);
    if (obj->storage == NULL) {
        os_free(obj);
        return NULL;
    }
    obj->depth = depth;
    obj->item_size = item_size;

    bk_err_t ret = rtos_init_queue(&obj->queue, "reader_q", depth, sizeof(uint32_t));
    if (ret != kNoErr) {
        os_free(obj->storage);
        os_free(obj);
        return NULL;
    }
    return (reader_queue_t)obj;
}

void reader_queue_delete(reader_queue_t queue)
{
    pal_queue_obj_t *obj = (pal_queue_obj_t *)queue;
    if (obj == NULL) {
        return;
    }
    rtos_deinit_queue(&obj->queue);
    os_free(obj->storage);
    os_free(obj);
}

static bool reader_queue_send_slot(pal_queue_obj_t *obj, const void *item)
{
    for (uint32_t i = 0; i < obj->depth; i++) {
        if (!obj->used[i]) {
            memcpy(obj->storage + i * obj->item_size, item, obj->item_size);
            obj->used[i] = 1;
            uint32_t index = i;
            if (rtos_push_to_queue(&obj->queue, &index, BEKEN_NO_WAIT) != kNoErr) {
                obj->used[i] = 0;
                return false;
            }
            return true;
        }
    }
    return false;
}

bool reader_queue_send(reader_queue_t queue, const void *item, uint32_t wait_ms)
{
    pal_queue_obj_t *obj = (pal_queue_obj_t *)queue;
    if (obj == NULL || item == NULL) {
        return false;
    }

    if (reader_queue_send_slot(obj, item)) {
        return true;
    }
    if (wait_ms == PAL_NO_WAIT) {
        return false;
    }

    /* 队列满：轮询等待（BK 的 queue 没有超时发送接口） */
    uint32_t waited = 0;
    while (reader_queue_send_slot(obj, item) == false) {
        if (wait_ms != PAL_WAIT_FOREVER && waited >= wait_ms) {
            return false;
        }
        rtos_delay_milliseconds(1);
        waited++;
    }
    return true;
}

bool reader_queue_recv(reader_queue_t queue, void *item, uint32_t wait_ms)
{
    pal_queue_obj_t *obj = (pal_queue_obj_t *)queue;
    if (obj == NULL || item == NULL) {
        return false;
    }

    uint32_t timeout = (wait_ms == PAL_WAIT_FOREVER) ? BEKEN_WAIT_FOREVER : wait_ms;
    uint32_t index = 0;
    if (rtos_pop_from_queue(&obj->queue, &index, timeout) != kNoErr) {
        return false;
    }
    if (index >= obj->depth) {
        return false;
    }
    memcpy(item, obj->storage + index * obj->item_size, obj->item_size);
    obj->used[index] = 0;
    return true;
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
