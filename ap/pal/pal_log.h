// Copyright 2020-2021 Beken
//
// READER PAL —— 日志抽象
//
// ESP 侧的 ESP_LOGI/W/E 在 BK 上映射到 BK_LOGI/W/E。
// 两个平台差异需要在这里吸收掉：
//   1. BK 的 tag 参数类型是 char*（bk_printf_ext），而 reader/ 里用的是
//      constexpr char TAG[]（const char*），直接传会 -fpermissive 报错。
//   2. BK 的日志不会自动换行，需要显式 CRLF。

#pragma once

#include <components/log.h>

/* 统一的行尾；调用方写 PAL_LOGI(TAG, "x=%d" PAL_EOL, x) */
#define PAL_EOL "\r\n"

/* const char* -> char* ：只用于日志 tag，不会写入。 */
#define PAL_TAG(tag) ((char *)(tag))

#define PAL_LOGE(tag, fmt, ...) BK_LOGE(PAL_TAG(tag), fmt PAL_EOL, ##__VA_ARGS__)
#define PAL_LOGW(tag, fmt, ...) BK_LOGW(PAL_TAG(tag), fmt PAL_EOL, ##__VA_ARGS__)
#define PAL_LOGI(tag, fmt, ...) BK_LOGI(PAL_TAG(tag), fmt PAL_EOL, ##__VA_ARGS__)
#define PAL_LOGD(tag, fmt, ...) BK_LOGD(PAL_TAG(tag), fmt PAL_EOL, ##__VA_ARGS__)
#define PAL_LOGV(tag, fmt, ...) BK_LOGV(PAL_TAG(tag), fmt PAL_EOL, ##__VA_ARGS__)
