// Copyright 2020-2021 Beken
//
// READER PAL —— TCP socket（lwIP）
//
// 只提供 HTTP 服务所需的最小面：监听 / 接受 / 收 / 发 / 关闭。
// reader/ 里的 HTTP 实现不直接 include lwip 头。

#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "pal_err.h"

#ifdef __cplusplus
extern "C" {
#endif

typedef int pal_net_fd_t;
#define PAL_NET_INVALID_FD (-1)

/* LWIP_NETCONN_SEM_PER_THREAD=1：每个使用 socket 的任务在开始/结束时调用。 */
void pal_net_thread_init(void);
void pal_net_thread_cleanup(void);

/** 在 0.0.0.0:port 监听；失败返回 PAL_NET_INVALID_FD。 */
pal_net_fd_t pal_net_tcp_listen(uint16_t port);

/**
 * 等待一个连接，最多 timeout_ms。
 * 超时/失败返回 PAL_NET_INVALID_FD；成功返回的 fd 已设置好收/发超时。
 */
pal_net_fd_t pal_net_accept(pal_net_fd_t listen_fd, uint32_t timeout_ms);

/**
 * 接收数据。
 * @return >0 实际字节数；0 对端正常关闭；<0 超时或错误
 */
int pal_net_recv(pal_net_fd_t fd, void *buf, size_t len);

/** 发送全部数据；成功返回 READER_OK。 */
reader_err_t pal_net_send_all(pal_net_fd_t fd, const void *buf, size_t len);

/** 关闭 fd。 */
void pal_net_close(pal_net_fd_t fd);

/** 唤醒阻塞在 recv 上的对端（用于停止服务）。 */
void pal_net_shutdown(pal_net_fd_t fd);

/*
 * 网络侧诊断快照。
 *
 * WiFi 传书慢的时候，"是我们读写慢"和"空口/对端慢"必须分得开：写盘耗时
 * 上层自己就能统计，接收侧只有这里能看到 pbuf 分配失败的累计次数 ——
 * lwIP 一旦分配失败就直接丢包，对端只能等 RTO 重传，拥塞窗口随即塌掉，
 * 表现就是"每次只收到几 KB、几十上百毫秒才来一批"。
 *
 * 注意：API 里 `bk_wifi_ap_get_sta_list()` 只声明未实现（预编译的 WiFi 库
 * 里没有该符号），所以这里取不到 RSSI，空口质量只能靠外部手段判断。
 */
typedef struct {
    uint32_t mem_err;   /**< lwIP 累计分配失败次数（三种原因之和） */
    uint32_t rx_err;    /**< 其中 RX 额度（MEM_MAX_RX_SIZE）拒绝的次数 */
    uint32_t tx_err;    /**< 其中 TX 额度（MEM_MAX_TX_SIZE）拒绝的次数 */
    uint32_t used;      /**< 当前 lwIP 已记账字节数（上限 MEM_SIZE） */
    uint32_t rx_used;   /**< 其中 RX 部分 */
    uint32_t tx_used;   /**< 其中 TX 部分 */
    uint32_t heap_free; /**< os_malloc 堆剩余 */
    uint32_t psram_free;/**< PSRAM 堆剩余 */
} pal_net_diag_t;

/** 取一份诊断快照；失败时清零。 */
void pal_net_get_diag(pal_net_diag_t *out);

#ifdef __cplusplus
}
#endif
