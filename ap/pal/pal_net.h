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

#ifdef __cplusplus
}
#endif
