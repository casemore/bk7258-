#define CRLF "\r\n"

// Copyright 2020-2021 Beken
//
// READER: SD 卡挂载 / 目录枚举 —— A0 阶段的最小可用实现。

#include "reader_sdcard.h"

#include <components/log.h>
#include <driver/sd_card.h>
#include <driver/sdio_host.h>
#include <os/os.h>
#include <os/str.h>

/* 注意：不要 include <dirent.h>。Beken 用 bk_vfs 自己定义 DIR/dirent，
 * 与 newlib 的 dirent.h 冲突（unknown type name DIR）。全部走 bk_vfs_* 接口。 */
#include <sys/stat.h>

#include "bk_filesystem.h"
#include "bk_vfs.h"

#define TAG "reader.sd"

static bool s_mounted = false;
/* bk_sd_card_get_card_size() 每次调用都会把整张 CSD 重新解一遍，而且
 * SDSC 卡（read_bl_len>9）还会打一条 W 级日志。容量在挂载后不会变，
 * 缓存住即可 —— 以前每次 /api/status 都要解一次，串口上全是这行警告。 */
static uint64_t s_capacity_bytes = 0;

int reader_sdcard_mount(void)
{
    if (s_mounted) {
        return 0;
    }

    /* bk_vfs_mount 会触发 FatFS 的 disk_initialize()，由驱动完成
     * CMD0/CMD8/ACMD41/CMD2/3/9/7/ACMD6 + 4 线切换。 */
    struct bk_fatfs_partition part = {0};
    part.part_type = FATFS_DEVICE;
    part.part_dev.device_name = FATFS_DEV_SDCARD;
    part.mount_path = READER_SD_MOUNT_POINT;

    int ret = bk_vfs_mount("SOURCE_NONE", part.mount_path, "fatfs", 0, &part);
    if (ret != 0) {
        BK_LOGE(TAG, "bk_vfs_mount(%s) failed: %d" CRLF, READER_SD_MOUNT_POINT, ret);
        return -1;
    }

    uint32_t sectors = bk_sd_card_get_card_size();
    s_capacity_bytes = (uint64_t)sectors * 512ull;
    BK_LOGI(TAG, "SD card ready: %u sectors (%u MB) at %s" CRLF,
            sectors,
            (uint32_t)(s_capacity_bytes / (1024u * 1024u)),
            READER_SD_MOUNT_POINT);

    /* 40MHz 是实测读写都通过的档位；53M 只能读不能写。 */
    bk_sd_card_set_clock(SDIO_HOST_CLK_40M);
    rtos_delay_milliseconds(20);

    s_mounted = true;
    return 0;
}

int reader_sdcard_unmount(void)
{
    if (!s_mounted) {
        return 0;
    }
    int ret = bk_vfs_umount2(READER_SD_MOUNT_POINT, 0);
    if (ret != 0) {
        BK_LOGW(TAG, "bk_vfs_umount2(%s) failed: %d" CRLF, READER_SD_MOUNT_POINT, ret);
        return -1;
    }
    s_mounted = false;
    s_capacity_bytes = 0;
    return 0;
}

bool reader_sdcard_is_mounted(void)
{
    return s_mounted;
}

uint64_t reader_sdcard_capacity_bytes(void)
{
    if (!s_mounted) {
        return 0;
    }
    if (s_capacity_bytes == 0) {
        s_capacity_bytes = (uint64_t)bk_sd_card_get_card_size() * 512ull;
    }
    return s_capacity_bytes;
}

uint64_t reader_sdcard_free_bytes(void)
{
    if (!s_mounted) {
        return 0;
    }

    /* FatFS 的 f_getfree() 通过 VFS 的 statfs 暴露：
     * f_bfree/f_bavail 是空闲簇数，f_bsize 是每簇字节数。 */
    struct statfs info;
    if (bk_vfs_statfs(READER_SD_MOUNT_POINT, &info) != 0) {
        BK_LOGW(TAG, "statfs(%s) failed" CRLF, READER_SD_MOUNT_POINT);
        return 0;
    }
    return (uint64_t)info.f_bavail * (uint64_t)info.f_bsize;
}

int reader_sdcard_list(const char *path, int max_items)
{
    if (path == NULL) {
        return -1;
    }

    DIR *dir = bk_vfs_opendir(path);
    if (dir == NULL) {
        BK_LOGE(TAG, "opendir(%s) failed" CRLF, path);
        return -1;
    }

    BK_LOGI(TAG, "--- listing %s ---" CRLF, path);

    int count = 0;
    struct dirent *item = NULL;
    while ((item = bk_vfs_readdir(dir)) != NULL) {
        if (max_items > 0 && count >= max_items) {
            BK_LOGI(TAG, "... (truncated at %d)" CRLF, max_items);
            break;
        }

        char full[512];
        os_snprintf(full, sizeof(full), "%s/%s", path, item->d_name);

        struct stat info;
        if (bk_vfs_stat(full, &info) != 0) {
            BK_LOGW(TAG, "[%d] %s (stat failed)" CRLF, count, item->d_name);
            count++;
            continue;
        }

        const bool is_dir = S_ISDIR(info.st_mode) != 0;
        BK_LOGI(TAG, "[%d] %s %-40s %u bytes" CRLF,
                count, is_dir ? "DIR " : "FILE", item->d_name,
                (unsigned)info.st_size);
        count++;
    }

    bk_vfs_closedir(dir);
    BK_LOGI(TAG, "--- %d entries ---" CRLF, count);
    return count;
}
