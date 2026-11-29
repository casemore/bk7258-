#include "bk_private/bk_init.h"
#include <components/system.h>
#include <os/os.h>
#include <components/shell_task.h>
#include <modules/pm.h>
#include <driver/pwr_clk.h>
#include "bk_api_ipc_test.h"

extern void rtos_set_user_app_entry(beken_thread_function_t entry);
extern void bk_set_jtag_mode(uint32_t cpu_id, uint32_t group_id);

/* 串口 console 属于 CP：`ap_cmd` 转发在本固件里不通，改由这条 IPC
 * 通道把 `reader up|down|...` 送给 AP 的阅读器 UI（reader_ipc_cli.c）。 */
extern int reader_ipc_cli_init(void);


void user_app_main(void) {
    // start smp(cpu1, cpu2)
    bk_pm_module_vote_boot_cp1_ctrl(PM_BOOT_CP1_MODULE_NAME_APP,PM_POWER_MODULE_STATE_ON);
}



int main(void)
{
    rtos_set_user_app_entry((beken_thread_function_t)user_app_main);
    bk_init();

#if (BK_IPC_UT_TEST)
    bk_ipc_test_init();
#endif

    reader_ipc_cli_init();

    // bk_set_jtag_mode(2, 0);
    return 0;
}