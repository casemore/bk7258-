#include "epub_image.h"

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <cstring>

#include "bmp_decoder.h"
#include "epub_common.h"
#include "epub_jpeg_progressive.h"
#include "epub_meta.h"
#include "image_frame16.h"
#include "image_scale.h"
#include "pal/pal_file.h"
#include "pal/pal_log.h"
#include "pal/pal_mem.h"
#include "tjpgd.h"

namespace reader::epub {
namespace {

constexpr char TAG[] = "epub.img";
// tjpgd 自己按 512 B 取流；SD 卡小读会掉速，这里再垫一层 8 KiB。
constexpr size_t kStagingBytes = 8 * 1024;
// 基线 JPEG 的霍夫曼表 + IDCT/MCU 工作区。JD_FASTDECODE=2 时每张表都要一块
// 1<<HUFF_BIT 的 LUT（AC 2 B/项、DC 1 B/项，HUFF_BIT=10）。最坏情况是 4 张表
// （DC0/DC1/AC0/AC1）+ 4:2:0 的 MCU 缓冲：
//   inbuf 512 + 表 4x(16+np*2+np)≈3 KiB + LUT 2x2 KiB+2x1 KiB=6 KiB
//   + workbuf (n*128+64) + mcubuf (n+2)*192 ≈ 1.7 KiB  ≈ 11.5 KiB
// 8 KiB 只够 2 张表/无 LUT 压力的图，商业书里常见的 4 表图会返回 JDR_MEM1。
constexpr size_t kPoolBytes = 16 * 1024;
// MCU 行最大 16 像素高（4:2:0，scale 0）。条带只保留裁剪后的列。
constexpr int kBandRows = 16;

struct JpegCtx {
  // ── 输入 ──
  pal_file_t* file = nullptr;
  uint8_t* staging = nullptr;
  size_t staging_pos = 0;
  size_t staging_len = 0;
  bool eof = false;

  // ── 几何（解码坐标）──
  int dx0 = 0;
  int dx1 = 0;
  int dy0 = 0;
  int dy1 = 0;
  int* hbounds = nullptr;  // 相对条带行首，长度 dst_w + 1
  int* vbounds = nullptr;  // 绝对解码行，长度 dst_h + 1
  int dst_w = 0;
  int dst_h = 0;
  int offset_x = 0;
  int offset_y = 0;

  // ── 条带与垂直累积 ──
  uint8_t* band = nullptr;
  int band_stride = 0;
  int band_top = -1;
  int band_h = 0;
  uint32_t* acc = nullptr;
  int acc_count = 0;
  int next_row = 0;
  uint8_t* line = nullptr;

