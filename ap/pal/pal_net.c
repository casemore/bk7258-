// Copyright 2020-2021 Beken
//
// READER PAL —— TCP socket 实现（lwIP 2.1.2 / Armino）
//
// ESP 版直接用 lwip 的 socket API；BK 侧同样是 lwIP socket，所以这里
// 只做三件事：统一错误码、给 accept/recv 加超时、把 SDK 头挡在 pal 层。

#include "pal_net.h"

#include <errno.h>
#include <string.h>
#include <sys/time.h>

#include <lwip/inet.h>
#include <lwip/sockets.h>
#include <lwip/stats.h>

#include "pal_log.h"
#include "pal_mem.h"

#define TAG "pal.net"

#define PAL_NET_RECV_TIMEOUT_MS 1000
#define PAL_NET_SEND_TIMEOUT_MS 3000

void pal_net_thread_init(void)
{
    lwip_socket_thread_init();
}

void pal_net_thread_cleanup(void)
{
    lwip_socket_thread_cleanup();
}

pal_net_fd_t pal_net_tcp_listen(uint16_t port)
{
    const int fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) {
        PAL_LOGE(TAG, "socket() failed: %d", errno);
        return PAL_NET_INVALID_FD;
    }

    int reuse = 1;
    (void)setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &reuse, sizeof(reuse));

    struct sockaddr_in addr;
    memset(&addr, 0, sizeof(addr));
    addr.sin_family = AF_INET;
    addr.sin_port = htons(port);
    addr.sin_addr.s_addr = htonl(INADDR_ANY);

    if (bind(fd, (struct sockaddr *)&addr, sizeof(addr)) < 0) {
        PAL_LOGE(TAG, "bind(%u) failed: %d", (unsigned)port, errno);
        close(fd);
        return PAL_NET_INVALID_FD;
    }
    if (listen(fd, 2) < 0) {
        PAL_LOGE(TAG, "listen(%u) failed: %d", (unsigned)port, errno);
        close(fd);
        return PAL_NET_INVALID_FD;
    }
    return fd;
}

pal_net_fd_t pal_net_accept(pal_net_fd_t listen_fd, uint32_t timeout_ms)
{
    if (listen_fd < 0) {
        return PAL_NET_INVALID_FD;
    }

    fd_set read_set;
    FD_ZERO(&read_set);
    FD_SET(listen_fd, &read_set);

    struct timeval tv;
    tv.tv_sec = (long)(timeout_ms / 1000u);
    tv.tv_usec = (long)((timeout_ms % 1000u) * 1000u);

    const int ready = select(listen_fd + 1, &read_set, NULL, NULL, &tv);
    if (ready <= 0) {
        return PAL_NET_INVALID_FD;
    }

    const int fd = accept(listen_fd, NULL, NULL);
    if (fd < 0) {
        return PAL_NET_INVALID_FD;
    }

    /* recv 用 1 秒超时：上层可以周期检查停止标志；send 给足 10 秒。 */
    struct timeval recv_tv;
    recv_tv.tv_sec = PAL_NET_RECV_TIMEOUT_MS / 1000;
    recv_tv.tv_usec = (PAL_NET_RECV_TIMEOUT_MS % 1000) * 1000;
    (void)setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &recv_tv, sizeof(recv_tv));

    struct timeval send_tv;
    send_tv.tv_sec = PAL_NET_SEND_TIMEOUT_MS / 1000;
    send_tv.tv_usec = (PAL_NET_SEND_TIMEOUT_MS % 1000) * 1000;
    (void)setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &send_tv, sizeof(send_tv));

    return fd;
}

int pal_net_recv(pal_net_fd_t fd, void *buf, size_t len)
{
    if (fd < 0 || buf == NULL || len == 0) {
        return -1;
    }
    const int n = recv(fd, buf, len, 0);
    if (n > 0) {
        return n;
    }
    if (n == 0) {
        return 0;  /* 对端关闭 */
    }
    return -1;     /* EAGAIN（超时）或其它错误 */
}

reader_err_t pal_net_send_all(pal_net_fd_t fd, const void *buf, size_t len)
{
    if (fd < 0 || (buf == NULL && len != 0)) {
        return READER_ERR_INVALID_ARG;
    }

    const uint8_t *data = (const uint8_t *)buf;
    size_t sent = 0;
    while (sent < len) {
        const int n = send(fd, data + sent, len - sent, 0);
        if (n > 0) {
            sent += (size_t)n;
            continue;
        }
        if (n < 0 && errno == EINTR) {
            continue;
        }
        return READER_FAIL;
    }
    return READER_OK;
}

void pal_net_close(pal_net_fd_t fd)
{
    if (fd >= 0) {
        close(fd);
    }
}

void pal_net_shutdown(pal_net_fd_t fd)
{
    if (fd >= 0) {
        (void)shutdown(fd, SHUT_RDWR);
    }
}

void pal_net_get_diag(pal_net_diag_t *out)
{
    if (out == NULL) {
        return;
    }
    memset(out, 0, sizeof(*out));
    out->heap_free = (uint32_t)pal_internal_free_size();
    out->psram_free = (uint32_t)pal_psram_free_size();

#if LWIP_STATS && MEM_STATS
    /* err 是三个来源之和：全局预算（MEM_SIZE）、RX 额度、TX 额度，以及
     * 真正的 os_malloc 失败。只看总数分不清是哪一种，所以把 rx_err /
     * tx_err / used / rx_used / tx_used 一起拿出来。 */
    out->mem_err = (uint32_t)lwip_stats.mem.err;
#if MEM_TRX_DYNAMIC_EN
    out->rx_err = (uint32_t)lwip_stats.mem.rx_err;
    out->tx_err = (uint32_t)lwip_stats.mem.tx_err;
    out->used = (uint32_t)lwip_stats.mem.used;
    out->rx_used = (uint32_t)lwip_stats.mem.rx_used;
    out->tx_used = (uint32_t)lwip_stats.mem.tx_used;
#endif
#endif
}
