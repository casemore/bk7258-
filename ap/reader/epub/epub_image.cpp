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
#include "pal/pal_rtos.h"
#include "pal/pal_time.h"
#include "tjpgd.h"

namespace reader::epub {
namespace {

#if !defined(READER_JPEG_DTCM)
#if defined(CONFIG_SOC_BK7258) && defined(CONFIG_SOC_SMP)
#define READER_JPEG_DTCM 1
#else
#define READER_JPEG_DTCM 0
#endif
#endif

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
#if READER_JPEG_DTCM
// DTCM 每核 0x4000，linker 扣掉 4 B 后可用 0x3FFC。14 KiB 给 tjpgd
// 工作区留出约 2.5 KiB 余量（上面估算的最坏情况约 11.5 KiB），不够时
// 自动退回 SRAM 的 kPoolBytes。
constexpr size_t kDtcmPoolBytes = 14 * 1024;
__attribute__((section(".dtcm_cpu0"), aligned(16)))
uint8_t s_dtcm_pool[kDtcmPoolBytes];
#endif
// MCU 行最大 16 像素高（4:2:0，scale 0）。条带只保留裁剪后的列。
constexpr int kBandRows = 16;
// 输出 staging 攒满 16 行后一次性写 frame16（PSRAM）。dither 仍然逐行计算，
// 但 PSRAM 侧只有 16 行一次的连续 32-bit 写。
constexpr int kStageRows = 16;

struct JpegCtx {
  // ── 输入 ──
  pal_file_t* file = nullptr;
  uint8_t* staging = nullptr;
  size_t staging_pos = 0;
  size_t staging_len = 0;
  bool eof = false;
  int64_t input_read_us = 0;
  size_t input_bytes = 0;
  size_t input_reads = 0;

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

  // ── 16 行输出 staging ──
  uint8_t* out_stage = nullptr;  // kStageRows * page_width
  int out_stage_rows = 0;        // 0..kStageRows
  int out_stage_base = 0;        // stage[0] 对应的 next_row
  int64_t stage_copy_us = 0;     // staging -> PSRAM 的累计耗时

