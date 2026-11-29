// Copyright 2020-2021 Beken
//
// READER PAL —— WiFi SoftAP 实现（Armino / BK7258）
//
// ESP 版的 esp_wifi_set_mode(WIFI_MODE_AP) + esp_wifi_set_config 对应：
//   bk_wifi_ap_set_config() + bk_wifi_ap_start()
// AP 的 IP 由 bk_wifi_ap_set_config() 内部写入 (WLAN_DEFAULT_IP,
// 192.168.188.1)；bk_wifi_ap_start() 会调用 uap_ip_start() 并拉起 DHCP
// server，因此这里不需要额外配置 netif。

#include "pal_wifi.h"

#include <common/bk_err.h>
#include <components/netif.h>
#include <modules/wifi.h>
#include <os/str.h>
#include <string.h>

#include "pal_log.h"

#define TAG "pal.wifi"

reader_err_t pal_wifi_ap_start(const char *ssid, const char *password, uint8_t channel)
{
    if (ssid == NULL || ssid[0] == '\0') {
        return READER_ERR_INVALID_ARG;
    }

    wifi_ap_config_t config = WIFI_DEFAULT_AP_CONFIG();
    os_strncpy(config.ssid, ssid, sizeof(config.ssid) - 1);
    config.ssid[sizeof(config.ssid) - 1] = '\0';

    if (password != NULL && password[0] != '\0') {
        const size_t len = strlen(password);
        if (len < 8 || len > sizeof(config.password) - 1) {
            PAL_LOGE(TAG, "invalid AP password length: %u", (unsigned)len);
            return READER_ERR_INVALID_ARG;
        }
        os_strncpy(config.password, password, sizeof(config.password) - 1);
        config.password[sizeof(config.password) - 1] = '\0';
        config.security = WIFI_SECURITY_WPA2_MIXED;
    } else {
        config.password[0] = '\0';
        config.security = WIFI_SECURITY_NONE;
    }

    config.channel = channel;
    config.max_con = 1;  /* 传书只需要一个手机客户端 */

#if READER_WIFI_AP_40MHZ
    /* 带宽不是 AP 配置结构体的字段，而是 WiFi 核的能力项（闭源驱动里，
     * 默认值看不到）。要确认当前是 20 还是 40 MHz，只能靠实测吞吐判断。 */
    {
        const bk_err_t capa = bk_wifi_capa_config(WIFI_CAPA_ID_B40_EN, 1);
        if (capa != BK_OK) {
            PAL_LOGW(TAG, "cannot enable 40MHz capability: %d", capa);
        } else {
            PAL_LOGI(TAG, "Wi-Fi 40MHz capability enabled");
        }
    }
#endif

    bk_err_t err = bk_wifi_ap_set_config(&config);
    if (err != BK_OK) {
        PAL_LOGE(TAG, "bk_wifi_ap_set_config failed: %d", err);
        return READER_FAIL;
    }

    err = bk_wifi_ap_start();
    if (err != BK_OK) {
        PAL_LOGE(TAG, "bk_wifi_ap_start failed: %d", err);
        return READER_FAIL;
    }

    PAL_LOGI(TAG, "SoftAP started: ssid=%s channel=%u", config.ssid,
             (unsigned)config.channel);
    return READER_OK;
}

reader_err_t pal_wifi_ap_stop(void)
{
    const bk_err_t err = bk_wifi_ap_stop();
    if (err != BK_OK) {
        PAL_LOGW(TAG, "bk_wifi_ap_stop failed: %d", err);
        return READER_FAIL;
    }
    PAL_LOGI(TAG, "SoftAP stopped");
    return READER_OK;
}

bool pal_wifi_ap_get_ip(char *out, size_t out_len)
{
    if (out == NULL || out_len == 0) {
        return false;
    }
    out[0] = '\0';

    netif_ip4_config_t config = {0};
    if (bk_netif_get_ip4_config(NETIF_IF_AP, &config) != BK_OK) {
        return false;
    }
    if (config.ip[0] == '\0') {
        return false;
    }
    os_strncpy(out, config.ip, out_len - 1);
    out[out_len - 1] = '\0';
    return true;
}

bool pal_wifi_ap_get_mac(uint8_t mac[6])
{
    if (mac == NULL) {
        return false;
    }
    if (bk_wifi_ap_get_mac(mac) != BK_OK) {
        return false;
    }
    return true;
}
