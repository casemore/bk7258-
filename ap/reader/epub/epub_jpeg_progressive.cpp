#include "epub_jpeg_progressive.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "epub_common.h"
#include "image_dither.h"
#include "pal/pal_file.h"
#include "pal/pal_log.h"
#include "pal/pal_mem.h"
#include "stb_image.h"

namespace reader::epub {
namespace {

constexpr char TAG[] = "epub.jpg";
// stb_image 在 req_comp=1 时的峰值约为 5 字节/像素（4:2:0，含系数缓存）。
// 3 MP 时约 15 MB，已经贴近 14.9 MB PSRAM heap，再大多半会 OOM。
constexpr uint64_t kMaxProgressivePixels = 3u * 1024u * 1024u;

struct GraySource {
  const uint8_t* pixels = nullptr;
  int width = 0;
  int height = 0;
};

void load_gray_row(void* ctx, int src_x, int src_y, int count, float* dst) {
  const auto* source = static_cast<const GraySource*>(ctx);
  if (source == nullptr || dst == nullptr || count <= 0) return;
  if (src_y < 0 || src_y >= source->height) {
    for (int i = 0; i < count; ++i) dst[i] = 255.0f;
    return;
  }
  const uint8_t* row =
      source->pixels + static_cast<size_t>(src_y) * source->width;
  for (int i = 0; i < count; ++i) {
    const int x = src_x + i;
    dst[i] = (x >= 0 && x < source->width) ? static_cast<float>(row[x]) : 255.0f;
  }
}

}  // namespace

reader_err_t render_progressive_jpeg(const char* path, uint8_t* frame16,
                                     int page_width, int page_height, bool floyd,
                                     float gamma) {
  if (path == nullptr || frame16 == nullptr || page_width <= 0 ||
      page_height <= 0) {
    return READER_ERR_INVALID_ARG;
  }

  pal_file_t* file = pal_file_open_read(path);
  if (file == nullptr) return READER_ERR_NOT_FOUND;
  const int64_t size64 = pal_file_size(file);
  if (size64 <= 0 || static_cast<uint64_t>(size64) > kMaxImageBytes) {
    pal_file_close(file);
    return READER_ERR_INVALID_SIZE;
  }
  const size_t size = static_cast<size_t>(size64);
  uint8_t* data = static_cast<uint8_t*>(pal_psram_malloc(size));
  if (data == nullptr) {
    pal_file_close(file);
    PAL_LOGE(TAG, "cannot allocate %u bytes for JPEG", static_cast<unsigned>(size));
    return READER_ERR_NO_MEM;
  }
  if (!pal_file_read_exact(file, data, size)) {
    pal_file_close(file);
    pal_psram_free(data);
    PAL_LOGE(TAG, "short read: %s", path);
    return READER_ERR_INVALID_SIZE;
  }
  pal_file_close(file);

  int width = 0;
  int height = 0;
  int components = 0;
  if (!stbi_info_from_memory(data, static_cast<int>(size), &width, &height,
                             &components)) {
    PAL_LOGW(TAG, "stb cannot parse %s: %s", path, stbi_failure_reason());
    pal_psram_free(data);
    return READER_ERR_NOT_SUPPORTED;
  }
  if (width <= 0 || height <= 0) {
    pal_psram_free(data);
    return READER_ERR_INVALID_SIZE;
  }
  const uint64_t pixels = static_cast<uint64_t>(width) * height;
  if (pixels > kMaxProgressivePixels) {
    PAL_LOGW(TAG, "progressive JPEG too large: %dx%d (%u px, limit %u)", width,
             height, static_cast<unsigned>(pixels),
             static_cast<unsigned>(kMaxProgressivePixels));
    pal_psram_free(data);
    return READER_ERR_NO_MEM;
  }
  PAL_LOGI(TAG, "stb progressive decode: %dx%d, %u bytes, psram free=%u",
           width, height, static_cast<unsigned>(size),
           static_cast<unsigned>(pal_psram_free_size()));

  // req_comp=1：只输出 Y 通道（stb 内部仍会解析全部系数）。
  uint8_t* gray =
      stbi_load_from_memory(data, static_cast<int>(size), &width, &height,
                            &components, 1);
  pal_psram_free(data);
  if (gray == nullptr) {
    PAL_LOGE(TAG, "stb decode failed: %s (%s)", path, stbi_failure_reason());
    return READER_ERR_NO_MEM;
  }

  GraySource source;
  source.pixels = gray;
  source.width = width;
  source.height = height;
  const image::LumaRowSource rows{&source, &load_gray_row};
  const reader_err_t result =
      image::render_gray16(rows, width, height, frame16, page_width, page_height,
                           floyd, gamma);
  stbi_image_free(gray);
  if (result != READER_OK) {
    PAL_LOGW(TAG, "render_gray16 failed for %s: %s", path,
             reader_err_name(result));
  }
  return result;
}

}  // namespace reader::epub
