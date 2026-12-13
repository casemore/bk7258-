// AP 侧 reader_ctrl IPC 通道：接收 CP 串口转发的阅读器调试命令。
//
// 背景：v3.0.1 SMP 里 CP 的 `ap_cmd` 转发在这块板上没有回显（AP shell
// 收不到命令），所以改走 SDK 的 bk_api_ipc：CP 的 reader_ipc_cli.c 用
// 同名通道发送，回调在本文件的 AP IPC 线程里执行。
//
// 重要：回调里**不能**直接跑 reader_ui_inject()。IPC 线程的栈只有
// 2048 字节（bk_ipc_core_init 里 rtos_create_thread(..., 2048, ...)），
// 而一次 UI 动作会走的调用链是
//     dispatch -> Browser::refresh -> readdir -> FatFS -> disk_read -> 渲染/刷屏
// SD 挂载后实测直接 STKOF（PC=0xa5a5a5a5）。所以这里只做解析 + 入队，
// 真正的执行放在栈 8 KB 的 reader cmd 任务里，也顺带把 IPC 线程从
// 1.7 s 的刷屏调用里解放出来。
//
// 命令是 CP 侧校验过的短字符串（"up"/"down"/...），带结尾 '\0'。
// payload 在 CP 的内存里，AP 通过共享总线直接读，回调里先拷出来再处理。
//
// 与 reader_cli.c 的关系：那条路径（AP 自己的 CLI）在当前固件里够不到，
// 保留它用于以后 AP shell 可用时调试；这里的 IPC 路径是实际可用入口。

#include <stdint.h>
#include <stdlib.h>   /* strtol */
#include <string.h>

#include <os/os.h>
#include <common/bk_err.h>
#include <components/log.h>

#include "bk_api_ipc.h"
#include "reader_ui_bridge.h"

#define TAG "reader.ipc"

#define READER_IPC_CMD_LEN     16
#define READER_IPC_TASK_STACK  8192
#define READER_IPC_TASK_PRIO   5
#define READER_IPC_QUEUE_LEN   8

typedef enum {
    READER_IPC_UP = 0,
    READER_IPC_DOWN,
    READER_IPC_OK,
    READER_IPC_BACK,
    READER_IPC_DOUBLE,
    READER_IPC_STATE,
    READER_IPC_DIR,
    READER_IPC_AA_ON,
    READER_IPC_AA_OFF,
    READER_IPC_BAT_REPORT,
    READER_IPC_BAT_RESET,
    READER_IPC_BAT_CALIBRATE,   /* 参数放在 s_calib_mv */
    READER_IPC_COUNT,
} reader_ipc_cmd_t;

/* READER_IPC_BAT_CALIBRATE 的数值参数。单生产者/单消费者，用 volatile
 * 够用：命令入队后才写这里，消费时才读。 */
static volatile uint16_t s_calib_mv;

/* 单生产者（IPC 线程）/单消费者（reader cmd 任务）环形队列。 */
static volatile uint8_t s_queue[READER_IPC_QUEUE_LEN];
static volatile unsigned s_head;
static volatile unsigned s_tail;

static beken_semaphore_t s_wakeup;
static beken_thread_t s_task;

/* 「灰度抗锯齿」开关（app.cpp 里的 C 接口）。开启时分配 TextAA 的 13 个平面
 * （624 KB）+ UI 灰阶层（96 KB），放在这个 8 KB 栈的任务里做，不能在 IPC
 * 回调线程里做。 */
int reader_app_set_aa(int enabled);

/* 电池（app.cpp 里的 C 接口）。 */
int reader_app_battery_calibrate(int actual_mv);
int reader_app_battery_reset_calibration(void);
void reader_app_battery_report(void);

static void reader_ipc_execute(reader_ipc_cmd_t cmd)
{
    switch (cmd) {
    case READER_IPC_UP:     reader_ui_inject(READER_UI_UP); break;
    case READER_IPC_DOWN:   reader_ui_inject(READER_UI_DOWN); break;
    case READER_IPC_OK:     reader_ui_inject(READER_UI_OK); break;
    case READER_IPC_BACK:   reader_ui_inject(READER_UI_BACK); break;
    case READER_IPC_DOUBLE: reader_ui_inject(READER_UI_DOUBLE); break;
    case READER_IPC_STATE:  reader_ui_dump_state(); break;
    case READER_IPC_DIR:    reader_ui_rescan(); break;
    case READER_IPC_BAT_REPORT:
        reader_app_battery_report();
        break;
    case READER_IPC_BAT_RESET:
        if (reader_app_battery_reset_calibration() == 0) {
            BK_LOGI(TAG, "battery calibration reset\r\n");
        } else {
            BK_LOGE(TAG, "battery calibration reset failed\r\n");
        }
        break;
    case READER_IPC_BAT_CALIBRATE:
        if (reader_app_battery_calibrate((int)s_calib_mv) == 0) {
            BK_LOGI(TAG, "battery calibrated to %umV\r\n", (unsigned)s_calib_mv);
        } else {
            BK_LOGE(TAG, "battery calibration failed\r\n");
        }
        break;
    case READER_IPC_AA_ON:
        if (reader_app_set_aa(1) == 0) {
            BK_LOGI(TAG, "aa on\r\n");
        } else {
            BK_LOGE(TAG, "aa on failed (allocation?)\r\n");
        }
        break;
    case READER_IPC_AA_OFF:
        reader_app_set_aa(0);
        BK_LOGI(TAG, "aa off\r\n");
        break;
    default: break;
    }
}

