// stb_image 的 JPEG-only 实现（progressive JPEG 兜底解码）。
//
// tjpgd 和 BK7258 硬件 JPEGDEC 都只支持 baseline（SOF0/SOF1）。手机、
// 社交软件导出的 progressive JPEG（SOF2）会在这里解码成 1 通道灰度，
// 再由 image_dither 的 render_gray16 缩放/抖动到 frame16。
//
// 只编 JPEG、不用 stdio；所有大块内存走 PSRAM。AP FLASH 增量约 10 KB。
//
// 注意：stb_image.h 里有本地补丁（搜索“本地补丁”）。默认 stb 会为
// Y/Cb/Cr 三分量都保存完整 progressive 系数，2.8 MP 图峰值约 15 MB，
// 超过 PSRAM 可用量。补丁在 req_comp==1 时只给 Y 分配块/系数，跳过
// Cb/Cr 的 AC scan，输出前释放 Y 系数；实测 1374x2048 峰值约 8.1 MiB。

#include <cstddef>
#include <cstring>

#include "pal/pal_mem.h"

// stb_image 是第三方单头文件，按 -Wall -Wextra -Werror 编译会出现一些
// 未使用参数/函数的告警；只在本翻译单元内关掉。
#if defined(__GNUC__)
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wunused-parameter"
#pragma GCC diagnostic ignored "-Wsign-compare"
#pragma GCC diagnostic ignored "-Wtype-limits"
#endif

namespace {

void* stb_psram_malloc(size_t size) {
  return pal_psram_malloc(size == 0 ? 1 : size);
}

void* stb_psram_realloc_sized(void* ptr, size_t old_size, size_t new_size) {
  if (new_size == 0) {
    pal_psram_free(ptr);
    return nullptr;
  }
  void* next = pal_psram_malloc(new_size);
  if (next == nullptr) return nullptr;
  if (ptr != nullptr) {
    std::memcpy(next, ptr, old_size < new_size ? old_size : new_size);
    pal_psram_free(ptr);
  }
  return next;
}

}  // namespace

#define STB_IMAGE_IMPLEMENTATION
#define STBI_ONLY_JPEG
#define STBI_NO_STDIO
#define STBI_NO_THREAD_LOCALS
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#define STBI_ASSERT(x) ((void)0)
#define STBI_MALLOC(size) stb_psram_malloc(size)
#define STBI_REALLOC_SIZED(ptr, old_size, new_size) \
  stb_psram_realloc_sized(ptr, old_size, new_size)
#define STBI_FREE(ptr) pal_psram_free(ptr)

#include "stb_image.h"
