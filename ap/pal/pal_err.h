// Copyright 2020-2021 Beken
//
// READER PAL —— 错误码抽象
//
// 移植自 ESP-IDF 的 esp_err_t。整个 reader/ 目录只通过这里返回错误，
// 使得同一份源码可以同时在 BK7258 固件和宿主机（g++ 单测）上编译。

#pragma once

#ifdef __cplusplus
extern "C" {
#endif

typedef int reader_err_t;

#define READER_OK                     0
#define READER_FAIL                  (-1)
#define READER_ERR_NO_MEM            (-2)
#define READER_ERR_INVALID_ARG       (-3)
#define READER_ERR_INVALID_STATE     (-4)
#define READER_ERR_INVALID_SIZE      (-5)
#define READER_ERR_INVALID_CRC       (-6)
#define READER_ERR_TIMEOUT           (-7)
#define READER_ERR_NOT_FOUND         (-8)
#define READER_ERR_NOT_SUPPORTED     (-9)
#define READER_ERR_NOT_FINISHED      (-10)

const char *reader_err_name(reader_err_t err);

#ifdef __cplusplus
}
#endif