static void reader_ipc_task(void *arg)
{
    (void)arg;

    for (;;) {
        rtos_get_semaphore(&s_wakeup, BEKEN_WAIT_FOREVER);

        while (s_tail != s_head) {
            const uint8_t cmd = s_queue[s_tail];
            s_tail = (s_tail + 1) % READER_IPC_QUEUE_LEN;

            if (cmd < READER_IPC_COUNT) {
                reader_ipc_execute((reader_ipc_cmd_t)cmd);
            }
        }
    }
}

static void reader_ipc_post(uint8_t cmd)
{
    const unsigned next = (s_head + 1) % READER_IPC_QUEUE_LEN;

    if (next == s_tail) {
        BK_LOGW(TAG, "command queue full, drop %u\r\n", cmd);
        return;
    }

    s_queue[s_head] = cmd;
    s_head = next;
    rtos_set_semaphore(&s_wakeup);
}

static uint32_t reader_ipc_rx_cb(uint8_t *data, uint32_t size, void *param,
                                 ipc_obj_t ipc_obj)
{
    (void)param;
    (void)ipc_obj;

    if (data == NULL || size == 0) {
        return BK_FAIL;
    }

    char cmd[READER_IPC_CMD_LEN];
    uint32_t n = size < (READER_IPC_CMD_LEN - 1) ? size : (READER_IPC_CMD_LEN - 1);
    memcpy(cmd, data, n);
    cmd[n] = '\0';

    if (strcmp(cmd, "up") == 0) {
        reader_ipc_post(READER_IPC_UP);
    } else if (strcmp(cmd, "down") == 0) {
        reader_ipc_post(READER_IPC_DOWN);
    } else if (strcmp(cmd, "ok") == 0) {
        reader_ipc_post(READER_IPC_OK);
    } else if (strcmp(cmd, "back") == 0) {
        reader_ipc_post(READER_IPC_BACK);
    } else if (strcmp(cmd, "double") == 0) {
        reader_ipc_post(READER_IPC_DOUBLE);
    } else if (strcmp(cmd, "state") == 0) {
        reader_ipc_post(READER_IPC_STATE);
    } else if (strcmp(cmd, "dir") == 0) {
        reader_ipc_post(READER_IPC_DIR);
    } else if (strcmp(cmd, "aa_on") == 0) {
        reader_ipc_post(READER_IPC_AA_ON);
    } else if (strcmp(cmd, "aa_off") == 0) {
        reader_ipc_post(READER_IPC_AA_OFF);
    } else if (strcmp(cmd, "bat") == 0) {
        reader_ipc_post(READER_IPC_BAT_REPORT);
    } else if (strcmp(cmd, "batcal:reset") == 0) {
        reader_ipc_post(READER_IPC_BAT_RESET);
    } else if (strncmp(cmd, "batcal:", 7) == 0) {
        /* CP 侧已经校验过是 2000..5000 的十进制数字。 */
        const long mv = strtol(cmd + 7, NULL, 10);
        if (mv >= 2000 && mv <= 5000) {
            s_calib_mv = (uint16_t)mv;
            reader_ipc_post(READER_IPC_BAT_CALIBRATE);
        } else {
            BK_LOGW(TAG, "batcal out of range: %ld\r\n", mv);
            return BK_FAIL;
        }
    } else {
        BK_LOGW(TAG, "unknown cmd: %s\r\n", cmd);
        return BK_FAIL;
    }

    return BK_OK;
}

/* 名字必须与 CP 侧注册的通道一致（同为 "reader_ctrl"）。 */
BK_IPC_CHANNEL_REGISTER(reader_ctrl, IPC_ROUTE_CPU0_CPU1, reader_ipc_rx_cb, NULL, NULL);

/* 本文件没有任何被外部引用的符号；静态库链接时会被整个丢掉，注册也就
 * 不会进 ipc_chan_reg 段。ap_main.c 调用一次这个初始化把对象拉进来，
 * 顺便确认通道确实在 bk_ipc_init() 时注册成功，并起命令执行任务。 */
int reader_ipc_init(void)
{
    if (reader_ctrl == NULL) {
        BK_LOGE(TAG, "reader_ctrl not registered\r\n");
        return -1;
    }

    if (rtos_init_semaphore(&s_wakeup, 1) != BK_OK) {
        BK_LOGE(TAG, "create semaphore failed\r\n");
        return -1;
    }

    if (rtos_create_thread(&s_task, READER_IPC_TASK_PRIO, "reader cmd",
                           reader_ipc_task, READER_IPC_TASK_STACK, NULL) != BK_OK) {
        BK_LOGE(TAG, "create command task failed\r\n");
        return -1;
    }

    return 0;
}
