// Copyright 2020-2021 Beken
//
// READER PAL —— WiFi SoftAP
//
// 只暴露 reader/ 需要的 AP 生命周期和只读状态。所有 bk_wifi_* /
// bk_netif_* 调用都收在 pal_wifi.c 里，平台无关代码不 include SDK 头。

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "pal_err.h"

#ifdef __cplusplus
extern "C" {
#endif

/**
 * 配置并启动 SoftAP。
 *
 * @param ssid      SSID（1..32 字节）
 * @param password  密码；NULL 或空串表示开放网络，否则至少 8 字节
 * @param channel   信道，0 表示由驱动选择
 * @return READER_OK 或错误码
 */
reader_err_t pal_wifi_ap_start(const char *ssid, const char *password, uint8_t channel);

/** 停止 SoftAP（WiFi 驱动保持初始化状态，可再次启动）。 */
reader_err_t pal_wifi_ap_stop(void);

/** 读取 AP 侧 IPv4 地址；成功返回 true 并写入 out。 */
bool pal_wifi_ap_get_ip(char *out, size_t out_len);

/** 读取 AP MAC 地址（6 字节）。 */
bool pal_wifi_ap_get_mac(uint8_t mac[6]);

/**
 * 是否在起 AP 前打开 40 MHz 带宽能力（2.4G 有效）。
 *
 * 默认 0：先用默认带宽跑一次实测。BK7258 的 AP 配置结构体里没有带宽字段，
 * 带宽由 WiFi 核的能力项 WIFI_CAPA_ID_B40_EN 决定，默认值在闭源驱动里，
 * 工程源码看不到。改 1（或在 CMakeLists 里 -D 覆盖）后重新编译即可启用；
 * 40 MHz 会占两个信道，2.4G 拥挤时可能反而更慢，所以按实测结果再定。
 */
#ifndef READER_WIFI_AP_40MHZ
#define READER_WIFI_AP_40MHZ 0
#endif

#ifdef __cplusplus
}
#endif