  image::Frame16 frame;
  image::Dither16 dither;
};

size_t jpeg_in(JDEC* jd, uint8_t* buf, size_t len) {
  auto* ctx = static_cast<JpegCtx*>(jd->device);
  size_t done = 0;
  while (done < len) {
    if (ctx->staging_pos >= ctx->staging_len) {
      if (ctx->eof) break;
      const size_t got = pal_file_read(ctx->file, ctx->staging, kStagingBytes);
      ctx->staging_pos = 0;
      ctx->staging_len = got;
      if (got == 0) {
        ctx->eof = true;
        break;
      }
    }
    const size_t take =
        std::min(len - done, ctx->staging_len - ctx->staging_pos);
    if (buf != nullptr) {
      std::memcpy(buf + done, ctx->staging + ctx->staging_pos, take);
    }
    ctx->staging_pos += take;
    done += take;
  }
  return done;
}

bool finalize_row(JpegCtx& ctx) {
  if (ctx.next_row >= ctx.dst_h) return true;
  // 空源区间的目标行由 emit_line() 用当前行补齐；这里只处理有累计数据的行。
  if (ctx.acc_count == 0) return true;
  const uint32_t count = static_cast<uint32_t>(ctx.acc_count);
  for (int x = 0; x < ctx.dst_w; ++x) {
    ctx.line[x] = static_cast<uint8_t>(ctx.acc[x] / count);
  }
  image::dither16_row(ctx.dither, ctx.frame, ctx.offset_y + ctx.next_row,
                      ctx.line, ctx.offset_x, ctx.dst_w);
  std::memset(ctx.acc, 0, sizeof(uint32_t) * static_cast<size_t>(ctx.dst_w));
  ctx.acc_count = 0;
  ++ctx.next_row;
  return true;
}

// 放大时一个源行要覆盖多个目标行，空区间的目标行直接复制当前缩放行，
// 不能留白（旧实现会 finalize 一个 acc_count==0 的行，导致白条）。
bool emit_line(JpegCtx& ctx, const uint8_t* line) {
  if (ctx.next_row >= ctx.dst_h) return true;
  image::dither16_row(ctx.dither, ctx.frame, ctx.offset_y + ctx.next_row,
                      line, ctx.offset_x, ctx.dst_w);
  ++ctx.next_row;
  return true;
}

// 把一条 MCU 行（已按目标列裁剪）换算到目标行：行内 box 缩放 + 垂直平均。
bool flush_band(JpegCtx& ctx) {
  if (ctx.band_top < 0 || ctx.band_h <= 0) return true;

  for (int i = 0; i < ctx.band_h; ++i) {
    const int y = ctx.band_top + i;
    if (y < ctx.dy0 || y >= ctx.dy1) continue;
    // 目标行是递增的；越过上一条的末行就结算它。
    while (ctx.next_row < ctx.dst_h && y >= ctx.vbounds[ctx.next_row + 1]) {
      if (!finalize_row(ctx)) return false;
    }
    if (ctx.next_row >= ctx.dst_h) break;

    const uint8_t* src = ctx.band + static_cast<size_t>(i) * ctx.band_stride;
    image::scale_row_gray(src, ctx.hbounds, ctx.dst_w, ctx.line);

    // 先结算已经到达/越过右边界的行。正常行用累计平均；空区间
    // （放大时同一源行对应多个目标行）用当前行补齐，避免白条。
    while (ctx.next_row < ctx.dst_h && y >= ctx.vbounds[ctx.next_row + 1]) {
      if (ctx.acc_count > 0) {
        if (!finalize_row(ctx)) return false;
      } else if (!emit_line(ctx, ctx.line)) {
        return false;
      }
    }
    if (ctx.next_row >= ctx.dst_h) break;

    // 当前源行仍属于 next_row 的源区间，累加进去。
    if (y < ctx.vbounds[ctx.next_row + 1]) {
      for (int x = 0; x < ctx.dst_w; ++x) ctx.acc[x] += ctx.line[x];
      ++ctx.acc_count;
    }

    // 这是当前目标行的最后一个源行：立即结算。
    if (y + 1 >= ctx.vbounds[ctx.next_row + 1] && ctx.acc_count > 0) {
      if (!finalize_row(ctx)) return false;
    }

    // 末尾连续的空区间：继续复制当前行。
    while (ctx.next_row < ctx.dst_h && ctx.acc_count == 0 &&
           y + 1 >= ctx.vbounds[ctx.next_row + 1]) {
      if (!emit_line(ctx, ctx.line)) return false;
    }
  }

  ctx.band_top = -1;
  ctx.band_h = 0;
  return true;
}

int jpeg_out(JDEC* jd, void* bitmap, JRECT* rect) {
  auto* ctx = static_cast<JpegCtx*>(jd->device);
  const int w = static_cast<int>(rect->right) - static_cast<int>(rect->left) + 1;
  const int h = static_cast<int>(rect->bottom) - static_cast<int>(rect->top) + 1;
  if (w <= 0 || h <= 0) return 1;

  if (ctx->band_top < 0) {
    ctx->band_top = static_cast<int>(rect->top);
    ctx->band_h = h;
  } else if (static_cast<int>(rect->top) != ctx->band_top) {
    if (!flush_band(*ctx)) return 0;
    ctx->band_top = static_cast<int>(rect->top);
    ctx->band_h = h;
  }

  const auto* src = static_cast<const uint8_t*>(bitmap);
  for (int ry = 0; ry < h; ++ry) {
    const int y = static_cast<int>(rect->top) + ry;
    if (y < ctx->dy0 || y >= ctx->dy1) continue;
    const int band_index = y - ctx->band_top;
    if (band_index < 0 || band_index >= kBandRows) continue;
    uint8_t* dst = ctx->band + static_cast<size_t>(band_index) * ctx->band_stride;
    const uint8_t* row = src + static_cast<size_t>(ry) * static_cast<size_t>(w) * 3;
    for (int rx = 0; rx < w; ++rx) {
      const int x = static_cast<int>(rect->left) + rx;
      if (x < ctx->dx0 || x >= ctx->dx1) continue;
      const uint8_t* pixel = row + static_cast<size_t>(rx) * 3;
      // BT.601 亮度；用整数避免软浮点。
      dst[x - ctx->dx0] = static_cast<uint8_t>(
          (77u * pixel[0] + 150u * pixel[1] + 29u * pixel[2]) >> 8);
    }
  }
  return 1;
}

void release_jpeg(JpegCtx& ctx, void* pool) {
  if (ctx.file != nullptr) pal_file_close(ctx.file);
  if (ctx.staging != nullptr) pal_psram_free(ctx.staging);
  if (pool != nullptr) pal_internal_free(pool);
  if (ctx.band != nullptr) pal_internal_free(ctx.band);
  if (ctx.acc != nullptr) pal_internal_free(ctx.acc);
  if (ctx.line != nullptr) pal_internal_free(ctx.line);
  if (ctx.hbounds != nullptr) pal_internal_free(ctx.hbounds);
  if (ctx.vbounds != nullptr) pal_internal_free(ctx.vbounds);
}

reader_err_t render_jpeg(const char* path, uint8_t* frame16, int page_width,
                         int page_height, bool floyd, float gamma) {
  JpegCtx ctx;
  void* pool = nullptr;
  float* gamma_rows = nullptr;

  ctx.file = pal_file_open_read(path);
  if (ctx.file == nullptr) return READER_ERR_NOT_FOUND;
  ctx.staging = static_cast<uint8_t*>(pal_psram_malloc(kStagingBytes));
  pool = pal_internal_malloc(kPoolBytes);
  if (ctx.staging == nullptr || pool == nullptr) {
    release_jpeg(ctx, pool);
    return READER_ERR_NO_MEM;
  }

  JDEC jd;
  JRESULT rc = jd_prepare(&jd, jpeg_in, pool, kPoolBytes, &ctx);
  if (rc != JDR_OK) {
    PAL_LOGW(TAG, "jd_prepare failed (%d): %s", static_cast<int>(rc), path);
    release_jpeg(ctx, pool);
    return READER_ERR_NOT_SUPPORTED;
  }

  const int src_w = static_cast<int>(jd.width);
  const int src_h = static_cast<int>(jd.height);
  if (src_w <= 0 || src_h <= 0) {
    release_jpeg(ctx, pool);
    return READER_ERR_INVALID_SIZE;
  }
  const image::Cover cover =
      image::compute_contain(src_w, src_h, page_width, page_height);
  if (cover.dst_w <= 0 || cover.dst_h <= 0 || cover.src_w <= 0 || cover.src_h <= 0) {
    release_jpeg(ctx, pool);
    return READER_ERR_INVALID_SIZE;
  }

  // 质量优先的 IDCT 选择：
  //   1. 全分辨率/较高分辨率优先，优先保证 1.5x 以上超采样，box 平均才有
  //      抗锯齿余量；1/2 IDCT 只有 4x4 重建，540 -> 450 这种 1.2x 缩小
  //      会保留 8x8 块边界，看起来像“像素块”。
  //   2. 单次解码不超过约 2.5 MP，避免 12 MP 原图全解太慢。
  constexpr uint64_t kMaxJpegDecodePixels = 2621440;  // 2.5 MP
  const int min_w = cover.dst_w + cover.dst_w / 2;
  const int min_h = cover.dst_h + cover.dst_h / 2;
  int scale = -1;
  int fallback = 0;
  bool have_fallback = false;
  for (int candidate = 0; candidate <= 3; ++candidate) {
    const int dw = src_w >> candidate;
    const int dh = src_h >> candidate;
    if (dw < cover.dst_w || dh < cover.dst_h) break;
    fallback = candidate;
    have_fallback = true;
    const uint64_t pixels = static_cast<uint64_t>(dw) * dh;
    if (pixels > kMaxJpegDecodePixels) continue;
    if (dw >= min_w && dh >= min_h) {
      scale = candidate;
      break;
    }
  }
  if (scale < 0) scale = have_fallback ? fallback : 0;

  const int dec_w = src_w >> scale;
  const int dec_h = src_h >> scale;
  if (dec_w <= 0 || dec_h <= 0) {
    release_jpeg(ctx, pool);
    return READER_ERR_INVALID_SIZE;
  }

  int dx0 = std::min(dec_w - 1, cover.src_x0 >> scale);
  int dx1 = std::min(dec_w, (cover.src_x0 + cover.src_w) >> scale);
  if (dx1 <= dx0) dx1 = dx0 + 1;
  int dy0 = std::min(dec_h - 1, cover.src_y0 >> scale);
  int dy1 = std::min(dec_h, (cover.src_y0 + cover.src_h) >> scale);
  if (dy1 <= dy0) dy1 = dy0 + 1;

  PAL_LOGI(TAG,
           "JPEG soft=tjpgd %dx%d -> idct 1/%d %dx%d, crop x[%d,%d) y[%d,%d) "
           "-> %dx%d @(%d,%d) %s",
           src_w, src_h, 1 << scale, dec_w, dec_h, dx0, dx1, dy0, dy1,
           cover.dst_w, cover.dst_h, cover.offset_x, cover.offset_y, path);

  ctx.dx0 = dx0;
  ctx.dx1 = dx1;
  ctx.dy0 = dy0;
  ctx.dy1 = dy1;
  ctx.dst_w = cover.dst_w;
  ctx.dst_h = cover.dst_h;
  ctx.offset_x = cover.offset_x;
  ctx.offset_y = cover.offset_y;
  ctx.band_stride = dx1 - dx0;

  ctx.hbounds = static_cast<int*>(
      pal_internal_malloc(sizeof(int) * static_cast<size_t>(cover.dst_w + 1)));
  ctx.vbounds = static_cast<int*>(
      pal_internal_malloc(sizeof(int) * static_cast<size_t>(cover.dst_h + 1)));
  ctx.band = static_cast<uint8_t*>(
      pal_internal_malloc(static_cast<size_t>(ctx.band_stride) * kBandRows));
  ctx.acc = static_cast<uint32_t*>(
      pal_internal_malloc(sizeof(uint32_t) * static_cast<size_t>(cover.dst_w)));
  ctx.line = static_cast<uint8_t*>(
      pal_internal_malloc(static_cast<size_t>(cover.dst_w)));
  gamma_rows = static_cast<float*>(
      pal_internal_malloc(sizeof(float) * 3 * static_cast<size_t>(page_width)));
  if (ctx.hbounds == nullptr || ctx.vbounds == nullptr || ctx.band == nullptr ||
      ctx.acc == nullptr || ctx.line == nullptr || gamma_rows == nullptr) {
    if (gamma_rows != nullptr) pal_internal_free(gamma_rows);
    release_jpeg(ctx, pool);
    return READER_ERR_NO_MEM;
  }

  image::build_bounds(dx0, dx1 - dx0, cover.dst_w, ctx.hbounds);
  for (int i = 0; i <= cover.dst_w; ++i) ctx.hbounds[i] -= dx0;
  image::build_bounds(dy0, dy1 - dy0, cover.dst_h, ctx.vbounds);

  ctx.frame.gray = frame16;
  ctx.frame.buckets = nullptr;
  ctx.frame.width = page_width;
  ctx.frame.height = page_height;
  image::frame16_clear(ctx.frame);
  image::dither16_init(ctx.dither, page_width, floyd, gamma, gamma_rows);
  std::memset(ctx.acc, 0, sizeof(uint32_t) * static_cast<size_t>(cover.dst_w));

  rc = jd_decomp(&jd, jpeg_out, static_cast<uint8_t>(scale));
  if (rc == JDR_OK) flush_band(ctx);

  pal_internal_free(gamma_rows);
  release_jpeg(ctx, pool);
  if (rc != JDR_OK) {
    PAL_LOGW(TAG, "jd_decomp failed (%d): %s", static_cast<int>(rc), path);
    return READER_ERR_NOT_SUPPORTED;
  }
  return READER_OK;
}

reader_err_t render_bmp(const char* path, uint8_t* frame16, int page_width,
                        int page_height, bool floyd, float gamma) {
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
    return READER_ERR_NO_MEM;
  }
  if (pal_file_read_exact(file, data, size) == 0) {
    pal_file_close(file);
    pal_psram_free(data);
    return READER_ERR_INVALID_SIZE;
  }
  pal_file_close(file);

