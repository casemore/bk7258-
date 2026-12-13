// CP 侧 `reader` 调试命令：把命令经 SDK IPC 转发给 AP 的阅读器 UI。
//
// 为什么需要这一层：
//   v3.0.1 SMP 里 CP 的 `ap_cmd`（把命令转发给 AP shell）在这块板上
//   发送后 AP 没有任何回显，`ap_cmd help` 也没反应，AP 的 `reader` CLI
//   因此完全够不到。SDK 自己用 bk_api_ipc 做 CPU0<->CPU1 通信
//   （cp/ 和 ap/ 各有一份 bk_api_ipc.c），这里注册一个同名通道
//   reader_ctrl：CP 发送，AP 的 reader_ipc.c 接收并注入输入事件。
//
// 用法（CP 串口控制台）：
//   n  下一页 / 下一项        p  上一页 / 上一项
//   o  确认                   b  返回（长按确认）
//   d  双击                   s  打印当前状态
//   r  重新扫描 SD 目录
//
//   旧写法 reader up|down|ok|back|double|state|dir 仍然保留（脚本兼容）。
//
// 注意：命令是**调试后门**，不进产品 UI。
//
// 发送用异步模式而不是 MIPC_CHAN_SEND_FLAG_SYNC：
//   * AP 收到后要刷墨水屏，一次刷新最多 1.7s，不能把 CP 的 shell 卡住；
//   * AP 未启动时同步发送会永久阻塞 shell（bk_ipc_send 的等待没有超时）。
// 异步模式只传指针，payload 必须活到 AP 取走，因此用静态轮转槽位。

#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>    /* snprintf */
#include <stdlib.h>   /* strtol */
#include <string.h>

#include <common/bk_err.h>
#include <components/log.h>

#include "cli.h"
#include "bk_api_ipc.h"

#define TAG "reader.cp"

BK_IPC_CHANNEL_DEF(reader_ctrl);

/* 与 ap/reader/reader_ipc.c 里的同名注册配对（名字由宏 #_channel 生成）。 */
BK_IPC_CHANNEL_REGISTER(reader_ctrl, IPC_ROUTE_CPU0_CPU1, NULL, NULL, NULL);

#define READER_IPC_PAYLOAD_LEN 16
#define READER_IPC_SLOTS       8

/* 异步发送只把指针写进信箱；轮转 8 格，正常人手输入不可能追上。
 * 真正会连续快速输入的只有脚本，8 格也足够覆盖一次投递的微秒级延迟。 */
static char s_payload[READER_IPC_SLOTS][READER_IPC_PAYLOAD_LEN];
static unsigned s_slot;

static const char *const s_actions[] = {
    "up", "down", "ok", "back", "double", "state", "dir",
    "aa_on", "aa_off",
};

/* 单字符命令 -> IPC 动作名。只在 CP 侧做映射，发给 AP 的仍然是原来的
 * 动作字符串，AP 的 reader_ipc.c 不需要改动。 */
static const struct {
    const char *name;
    const char *action;
} s_shortcuts[] = {
    {"n", "down"},
    {"p", "up"},
    {"o", "ok"},
    {"b", "back"},
    {"d", "double"},
    {"s", "state"},
    {"r", "dir"},
};

static void reader_cli_help(void)
{
    BK_LOGI(TAG, "n=next p=prev o=ok b=back d=double s=state r=rescan\r\n");
    BK_LOGI(TAG, "(long form: reader up|down|ok|back|double|state|dir)\r\n");
    BK_LOGI(TAG, "reader aa_on|aa_off  (灰度抗锯齿 = TextAA：阅读页 + UI 文字)\r\n");
}

static bool reader_cli_is_action(const char *cmd)
{
    for (unsigned i = 0; i < sizeof(s_actions) / sizeof(s_actions[0]); i++) {
        if (strcmp(cmd, s_actions[i]) == 0) {
            return true;
        }
    }
    return false;
}

