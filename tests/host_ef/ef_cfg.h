// 宿主机测试用的 EasyFlash 配置替身
//
// tests/test_ef_env_index.cpp 直接编译 SDK 里的 easy_flash_V4.X/src/ef_env.c，
// 用 RAM 模拟 flash。这个文件放在 -I 路径最前面，替掉固件用的那份
// ap/components/easy_flash/easy_flash_V4.X/inc/ef_cfg.h（后者 include 了
// sdkconfig.h，并依赖 Beken 的分区查询）。
//
// 除 g_ef_start_addr 外，其余参数与固件保持一致（ENV_AREA_SIZE 64K、
// EF_WRITE_GRAN 32），这样 status table 布局、GC 阈值、索引槽位都和实机相同。

#ifndef EF_CFG_H_
#define EF_CFG_H_

#include "sdkconfig.h"

#define EF_USING_ENV

#ifdef EF_USING_ENV
#define EF_ENV_VER_NUM  0
#endif

/* the minimum size of flash erasure */
#define EF_ERASE_MIN_SIZE                           4096

/* the flash write granularity, unit: bit */
#define EF_WRITE_GRAN         32

extern uint32_t g_ef_start_addr;
/* backup area start address */
#define EF_START_ADDR     (g_ef_start_addr)

/* 与固件一致：16 个扇区 */
#define ENV_AREA_SIZE     (16 * EF_ERASE_MIN_SIZE)

#endif /* EF_CFG_H_ */