  image::Frame16 frame;
  image::Dither dither;
};

size_t jpeg_in(JDEC* jd, uint8_t* buf, size_t len) {
  auto* ctx = static_cast<JpegCtx*>(jd->device);
  size_t done = 0;
  while (done < len) {
    if (ctx->staging_pos >= ctx->staging_len) {
      if (ctx->eof) break;
      const int64_t read_start_us = pal_now_us();
      const size_t got = pal_file_read(ctx->file, ctx->staging, kStagingBytes);
      ctx->input_read_us += pal_now_us() - read_start_us;
      ctx->input_bytes += got;
      ++ctx->input_reads;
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

// staging 到 frame16 的连续写。页宽 480 时 src/dst 都 4 字节对齐，
// 主循环用 32-bit 存取；非 4 对齐时退化为字节拷贝。
void copy_stage_to_psram(uint8_t* dst, const uint8_t* src, size_t bytes) {
  size_t i = 0;
  const bool aligned =
      ((reinterpret_cast<std::uintptr_t>(dst) |
        reinterpret_cast<std::uintptr_t>(src)) & 0x3u) == 0;
  if (aligned) {
    for (; i + 4 <= bytes; i += 4) {
      uint32_t word = 0;
      std::memcpy(&word, src + i, sizeof(word));
      std::memcpy(dst + i, &word, sizeof(word));
    }
  }
  for (; i < bytes; ++i) {
    dst[i] = src[i];
  }
}

bool flush_stage(JpegCtx& ctx) {
  if (ctx.out_stage == nullptr || ctx.out_stage_rows <= 0 ||
      ctx.frame.gray == nullptr || ctx.frame.width <= 0) {
    ctx.out_stage_rows = 0;
    return true;
  }
  uint8_t* dst = ctx.frame.gray +
                 static_cast<size_t>(ctx.offset_y + ctx.out_stage_base) *
                     static_cast<size_t>(ctx.frame.width);
  const size_t bytes = static_cast<size_t>(ctx.out_stage_rows) *
                       static_cast<size_t>(ctx.frame.width);
  const int64_t start_us = pal_now_us();
  copy_stage_to_psram(dst, ctx.out_stage, bytes);
  ctx.stage_copy_us += pal_now_us() - start_us;
  ctx.out_stage_rows = 0;
  return true;
}

// 把一行抖动结果先写进 16 行 SRAM staging；攒满后连续写 frame16。
bool stage_line(JpegCtx& ctx, const uint8_t* line) {
  if (ctx.next_row >= ctx.dst_h) return true;
  if (ctx.out_stage == nullptr) {
    // staging 分配失败时保持旧的逐行写行为，功能不退化。
    image::dither_row(ctx.dither, ctx.frame, ctx.offset_y + ctx.next_row,
                      line, ctx.offset_x, ctx.dst_w);
    ++ctx.next_row;
    return true;
  }

  if (ctx.out_stage_rows == 0) ctx.out_stage_base = ctx.next_row;
  uint8_t* dst = ctx.out_stage +
                 static_cast<size_t>(ctx.out_stage_rows) *
                     static_cast<size_t>(ctx.frame.width);
  // dither_row_to 只写 [offset_x, offset_x + dst_w)，左右留白先填白。
  std::memset(dst, 15, static_cast<size_t>(ctx.frame.width));
  image::dither_row_to(ctx.dither, dst, ctx.frame.width, ctx.frame.height,
                       ctx.offset_y + ctx.next_row, line, ctx.offset_x,
                       ctx.dst_w);
  ++ctx.out_stage_rows;
  ++ctx.next_row;
  if (ctx.out_stage_rows == kStageRows) return flush_stage(ctx);
  return true;
}

bool finalize_row(JpegCtx& ctx) {
  if (ctx.next_row >= ctx.dst_h) return true;
  // 空源区间的目标行由 emit_line() 用当前行补齐；这里只处理有累计数据的行。
  if (ctx.acc_count == 0) return true;
  const uint32_t count = static_cast<uint32_t>(ctx.acc_count);
  for (int x = 0; x < ctx.dst_w; ++x) {
    ctx.line[x] = static_cast<uint8_t>(ctx.acc[x] / count);
  }
  if (!stage_line(ctx, ctx.line)) return false;
  std::memset(ctx.acc, 0, sizeof(uint32_t) * static_cast<size_t>(ctx.dst_w));
  ctx.acc_count = 0;
  return true;
}

// 放大时一个源行要覆盖多个目标行，空区间的目标行直接复制当前缩放行，
// 不能留白（旧实现会 finalize 一个 acc_count==0 的行，导致白条）。
bool emit_line(JpegCtx& ctx, const uint8_t* line) {
  if (ctx.next_row >= ctx.dst_h) return true;
  return stage_line(ctx, line);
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
  const int bytes_per_pixel = (JD_FORMAT == 2) ? 1 : 3;
  for (int ry = 0; ry < h; ++ry) {
    const int y = static_cast<int>(rect->top) + ry;
    if (y < ctx->dy0 || y >= ctx->dy1) continue;
    const int band_index = y - ctx->band_top;
    if (band_index < 0 || band_index >= kBandRows) continue;
    uint8_t* dst = ctx->band + static_cast<size_t>(band_index) * ctx->band_stride;
    const uint8_t* row =
        src + static_cast<size_t>(ry) * static_cast<size_t>(w) * bytes_per_pixel;
    for (int rx = 0; rx < w; ++rx) {
      const int x = static_cast<int>(rect->left) + rx;
      if (x < ctx->dx0 || x >= ctx->dx1) continue;
#if JD_FORMAT == 2
      // JD_FORMAT==2 时 tjpgd 直接给 Y（灰度），不需要再走 RGB→BT.601。
      dst[x - ctx->dx0] = row[rx];
#else
      const uint8_t* pixel = row + static_cast<size_t>(rx) * 3;
      // BT.601 亮度；用整数避免软浮点。
      dst[x - ctx->dx0] = static_cast<uint8_t>(
          (77u * pixel[0] + 150u * pixel[1] + 29u * pixel[2]) >> 8);
#endif
    }
  }
  return 1;
}

void release_jpeg(JpegCtx& ctx, void* pool, bool pool_owned) {
  if (ctx.file != nullptr) pal_file_close(ctx.file);
  if (ctx.staging != nullptr) pal_psram_free(ctx.staging);
  if (pool_owned && pool != nullptr) pal_internal_free(pool);
  if (ctx.band != nullptr) pal_internal_free(ctx.band);
  if (ctx.acc != nullptr) pal_internal_free(ctx.acc);
  if (ctx.line != nullptr) pal_internal_free(ctx.line);
  if (ctx.out_stage != nullptr) pal_internal_free(ctx.out_stage);
  if (ctx.hbounds != nullptr) pal_internal_free(ctx.hbounds);
  if (ctx.vbounds != nullptr) pal_internal_free(ctx.vbounds);
}

reader_err_t render_jpeg_local(const char* path, uint8_t* frame16,
                               int page_width, int page_height, int levels,
                               bool floyd, float gamma, bool use_dtcm) {
  (void)use_dtcm;  // 宿主测试的日志宏是空实现
#if READER_JPEG_DTCM
  const int core = reader_current_core();
  if (use_dtcm && core != 0) {
    PAL_LOGW(TAG, "dtcm decode on core %d, expected core0; using SRAM",
             core);
    use_dtcm = false;
  }
#endif
  JpegCtx ctx;
  void* pool = nullptr;
  size_t pool_bytes = 0;
  bool pool_owned = false;
  float* gamma_rows = nullptr;

  ctx.file = pal_file_open_read(path);
  if (ctx.file == nullptr) return READER_ERR_NOT_FOUND;
  const int64_t input_size = pal_file_size(ctx.file);
  (void)input_size;  // 宿主测试的日志宏是空实现
  ctx.staging = static_cast<uint8_t*>(pal_psram_malloc(kStagingBytes));
#if READER_JPEG_DTCM
  if (use_dtcm) {
    pool = s_dtcm_pool;
    pool_bytes = sizeof(s_dtcm_pool);
  }
#endif
  if (pool == nullptr) {
    pool = pal_internal_malloc(kPoolBytes);
    pool_bytes = kPoolBytes;
    pool_owned = true;
  }
  if (ctx.staging == nullptr || pool == nullptr) {
    release_jpeg(ctx, pool, pool_owned);
    return READER_ERR_NO_MEM;
  }

  const int64_t prepare_start_us = pal_now_us();
  JDEC jd;
  JRESULT rc = jd_prepare(&jd, jpeg_in, pool, pool_bytes, &ctx);
#if READER_JPEG_DTCM
  if (rc == JDR_MEM1 && use_dtcm) {
    PAL_LOGW(TAG, "dtcm pool too small (%u bytes); retry in SRAM",
             static_cast<unsigned>(pool_bytes));
    if (pal_file_seek(ctx.file, 0) == READER_OK) {
      ctx.staging_pos = 0;
      ctx.staging_len = 0;
      ctx.eof = false;
      pool = pal_internal_malloc(kPoolBytes);
      pool_bytes = kPoolBytes;
      pool_owned = true;
      if (pool != nullptr) {
        rc = jd_prepare(&jd, jpeg_in, pool, pool_bytes, &ctx);
      }
    } else {
      rc = JDR_INP;
    }
  }
#endif
  if (rc != JDR_OK) {
    PAL_LOGW(TAG, "jd_prepare failed (%d): %s", static_cast<int>(rc), path);
    release_jpeg(ctx, pool, pool_owned);
    return rc == JDR_MEM1 ? READER_ERR_NO_MEM : READER_ERR_NOT_SUPPORTED;
  }

  const uint32_t prepare_ms =
      static_cast<uint32_t>((pal_now_us() - prepare_start_us) / 1000);
  (void)prepare_ms;
  PAL_LOGI(TAG, "JPEG pool=%s %u/%u bytes, prepare=%u ms",
           use_dtcm ? "dtcm" : "sram",
           static_cast<unsigned>(pool_bytes - jd.sz_pool),
           static_cast<unsigned>(pool_bytes), prepare_ms);

  const int src_w = static_cast<int>(jd.width);
  const int src_h = static_cast<int>(jd.height);
  if (src_w <= 0 || src_h <= 0) {
    release_jpeg(ctx, pool, pool_owned);
    return READER_ERR_INVALID_SIZE;
  }
  const image::Cover cover =
      image::compute_fill(src_w, src_h, page_width, page_height);
  if (cover.dst_w <= 0 || cover.dst_h <= 0 || cover.src_w <= 0 || cover.src_h <= 0) {
    release_jpeg(ctx, pool, pool_owned);
    return READER_ERR_INVALID_SIZE;
  }

  /* tjpgd 的源像素裁剪：JD_FORMAT=2 时，crop 外的 Y block 不做
   * dequant/IDCT，crop 外的整个 MCU 也不构建输出。坐标必须是源图坐标，
   * 由 compute_fill() 给出，不能直接拿 scale 后的 dx0/dx1。 */
  jd.crop_x0 = static_cast<uint16_t>(std::max(0, cover.src_x0));
  jd.crop_y0 = static_cast<uint16_t>(std::max(0, cover.src_y0));
  jd.crop_x1 = static_cast<uint16_t>(
      std::min(src_w, cover.src_x0 + cover.src_w));
  jd.crop_y1 = static_cast<uint16_t>(
      std::min(src_h, cover.src_y0 + cover.src_h));

  // IDCT 选择：从 1/8 往 1/1 找第一个仍能覆盖目标尺寸的档位。
  // 不再强制 1.5x 超采样：旧的“像素撕裂”假设已经排除；更小的 IDCT
  // 输出能减少后级缩放/抖动输入。1/8 在 tjpgd 里是 DC-only，会跳过
  // 8x8 IDCT。源图小于目标时不放大，保持 1/1。
  constexpr uint64_t kWarnJpegSourcePixels = 2621440;
  const uint64_t source_pixels =
      static_cast<uint64_t>(src_w) * static_cast<uint64_t>(src_h);
  const uint64_t output_pixels =
      static_cast<uint64_t>(cover.dst_w) * static_cast<uint64_t>(cover.dst_h);
  const uint64_t crop_pixels =
      static_cast<uint64_t>(cover.src_w) * static_cast<uint64_t>(cover.src_h);
  const int mcu_w = jd.msx * 8;
  const int mcu_h = jd.msy * 8;
  const uint64_t mcus =
      ((static_cast<uint64_t>(src_w) + mcu_w - 1) / mcu_w) *
      ((static_cast<uint64_t>(src_h) + mcu_h - 1) / mcu_h);
  const char* sampling = "unknown";
  if (jd.ncomp == 1) {
    sampling = "gray";
  } else if (jd.msx == 2 && jd.msy == 2) {
    sampling = "4:2:0";
  } else if (jd.msx == 2 && jd.msy == 1) {
    sampling = "4:2:2";
  } else if (jd.msx == 1 && jd.msy == 1) {
    sampling = "4:4:4";
  }
  (void)output_pixels;  // 宿主测试的日志宏是空实现
  (void)crop_pixels;
  (void)mcus;
  (void)sampling;
  PAL_LOGI(TAG, "JPEG pixels source=%u crop=%u output=%u mcus=%u sampling=%s",
           static_cast<unsigned>(source_pixels),
           static_cast<unsigned>(crop_pixels),
           static_cast<unsigned>(output_pixels),
           static_cast<unsigned>(mcus), sampling);
  if (source_pixels > kWarnJpegSourcePixels) {
    PAL_LOGW(TAG,
             "JPEG source %u px > %u: tjpgd still scans every source MCU; "
             "decode may be slow",
             static_cast<unsigned>(source_pixels),
             static_cast<unsigned>(kWarnJpegSourcePixels));
  }
  int scale = 0;
  for (int candidate = 3; candidate >= 0; --candidate) {
    const int dw = src_w >> candidate;
    const int dh = src_h >> candidate;
    if (dw >= cover.dst_w && dh >= cover.dst_h) {
      scale = candidate;
      break;
    }
  }

  const int dec_w = src_w >> scale;
  const int dec_h = src_h >> scale;
  if (dec_w <= 0 || dec_h <= 0) {
    release_jpeg(ctx, pool, pool_owned);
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
  ctx.out_stage = static_cast<uint8_t*>(pal_internal_malloc(
      static_cast<size_t>(page_width) * kStageRows));
  gamma_rows = static_cast<float*>(
      pal_internal_malloc(sizeof(float) * 3 * static_cast<size_t>(page_width)));
  if (ctx.hbounds == nullptr || ctx.vbounds == nullptr || ctx.band == nullptr ||
      ctx.acc == nullptr || ctx.line == nullptr || gamma_rows == nullptr) {
    if (gamma_rows != nullptr) pal_internal_free(gamma_rows);
    release_jpeg(ctx, pool, pool_owned);
    return READER_ERR_NO_MEM;
  }
  if (ctx.out_stage == nullptr) {
    PAL_LOGW(TAG, "cannot allocate %d-row output stage; writing frame16 per row",
             kStageRows);
  }

  image::build_bounds(dx0, dx1 - dx0, cover.dst_w, ctx.hbounds);
  for (int i = 0; i <= cover.dst_w; ++i) ctx.hbounds[i] -= dx0;
  image::build_bounds(dy0, dy1 - dy0, cover.dst_h, ctx.vbounds);

  ctx.frame.gray = frame16;
  ctx.frame.buckets = nullptr;
  ctx.frame.width = page_width;
  ctx.frame.height = page_height;
  image::frame16_clear(ctx.frame);
  image::dither_init(ctx.dither, page_width, levels, floyd, gamma, gamma_rows);
  std::memset(ctx.acc, 0, sizeof(uint32_t) * static_cast<size_t>(cover.dst_w));

  const int64_t decode_start_us = pal_now_us();
  rc = jd_decomp(&jd, jpeg_out, static_cast<uint8_t>(scale));
  if (rc == JDR_OK) {
    flush_band(ctx);
    flush_stage(ctx);
  }
  const uint32_t decode_ms =
      static_cast<uint32_t>((pal_now_us() - decode_start_us) / 1000);
  const uint32_t stage_ms =
      static_cast<uint32_t>(ctx.stage_copy_us / 1000);
  (void)decode_ms;
  (void)stage_ms;
  PAL_LOGI(TAG, "JPEG soft=tjpgd decode=%u ms stage=%u ms pool=%s",
           decode_ms, stage_ms, use_dtcm ? "dtcm" : "sram");
  PAL_LOGI(TAG, "JPEG input=%u/%u bytes, reads=%u, read=%u ms",
           static_cast<unsigned>(ctx.input_bytes),
           static_cast<unsigned>(input_size > 0 ? input_size : 0),
           static_cast<unsigned>(ctx.input_reads),
           static_cast<unsigned>(ctx.input_read_us / 1000));

  pal_internal_free(gamma_rows);
  release_jpeg(ctx, pool, pool_owned);
  if (rc != JDR_OK) {
    PAL_LOGW(TAG, "jd_decomp failed (%d): %s", static_cast<int>(rc), path);
    return rc == JDR_MEM1 ? READER_ERR_NO_MEM : READER_ERR_NOT_SUPPORTED;
  }
  return READER_OK;
}

#if READER_JPEG_DTCM
struct DecodeJob {
  const char* path = nullptr;
  uint8_t* frame16 = nullptr;
  int page_w = 0;
  int page_h = 0;
  int levels = 16;
  bool floyd = false;
  float gamma = 1.0f;
  reader_err_t result = READER_FAIL;
};

DecodeJob s_job;
reader_sem_t s_job_ready = nullptr;
reader_sem_t s_job_done = nullptr;
reader_mutex_t s_job_mutex = nullptr;
bool s_worker_ready = false;

void jpeg_worker(void*) {
  for (;;) {
    if (!reader_sem_take(s_job_ready, PAL_WAIT_FOREVER)) continue;
    const DecodeJob job = s_job;  // 调用方持 mutex 并阻塞等待，拷贝安全
    s_job.result = render_jpeg_local(job.path, job.frame16, job.page_w,
                                     job.page_h, job.levels, job.floyd,
                                     job.gamma, true);
    reader_sem_give(s_job_done);
  }
}

reader_err_t start_jpeg_worker() {
  if (s_worker_ready) return READER_OK;

  s_job_ready = reader_sem_create(0);
  s_job_done = reader_sem_create(0);
  s_job_mutex = reader_mutex_create();
  if (s_job_ready == nullptr || s_job_done == nullptr ||
      s_job_mutex == nullptr) {
    if (s_job_ready != nullptr) reader_sem_delete(s_job_ready);
    if (s_job_done != nullptr) reader_sem_delete(s_job_done);
    if (s_job_mutex != nullptr) reader_mutex_delete(s_job_mutex);
    s_job_ready = nullptr;
    s_job_done = nullptr;
    s_job_mutex = nullptr;
    return READER_ERR_NO_MEM;
  }

  /* 解码必须固定在 core0，.dtcm_cpu0 是 core0 的本地 TCM。 */
  if (reader_task_create_on_core(0, jpeg_worker, "reader_jpeg", 8192, nullptr,
                                 5) != 0) {
    reader_sem_delete(s_job_ready);
    reader_sem_delete(s_job_done);
    reader_mutex_delete(s_job_mutex);
    s_job_ready = nullptr;
    s_job_done = nullptr;
    s_job_mutex = nullptr;
    return READER_ERR_NO_MEM;
  }

  s_worker_ready = true;
  PAL_LOGI(TAG, "jpeg worker started on core0, pool in .dtcm_cpu0");
  return READER_OK;
}
#endif

reader_err_t render_jpeg(const char* path, uint8_t* frame16, int page_width,
                         int page_height, int levels, bool floyd,
                         float gamma) {
#if READER_JPEG_DTCM
  if (s_worker_ready) {
    if (!reader_mutex_lock(s_job_mutex)) {
      return render_jpeg_local(path, frame16, page_width, page_height, levels,
                               floyd, gamma, false);
    }
    s_job.path = path;
    s_job.frame16 = frame16;
    s_job.page_w = page_width;
    s_job.page_h = page_height;
    s_job.levels = levels;
    s_job.floyd = floyd;
    s_job.gamma = gamma;
    s_job.result = READER_FAIL;
    reader_sem_give(s_job_ready);
    if (!reader_sem_take(s_job_done, PAL_WAIT_FOREVER)) {
      s_job.result = READER_FAIL;
    }
    const reader_err_t result = s_job.result;
    reader_mutex_unlock(s_job_mutex);
    return result;
  }
#endif
  return render_jpeg_local(path, frame16, page_width, page_height, levels,
                           floyd, gamma, false);
}

reader_err_t render_bmp(const char* path, uint8_t* frame16, int page_width,
                        int page_height, int levels, bool floyd, float gamma) {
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
      err = reader::bmp::render_24bit_gray(data, size, info, frame16,
                                           page_width, page_height, levels,
                                           floyd, gamma);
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

reader_err_t image_worker_init() {
#if READER_JPEG_DTCM
  return start_jpeg_worker();
#else
  return READER_ERR_NOT_SUPPORTED;
#endif
}

reader_err_t render_image_file(const char* path, uint8_t kind, uint8_t* frame16,
                               int page_width, int page_height, int levels,
                               bool floyd, float gamma) {
  if (path == nullptr || frame16 == nullptr || page_width <= 0 ||
      page_height <= 0 || (levels != 4 && levels != 16)) {
    return READER_ERR_INVALID_ARG;
  }
  if (kind == kImageJpeg) {
    const reader_err_t result =
        render_jpeg(path, frame16, page_width, page_height, levels, floyd,
                    gamma);
    if (result != READER_ERR_NOT_SUPPORTED) return result;
    // tjpgd 只支持 baseline（SOF0/SOF1）。progressive（SOF2）等格式
    // 交给 stb_image 兜底；它解码成灰度后再走同一条 render_gray。
    PAL_LOGW(TAG, "tjpgd unsupported, trying progressive decoder: %s", path);
    return render_progressive_jpeg(path, frame16, page_width, page_height,
                                   levels, floyd, gamma);
  }
  if (kind == kImageBmp) {
    return render_bmp(path, frame16, page_width, page_height, levels, floyd,
                      gamma);
  }
  return READER_ERR_NOT_SUPPORTED;
}

}  // namespace reader::epub