  reader::bmp::ImageInfo info;
  reader_err_t err = reader::bmp::parse_header(data, size, info);
  if (err == READER_OK) {
    PAL_LOGI(TAG, "BMP soft=bmp %dx%d %dbpp -> page %dx%d %s", info.width,
             info.height, info.bpp, page_width, page_height, path);
    if (info.bpp == 24) {
      err = reader::bmp::render_24bit_gray16(data, size, info, frame16,
                                             page_width, page_height, floyd, gamma);
    } else if (info.bpp == 2) {
      const size_t frame2_size =
          static_cast<size_t>(page_width) * page_height / 4;
      uint8_t* frame2 = static_cast<uint8_t*>(pal_psram_malloc(frame2_size));
      if (frame2 == nullptr) {
        err = READER_ERR_NO_MEM;
      } else {
        std::memset(frame2, 0, frame2_size);
        err = reader::bmp::render_2bit(data, size, info, frame2, page_width,
                                       page_height);
        if (err == READER_OK) {
          for (size_t i = 0; i < static_cast<size_t>(page_width) * page_height; ++i) {
            const int shift = 6 - 2 * static_cast<int>(i & 3);
            frame16[i] = static_cast<uint8_t>(((frame2[i / 4] >> shift) & 3) * 5);
          }
        }
        pal_psram_free(frame2);
      }
    } else if (info.bpp == 1) {
      const size_t frame1_size = static_cast<size_t>(page_width) * page_height / 8;
      uint8_t* frame1 = static_cast<uint8_t*>(pal_psram_malloc(frame1_size));
      if (frame1 == nullptr) {
        err = READER_ERR_NO_MEM;
      } else {
        std::memset(frame1, 0, frame1_size);
        err = reader::bmp::render_1bit(data, size, info, frame1, page_width,
                                       page_height);
        if (err == READER_OK) {
          for (size_t i = 0; i < static_cast<size_t>(page_width) * page_height; ++i) {
            const uint8_t mask = static_cast<uint8_t>(0x80u >> (i & 7));
            frame16[i] = (frame1[i / 8] & mask) != 0 ? 15 : 0;
          }
        }
        pal_psram_free(frame1);
      }
    } else {
      err = READER_ERR_NOT_SUPPORTED;
    }
  }
  pal_psram_free(data);
  return err;
}

}  // namespace

reader_err_t render_image_file(const char* path, uint8_t kind, uint8_t* frame16,
                               int page_width, int page_height, bool floyd,
                               float gamma) {
  if (path == nullptr || frame16 == nullptr || page_width <= 0 || page_height <= 0) {
    return READER_ERR_INVALID_ARG;
  }
  if (kind == kImageJpeg) {
    const reader_err_t result =
        render_jpeg(path, frame16, page_width, page_height, floyd, gamma);
    if (result != READER_ERR_NOT_SUPPORTED) return result;
    // tjpgd 只支持 baseline（SOF0/SOF1）。progressive（SOF2）等格式
    // 交给 stb_image 兜底；它解码成灰度后再走同一条 render_gray16。
    PAL_LOGW(TAG, "tjpgd unsupported, trying progressive decoder: %s", path);
    return render_progressive_jpeg(path, frame16, page_width, page_height,
                                   floyd, gamma);
  }
  if (kind == kImageBmp) {
    return render_bmp(path, frame16, page_width, page_height, floyd, gamma);
  }
  return READER_ERR_NOT_SUPPORTED;
}

}  // namespace reader::epub