static void reader_send_action(const char *action)
{
    if (reader_ctrl == NULL) {
        BK_LOGE(TAG, "reader_ctrl not registered (bk_ipc_init not run?)\r\n");
        return;
    }

    char *payload = s_payload[s_slot % READER_IPC_SLOTS];
    s_slot++;

    size_t len = strlen(action);
    if (len >= READER_IPC_PAYLOAD_LEN) {
        len = READER_IPC_PAYLOAD_LEN - 1;
    }
    memcpy(payload, action, len);
    payload[len] = '\0';

    /* 带结尾 '\0' 一起发，AP 侧直接按字符串解析。 */
    int ret = bk_ipc_send(&reader_ctrl, payload, (uint32_t)(len + 1),
                          MIPC_CHAN_SEND_FLAG_DEFAULT, NULL);
    if (ret != BK_OK) {
        BK_LOGE(TAG, "ipc send failed: %d\r\n", ret);
    }
}

static void reader_cli_cmd(char *pcWriteBuffer, int xWriteBufferLen, int argc, char **argv)
{
    (void)pcWriteBuffer;
    (void)xWriteBufferLen;

    if (argc < 2 || !reader_cli_is_action(argv[1])) {
        reader_cli_help();
        return;
    }

    reader_send_action(argv[1]);
}

/* `reader bat` / `reader batcal <mV>` / `reader batcal reset`
 *
 * 标定要带一个数字参数，而上面的通道只发固定动作名。这里把参数拼进
 * 同一个字符串（"batcal:4120"），AP 侧按前缀解析 —— 不新增通道、
 * 不改 payload 长度（16 字节足够 "batcal:reset" 和 "batcal:4120"）。
 *
 * 这样现场标定不需要重新烧固件：量完电池电压，直接在串口敲
 *   reader batcal 4120
 * 就完成了。 */
static void reader_bat_cmd(char *pcWriteBuffer, int xWriteBufferLen, int argc, char **argv)
{
    (void)pcWriteBuffer;
    (void)xWriteBufferLen;

    if (argc < 2) {
        reader_send_action("bat");
        return;
    }

    char action[READER_IPC_PAYLOAD_LEN];
    if (strcmp(argv[1], "reset") == 0) {
        snprintf(action, sizeof(action), "batcal:reset");
    } else {
        /* 只接受纯数字，避免把垃圾串送过去。 */
        char *end = NULL;
        long mv = strtol(argv[1], &end, 10);
        if (end == argv[1] || (end != NULL && *end != '\0') ||
            mv < 2000 || mv > 5000) {
            BK_LOGE(TAG, "usage: reader batcal <2000..5000 mV> | reset\r\n");
            return;
        }
        snprintf(action, sizeof(action), "batcal:%ld", mv);
    }

    reader_send_action(action);
}

/* 单字符命令共用这个处理函数；命令名就是 argv[0]。 */
static void reader_short_cmd(char *pcWriteBuffer, int xWriteBufferLen, int argc, char **argv)
{
    (void)pcWriteBuffer;
    (void)xWriteBufferLen;
    (void)argc;

    if (argv == NULL || argv[0] == NULL) {
        reader_cli_help();
        return;
    }

    for (unsigned i = 0; i < sizeof(s_shortcuts) / sizeof(s_shortcuts[0]); i++) {
        if (strcmp(argv[0], s_shortcuts[i].name) == 0) {
            reader_send_action(s_shortcuts[i].action);
            return;
        }
    }

    reader_cli_help();
}

#define READER_CMD_CNT (sizeof(s_reader_commands) / sizeof(struct cli_command))

static const struct cli_command s_reader_commands[] = {
    {"reader", "reader up|down|ok|back|double|state|dir (forwarded to AP over IPC)",
     reader_cli_cmd},
    {"reader_bat", "reader_bat [<mV>|reset] : battery voltage / field calibration",
     reader_bat_cmd},
    {"n", "reader: next page/item", reader_short_cmd},
    {"p", "reader: previous page/item", reader_short_cmd},
    {"o", "reader: confirm", reader_short_cmd},
    {"b", "reader: back (long-press confirm)", reader_short_cmd},
    {"d", "reader: double click", reader_short_cmd},
    {"s", "reader: dump state", reader_short_cmd},
    {"r", "reader: rescan SD directory", reader_short_cmd},
};

int reader_ipc_cli_init(void)
{
    return cli_register_commands(s_reader_commands, READER_CMD_CNT);
}
