// 宿主机上编译 SDK 的 ffunicode.c 时会 include 到它（FatFs → ffconf.h）。
//
// 只提供最容易缺的几个类型：ff.h 的 FF_SYNC_t 默认是 SemaphoreHandle_t，
// 而宿主机没有 FreeRTOS。真正的固件构建走 SDK 自己的头，不会用到这份。
#pragma once

#include <stddef.h>
#include <stdint.h>
#include <string.h>

#define CONFIG_FREERTOS 0

typedef void *SemaphoreHandle_t;
typedef void *QueueHandle_t;
typedef void *TaskHandle_t;