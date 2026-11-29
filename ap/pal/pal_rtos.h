// Copyright 2020-2021 Beken
//
// READER PAL —— RTOS 抽象（任务 / 队列 / 信号量 / 互斥量）
//
// ESP 侧：
//   xTaskCreatePinnedToCore(fn, name, stack, arg, prio, &handle, core)
//   xQueueCreate / xQueueSend / xQueueReceive / vQueueDelete
//   xSemaphoreCreateBinary / xSemaphoreTake / xSemaphoreGive
//   xSemaphoreCreateMutex
//
// BK 侧：
//   没有 xTaskCreatePinnedToCore；用 rtos_core0_create_thread / rtos_core1_create_thread，
//   语义对应（core 0 = 第二个核，core 1 = 第一个核，与 pinned 一致）。
//
// 说明：BK 的 core_id 0/1 与 ESP 的 core 编号含义一致（都是"另一个 SMP 核"），
// 因此移植时 reader_task_create_on_core(0, ...) 的参数可以原样保留。

#pragma once

#include <stdbool.h>
#include <stdint.h>

#ifdef __cplusplus
extern "C" {
#endif

/* ---------------- 任务 ---------------- */

#define PAL_WAIT_FOREVER 0xFFFFFFFFu
#define PAL_NO_WAIT      0u

/* reader_queue_create() 允许的最大深度。超过会被拒绝（返回 NULL），
 * 因为底层用固定大小的 used[] 位图管理槽位。调用方应直接使用这个常量
 * 而不是硬编码数字，避免"参数超限 → 静默失败"这类问题。 */
#define PAL_QUEUE_MAX_DEPTH 8u

typedef void (*reader_task_fn_t)(void *arg);

/**
 * 在指定核上创建任务。
 * @param core 0 或 1（与 ESP 的 xTaskCreatePinnedToCore 语义一致）
 * @return 0 成功，非 0 失败
 */
int  reader_task_create_on_core(int core, reader_task_fn_t fn, const char *name,
                             uint32_t stack_bytes, void *arg, int priority);

/** 不限核创建任务。 */
int  reader_task_create(reader_task_fn_t fn, const char *name,
                     uint32_t stack_bytes, void *arg, int priority);

void reader_task_delete_self(void);

/** 当前任务运行在哪个核（0 或 1）。 */
int  reader_current_core(void);

/* ---------------- 队列 ---------------- */

typedef void *reader_queue_t;

reader_queue_t reader_queue_create(uint32_t depth, uint32_t item_size);
void        reader_queue_delete(reader_queue_t queue);
/** @param wait_ms PAL_WAIT_FOREVER 表示一直等 */
bool        reader_queue_send(reader_queue_t queue, const void *item, uint32_t wait_ms);
bool        reader_queue_recv(reader_queue_t queue, void *item, uint32_t wait_ms);

/* ---------------- 信号量 ---------------- */

typedef void *reader_sem_t;

reader_sem_t reader_sem_create(uint32_t initial_count);
void      reader_sem_delete(reader_sem_t sem);
bool      reader_sem_take(reader_sem_t sem, uint32_t wait_ms);
bool      reader_sem_give(reader_sem_t sem);

/* ---------------- 互斥量 ---------------- */

typedef void *reader_mutex_t;

reader_mutex_t reader_mutex_create(void);
void        reader_mutex_delete(reader_mutex_t mutex);
bool        reader_mutex_lock(reader_mutex_t mutex);
bool        reader_mutex_unlock(reader_mutex_t mutex);

#ifdef __cplusplus
}
#endif
