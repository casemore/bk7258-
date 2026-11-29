// READER 调试用 CLI
//
// A5（触摸接入）之前，UI 完全靠串口命令驱动。这也是实机联调时
// 快速验证状态机/渲染的手段：
//
//   reader up       向上/上一项
//   reader down     向下/下一项
//   reader ok       确认
//   reader back     长按确认（返回上一层）
//   reader double   双击确认
//   reader state    打印当前状态
//   reader dir      重新扫描 SD 根目录
//
// 注意：这些命令是**调试后门**，不进产品 UI。

#include <components/log.h>
#include <os/str.h>

#include "cli.h"

#include "app.h"
#include "reader_ui_bridge.h"

#define TAG "reader.cli"

static void reader_cli_help(void)
{
    BK_LOGI(TAG, "reader up|down|ok|back|double|state|dir\r\n");
}

static void reader_cli_cmd(char *pcWriteBuffer, int xWriteBufferLen, int argc, char **argv)
{
    (void)pcWriteBuffer;
    (void)xWriteBufferLen;

    if (argc < 2) {
        reader_cli_help();
        return;
    }

    const char *cmd = argv[1];
    if (os_strcmp(cmd, "up") == 0) {
        reader_ui_inject(READER_UI_UP);
    } else if (os_strcmp(cmd, "down") == 0) {
        reader_ui_inject(READER_UI_DOWN);
    } else if (os_strcmp(cmd, "ok") == 0) {
        reader_ui_inject(READER_UI_OK);
    } else if (os_strcmp(cmd, "back") == 0) {
        reader_ui_inject(READER_UI_BACK);
    } else if (os_strcmp(cmd, "double") == 0) {
        reader_ui_inject(READER_UI_DOUBLE);
    } else if (os_strcmp(cmd, "state") == 0) {
        reader_ui_dump_state();
    } else if (os_strcmp(cmd, "dir") == 0) {
        reader_ui_rescan();
    } else {
        reader_cli_help();
    }
}

#define READER_CMD_CNT (sizeof(s_reader_commands) / sizeof(struct cli_command))

static const struct cli_command s_reader_commands[] = {
    {"reader", "reader CLI for UI debugging", reader_cli_cmd},
};

int reader_cli_init(void)
{
    return cli_register_commands(s_reader_commands, READER_CMD_CNT);
}
