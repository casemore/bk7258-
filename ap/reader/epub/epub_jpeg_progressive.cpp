#include "epub_jpeg_progressive.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>

#include "epub_common.h"
#include "image_dither.h"
#include "image_scale.h"
#include "pal/pal_file.h"
#include "pal/pal_log.h"
#include "pal/pal_mem.h"
#include "stb_image.h"

namespace reader::epub {
namespace {

constexpr char TAG[] = "epub.jpg";
// 本地 stb 补丁只给 Y 分配块/系数：峰值约 3 字节/像素
// （Y raw_data 1 + Y coeff 2）。3 MP 约 9 MB。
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

// 把整幅灰度图按 fill 几何缩放成 dst_w x dst_h。水平方向用
// scale_row_gray（缩小 box、放大双线性）；垂直缩小做平均，放大时
// 空区间复制最近的源行——不能留白。
bool scale_gray_to_fill(const uint8_t* gray, int width, int height,
                       const image::Cover& cover, uint8_t* out) {
  if (gray == nullptr || out == nullptr) return false;
  if (cover.dst_w <= 0 || cover.dst_h <= 0 || cover.src_w <= 0 ||
      cover.src_h <= 0) {
    return false;
  }

  std::unique_ptr<int, void (*)(void*)> hbounds(
      static_cast<int*>(pal_internal_malloc(
          sizeof(int) * static_cast<size_t>(cover.dst_w + 1))),
      &pal_internal_free);
  std::unique_ptr<int, void (*)(void*)> vbounds(
      static_cast<int*>(pal_internal_malloc(
          sizeof(int) * static_cast<size_t>(cover.dst_h + 1))),
      &pal_internal_free);
  std::unique_ptr<uint8_t, void (*)(void*)> line(
      static_cast<uint8_t*>(
          pal_internal_malloc(static_cast<size_t>(cover.dst_w))),
      &pal_internal_free);
  std::unique_ptr<uint32_t, void (*)(void*)> acc(
      static_cast<uint32_t*>(pal_internal_malloc(
          sizeof(uint32_t) * static_cast<size_t>(cover.dst_w))),
      &pal_internal_free);
  if (!hbounds || !vbounds || !line || !acc) return false;

  image::build_bounds(cover.src_x0, cover.src_w, cover.dst_w, hbounds.get());
  for (int i = 0; i <= cover.dst_w; ++i) hbounds.get()[i] -= cover.src_x0;
  image::build_bounds(cover.src_y0, cover.src_h, cover.dst_h, vbounds.get());

  for (int r = 0; r < cover.dst_h; ++r) {
    const int sy0 = vbounds.get()[r];
    const int sy1 = vbounds.get()[r + 1];
    uint8_t* dst = out + static_cast<size_t>(r) * cover.dst_w;
    if (sy1 > sy0) {
      std::memset(acc.get(), 0,
                  sizeof(uint32_t) * static_cast<size_t>(cover.dst_w));
      int count = 0;
      for (int y = sy0; y < sy1 && y < height; ++y) {
        const uint8_t* src =
            gray + static_cast<size_t>(y) * width + cover.src_x0;
        image::scale_row_gray(src, hbounds.get(), cover.dst_w, line.get());
        for (int x = 0; x < cover.dst_w; ++x) acc.get()[x] += line.get()[x];
        ++count;
      }
      if (count > 0) {
        const uint32_t half = static_cast<uint32_t>(count / 2);
        for (int x = 0; x < cover.dst_w; ++x) {
          dst[x] = static_cast<uint8_t>((acc.get()[x] + half) /
                                        static_cast<uint32_t>(count));
        }
      } else {
        std::memset(dst, 255, static_cast<size_t>(cover.dst_w));
      }
    } else {
      // 放大时的空垂直区间：复制最近的源行。
      int y = std::max(sy0, cover.src_y0);
      y = std::min(y, cover.src_y0 + cover.src_h - 1);
      y = std::min(std::max(y, 0), height - 1);
      const uint8_t* src = gray + static_cast<size_t>(y) * width + cover.src_x0;
      image::scale_row_gray(src, hbounds.get(), cover.dst_w, dst);
    }
  }
  return true;
}

}  // namespace

reader_err_t render_progressive_jpeg(const char* path, uint8_t* frame16,
                                     int page_width, int page_height, int levels,
                                     bool floyd, float gamma,
                                     image::ImageFit fit) {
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
  const uint64_t free_bytes = pal_psram_free_size();
  const uint64_t needed = pixels * 3 + size + 1024u * 1024u;
  if (needed > free_bytes) {
    PAL_LOGW(TAG,
             "progressive grayscale needs ~%u KB, psram free=%u KB; skipping",
             static_cast<unsigned>(needed / 1024u),
             static_cast<unsigned>(free_bytes / 1024u));
    pal_psram_free(data);
    return READER_ERR_NO_MEM;
  }
  PAL_LOGI(TAG,
           "stb grayscale-only decode: %dx%d, %u bytes, need~%u KB, psram "
           "free=%u KB",
           width, height, static_cast<unsigned>(size),
           static_cast<unsigned>(needed / 1024u),
           static_cast<unsigned>(free_bytes / 1024u));

  // req_comp=1：只输出 Y 通道（stb 内部仍会解析全部系数）。
  uint8_t* gray =
      stbi_load_from_memory(data, static_cast<int>(size), &width, &height,
                            &components, 1);
  pal_psram_free(data);
  if (gray == nullptr) {
    PAL_LOGE(TAG, "stb decode failed: %s (%s)", path, stbi_failure_reason());
    return READER_ERR_NO_MEM;
  }

  const image::Cover cover = image::compute_fit(fit, width, height,
                                                page_width, page_height);
  if (cover.dst_w <= 0 || cover.dst_h <= 0 || cover.src_w <= 0 ||
      cover.src_h <= 0) {
    stbi_image_free(gray);
    return READER_ERR_INVALID_SIZE;
  }

  // 关键：render_gray 只做居中裁剪/1:1 摆放，不会缩放。progressive
  // 图必须先按 fill 几何（cover 但不放大）缩放到 <= 页面大小，否则大图
  // 只会显示中心一块，看起来像“像素错位/锯齿”。
  uint8_t* scaled = nullptr;
  const uint8_t* display = gray;
  int display_w = width;
  int display_h = height;
  if (cover.scaled) {
    const size_t scaled_bytes =
        static_cast<size_t>(cover.dst_w) * static_cast<size_t>(cover.dst_h);
    scaled = static_cast<uint8_t*>(pal_psram_malloc(scaled_bytes));
    if (scaled == nullptr) {
      stbi_image_free(gray);
      PAL_LOGE(TAG, "cannot allocate %u bytes for scaled progressive JPEG",
               static_cast<unsigned>(scaled_bytes));
      return READER_ERR_NO_MEM;
    }
    if (!scale_gray_to_fill(gray, width, height, cover, scaled)) {
      stbi_image_free(gray);
      pal_psram_free(scaled);
      return READER_ERR_NO_MEM;
    }
    display = scaled;
    display_w = cover.dst_w;
    display_h = cover.dst_h;
    stbi_image_free(gray);
    gray = nullptr;
  }

  PAL_LOGI(TAG,
           "JPEG soft=stb %dx%d progressive -> %s %dx%d @(%d,%d), page "
           "%dx%d %s",
           width, height, fit == image::ImageFit::Contain ? "contain" : "fill",
           display_w, display_h, cover.offset_x, cover.offset_y,
           page_width, page_height, path);

  GraySource source;
  source.pixels = display;
  source.width = display_w;
  source.height = display_h;
  const image::LumaRowSource rows{&source, &load_gray_row};
  const reader_err_t result =
      image::render_gray(rows, display_w, display_h, frame16, page_width,
                         page_height, levels, floyd, gamma);
  if (scaled != nullptr) {
    pal_psram_free(scaled);
  } else {
    stbi_image_free(gray);
  }
  if (result != READER_OK) {
    PAL_LOGW(TAG, "render_gray failed for %s: %s", path,
             reader_err_name(result));
  }
  return result;
}

}  // namespace reader::epub
