#pragma once

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <new>
#include <string>

#ifdef READER_PLATFORM_BK
#include "pal/pal_mem.h"
#endif

namespace reader::epub {

// Result of an EPUB operation. The reader turns these into a message screen;
// the extraction pipeline never throws across an ESP-IDF task boundary.
enum class Status : uint8_t {
  Ok,
  NotFound,
  NotEpub,
  BadZip,
  DrmProtected,
  Unsupported,
  TooLarge,
  NoMemory,
  CacheIo,
  BadPackage,
  Empty,
  Aborted,
};

// zlib-compatible CRC-32 (IEEE 802.3). Start with crc=0 and feed successive
// buffers; the returned value is the running CRC. Used to verify ZIP entries
// and the cache metadata without pulling in zlib.
uint32_t crc32_update(uint32_t crc, const void* data, size_t size);

inline const char* status_text(Status status) {
  switch (status) {
    case Status::Ok: return "成功";
    case Status::NotFound: return "文件不存在";
    case Status::NotEpub: return "不是有效的 EPUB";
    case Status::BadZip: return "ZIP 结构损坏";
    case Status::DrmProtected: return "受 DRM 保护";
    case Status::Unsupported: return "不支持的格式";
    case Status::TooLarge: return "文件过大";
    case Status::NoMemory: return "内存不足";
    case Status::CacheIo: return "缓存读写失败";
    case Status::BadPackage: return "EPUB 结构错误";
    case Status::Empty: return "没有可读内容";
    case Status::Aborted: return "已中止";
  }
  return "未知错误";
}

// ── PSRAM 容器 ─────────────────────────────────────────────────
//
// BK7258 的 os_malloc 默认从 SRAM 出（AP 侧仅剩 ~192 KB），而 ZIP 条目表、
// manifest / spine / NAV 条目以及解压输出缓冲都可能到几百 KB。reader/ 里
// 的固件构建统一把这些 sep 放进 PSRAM；宿主单测则退回 std::allocator，
// 使同一份源码仍能用 g++ 编译。
//
// 分配失败不能返回空指针给容器（会写穿空地址），而是交给 new_handler：
// epub_cache 在 build_cache() 期间安装了一个 longjmp 处理器，把它变成
// Status::NoMemory。
template <typename T> struct PsramAllocator {
  using value_type = T;

  PsramAllocator() = default;
  template <typename U> PsramAllocator(const PsramAllocator<U>&) {}

  T* allocate(std::size_t count) {
#ifdef READER_PLATFORM_BK
    void* memory = pal_psram_malloc(count * sizeof(T));
    if (memory == nullptr) memory = pal_internal_malloc(count * sizeof(T));
#else
    void* memory = std::malloc(count * sizeof(T));
#endif
    if (memory == nullptr) {
      const std::new_handler handler = std::get_new_handler();
      if (handler != nullptr) handler();
      abort();
    }
    return static_cast<T*>(memory);
  }
  void deallocate(T* ptr, std::size_t) {
#ifdef READER_PLATFORM_BK
    // pal_psram_free() 和 pal_internal_free() 都落到 SDK 的 os_free()，
    // 因此同一块内存无论来自 PSRAM 还是内部堆都能安全归还。
    pal_psram_free(ptr);
#else
    std::free(ptr);
#endif
  }

  template <typename U> bool operator==(const PsramAllocator<U>&) const { return true; }
  template <typename U> bool operator!=(const PsramAllocator<U>&) const { return false; }
};

#ifdef READER_PLATFORM_BK
using String = std::basic_string<char, std::char_traits<char>, PsramAllocator<char>>;
#else
// 宿主单测里沿用上游的 std::string，测试代码和容器 API 无需改写。
using String = std::string;
#endif

// Limits shared by the ZIP, package and extraction code. They exist so a
// corrupt or hostile file is rejected before it can exhaust PSRAM or the SD
// card. Values are deliberately generous for real books.
constexpr size_t kMaxZipEntries = 4096;
constexpr size_t kMaxZipNameBytes = 1024;
constexpr size_t kMaxXmlBytes = 1024 * 1024;        // container.xml / OPF
constexpr size_t kMaxTocXmlBytes = 512 * 1024;      // NAV / NCX
constexpr size_t kMaxImageBytes = 8 * 1024 * 1024;  // extracted image
// show_jpeg_file() refuses anything larger, so extracting more would only
// produce a cache entry that cannot be displayed.
constexpr size_t kMaxJpegImageBytes = 4 * 1024 * 1024;
constexpr size_t kMaxTextBytes = 128 * 1024 * 1024;
constexpr size_t kMaxImageTotalBytes = 64 * 1024 * 1024;
constexpr size_t kMaxChapterTitleBytes = 200;
constexpr size_t kMaxImages = 512;
constexpr int kMinInlineImageEdge = 80;
constexpr int kMinInlineImageArea = 40000;
// Bumped whenever extraction changes the cache text in a way that old caches
// must not be reused for. v2: automatic Chinese paragraph indentation.
constexpr uint32_t kExtractorVersion = 2;

}  // namespace reader::epub
