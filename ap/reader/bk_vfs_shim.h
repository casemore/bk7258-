#pragma once

// Beken VFS 的最小声明
//
// 为什么不用 bk_posix.h：
//   1. 它把 open/stat/read/write/... 定义成函数式宏，会劫持 C++ 类里同名成员函数
//      （Browser::open、Browser::stat 之类），报 "macro open requires 2 arguments"。
//   2. 它的 bk_partition.h 在 -fpermissive + Werror 下对本项目的 C++ 编译单元
//      不友好（匿名 union 报错）。
//   3. 它还定义了 MAX_PATH_LEN，与 reader/config.h 冲突。
//
// 这里只按需声明 reader/ 真正用到的几个 bk_vfs_* 接口。

#include <fcntl.h>
#include <stddef.h>
#include <stdint.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <unistd.h>

#ifdef __cplusplus
extern "C" {
#endif

/* Beken 的目录接口：DIR 是内部不透明类型，dirent 由 bk_util.h 提供。
 * 注意 newlib 的 <dirent.h> 在 ARM 上会 #error，所以绝不能 include 它。 */
typedef struct __dir DIR;

/* 必须与 bk_vfs/bk_std_header.h 里的布局完全一致（d_name 长度 256 = MAX_PATH_LEN）。 */
struct dirent {
    uint8_t  d_ino;
    uint8_t  d_type;
    uint16_t d_reclen;
    char     d_name[256];
};

int           bk_vfs_open(const char *path, int oflag);
int           bk_vfs_close(int fd);
ssize_t       bk_vfs_read(int fd, void *buf, size_t count);
ssize_t       bk_vfs_write(int fd, const void *buf, size_t count);
off_t         bk_vfs_lseek(int fd, off_t offset, int whence);
int           bk_vfs_unlink(const char *pathname);
int           bk_vfs_stat(const char *pathname, struct stat *statbuf);
int           bk_vfs_rename(const char *oldpath, const char *newpath);
int           bk_vfs_fsync(int fd);
int           bk_vfs_ftruncate(int fd, off_t offset);
int           bk_vfs_mkdir(const char *pathname, mode_t mode);
int           bk_vfs_rmdir(const char *pathname);

DIR          *bk_vfs_opendir(const char *name);
int           bk_vfs_closedir(DIR *dirp);
struct dirent *bk_vfs_readdir(DIR *dirp);
void          bk_vfs_seekdir(DIR *dirp, long loc);
long          bk_vfs_telldir(DIR *dirp);
void          bk_vfs_rewinddir(DIR *dirp);

#ifdef __cplusplus
}
#endif
