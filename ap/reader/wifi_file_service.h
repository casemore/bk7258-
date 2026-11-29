// READER WiFi 传书 —— SoftAP + HTTP 服务
//
// 平台无关：只调用 pal_* / filename_codec / reader_sdcard_*。
// 生命周期由 UI 任务驱动：
//   进入 WiFiFileMgr -> start_service()
//   离开 WiFiFileMgr -> stop_service()
// 服务自己起一个独立任务处理 socket，绝不在触摸/EPD 任务里收发。

#pragma once

#include "pal/pal_err.h"

namespace reader::wifi {

struct ServiceStatus {
  bool active = false;
  bool client_connected = false;
  char ssid[33] = {};
  char password[65] = {};
  char ip[16] = {};
  char message[96] = {};
};

/**
 * 启动 SoftAP + HTTP 服务。
 * @param ssid      为空时按 MAC 生成 "BKReader-XXXX"
 * @param password  为空时使用默认密码
 */
reader_err_t start_service(const char *ssid = nullptr,
                           const char *password = nullptr);

/** 停止 HTTP 服务并关闭 SoftAP。可重复调用。 */
void stop_service(void);

bool service_active(void);

/** 线程安全地取一份状态快照。 */
void service_status(ServiceStatus *out);

/**
 * UI 轮询：状态（连接/传输进度）有变化时返回 true。
 * 只能由 UI 任务调用。
 */
bool poll_ui(void);

}  // namespace reader::wifi
