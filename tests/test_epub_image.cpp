// EPUB 插图渲染的宿主测试。
//
// 从 fixtures/epub3_deflate.epub（deflate）里用本项目的 ZIP/tinfl 取出
// photo.jpg 和 cover.bmp，再走真正的 tjpgd / bmp_decoder 渲染成
// 480x800 的 16 级灰度帧。验证的是：JPEG 流式解码能完成、裁剪/缩放后
// 内容确实落在页面里、未覆盖区域保持白色。

#include <algorithm>
#include <cassert>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <string_view>
#include <utility>

#include "epub_image.h"
#include "epub_meta.h"
#include "epub_zip.h"
#include "image_scale.h"
#include "pal/pal_file.h"

#ifndef EPUB_FIXTURE_DIR
#error "EPUB_FIXTURE_DIR must point at projects/reader/tests/fixtures"
#endif

namespace {

constexpr int kWidth = 480;
constexpr int kHeight = 800;

struct Memory {
  std::string bytes;
};

size_t memory_read(void* ctx, uint64_t offset, void* dst, size_t size) {
  auto* memory = static_cast<Memory*>(ctx);
  if (offset > memory->bytes.size()) return 0;
  const size_t count = std::min<size_t>(
      size, memory->bytes.size() - static_cast<size_t>(offset));
  std::memcpy(dst, memory->bytes.data() + offset, count);
  return count;
}

bool read_file(const std::string& path, std::string& out) {
  FILE* file = std::fopen(path.c_str(), "rb");
  if (file == nullptr) return false;
  std::fseek(file, 0, SEEK_END);
  const long size = std::ftell(file);
  std::fseek(file, 0, SEEK_SET);
  if (size < 0) {
    std::fclose(file);
    return false;
  }
  out.assign(static_cast<size_t>(size), '\0');
  const bool ok = out.empty() || std::fread(out.data(), 1, out.size(), file) == out.size();
  std::fclose(file);
  return ok;
}

bool write_file(const std::string& path, std::string_view data) {
  FILE* file = std::fopen(path.c_str(), "wb");
  if (file == nullptr) return false;
  const bool ok = data.empty() || std::fwrite(data.data(), 1, data.size(), file) == data.size();
  return std::fclose(file) == 0 && ok;
}

// 用本项目自己的 ZIP 实现（含 deflate）从夹具里取出一张图。
std::string extract(const reader::epub::ZipArchive& archive, const char* name) {
  const reader::epub::ZipEntry* entry = archive.find(name);
  assert(entry != nullptr);
  reader::epub::String data;
  assert(archive.read_all(*entry, data, 8 * 1024 * 1024) == reader::epub::Status::Ok);
  return std::string(data.data(), data.size());
}

void check_frame(const uint8_t* frame16) {
  int dark = 0;
  int bright = 0;
  for (int i = 0; i < kWidth * kHeight; ++i) {
    if (frame16[i] <= 3) ++dark;
    if (frame16[i] >= 12) ++bright;
  }
  // 图里既有深色条纹/描边，也有白色底；两边都必须真的出现。
  assert(dark > kWidth * kHeight / 100);
  assert(bright > kWidth * kHeight / 100);
}

// 商业 EPUB 常见的 4 张霍夫曼表（DC0/DC1/AC0/AC1）。JD_FASTDECODE=2 下每张表都要
// 一块 1<<HUFF_BIT 的 LUT，工作池 8 KiB 时这类图在 jd_prepare 里直接 JDR_MEM1。
// fixtures/four_tables.jpg 是 64x48 的彩色 JPEG，只有 641 字节，但正好带四张表。
void check_four_tables() {
  const std::string path = std::string(EPUB_FIXTURE_DIR) + "/four_tables.jpg";
  auto* frame16 = static_cast<uint8_t*>(std::malloc(kWidth * kHeight));
  assert(frame16 != nullptr);
  std::memset(frame16, 15, kWidth * kHeight);
  assert(reader::epub::render_image_file(path.c_str(), reader::epub::kImageJpeg,
                                         frame16, kWidth, kHeight, true, 1.0f) ==
         READER_OK);
  // 64x48 比页面小：不放大，1:1 居中，四周留白。
  const int off_x = (kWidth - 64) / 2;
  const int off_y = (kHeight - 48) / 2;
  assert(frame16[0] == 15);
  // 块内是红底 + 深蓝竖条，灰度必须真的分层（不要求具体列，JPEG 4:2:0 会把
  // 4 像素宽的条纹抹开）。
  int lo = 255;
  int hi = 0;
  for (int y = off_y; y < off_y + 48; ++y) {
    for (int x = off_x; x < off_x + 64; ++x) {
      const int v = frame16[static_cast<size_t>(y) * kWidth + x];
      if (v < lo) lo = v;
      if (v > hi) hi = v;
    }
  }
  assert(lo <= 3);
  assert(hi >= 4);
  assert(frame16[static_cast<size_t>(off_y - 1) * kWidth + off_x] == 15);
  std::free(frame16);
}

// progressive JPEG：tjpgd 会返回 JDR_FMT3，必须由 stb_image 兜底。
// fixtures/progressive.jpg 是 four_tables.jpg 转成的 SOF2 文件。
void check_progressive() {
  const std::string path = std::string(EPUB_FIXTURE_DIR) + "/progressive.jpg";
  auto* frame16 = static_cast<uint8_t*>(std::malloc(kWidth * kHeight));
  assert(frame16 != nullptr);
  std::memset(frame16, 15, kWidth * kHeight);
  assert(reader::epub::render_image_file(path.c_str(), reader::epub::kImageJpeg,
                                         frame16, kWidth, kHeight, true, 1.0f) ==
         READER_OK);

  const int off_x = (kWidth - 64) / 2;
  const int off_y = (kHeight - 48) / 2;
  int lo = 255;
  int hi = 0;
  for (int y = off_y; y < off_y + 48; ++y) {
    for (int x = off_x; x < off_x + 64; ++x) {
      const int v = frame16[static_cast<size_t>(y) * kWidth + x];
      if (v < lo) lo = v;
      if (v > hi) hi = v;
    }
  }
  assert(lo <= 3);
  assert(hi >= 4);
  assert(frame16[0] == 15);
  assert(frame16[static_cast<size_t>(off_y - 1) * kWidth + off_x] == 15);
  std::free(frame16);
}

// 640x480 横图 contain 到 480x800：缩小为 480x360，上下留白。
// 旧实现 baseline 走 cover（裁成 288x480 再放大，垂直空区间留白行），
// progressive 则只做中心裁剪、不缩放。这里检查图像区域每一行都有内容，
// 且上下确实留白。
void check_upscale(const char* name) {
  const std::string path = std::string(EPUB_FIXTURE_DIR) + "/" + name;
  auto* frame16 = static_cast<uint8_t*>(std::malloc(kWidth * kHeight));
  assert(frame16 != nullptr);
  std::memset(frame16, 15, kWidth * kHeight);
  assert(reader::epub::render_image_file(path.c_str(), reader::epub::kImageJpeg,
                                         frame16, kWidth, kHeight, true, 1.0f) ==
         READER_OK);

  const reader::image::Cover cover =
      reader::image::compute_contain(640, 480, kWidth, kHeight);
  assert(cover.dst_w == kWidth);
  assert(cover.dst_h > 0 && cover.dst_h < kHeight);
  for (int y = cover.offset_y; y < cover.offset_y + cover.dst_h; ++y) {
    bool has_ink = false;
    for (int x = 0; x < cover.dst_w; ++x) {
      if (frame16[static_cast<size_t>(y) * kWidth + x] < 15) {
        has_ink = true;
        break;
      }
    }
    assert(has_ink);
  }
  assert(frame16[0] == 15);
  assert(frame16[static_cast<size_t>(cover.offset_y - 1) * kWidth + kWidth / 2] ==
         15);
  assert(frame16[static_cast<size_t>(cover.offset_y + cover.dst_h) * kWidth +
                 kWidth / 2] == 15);
  std::free(frame16);
}

// 1374x2048 progressive：这张图的默认 stb 峰值约 15 MB，会 OOM；本地
// Y-only 补丁后峰值约 8.1 MiB。这里同时验证 contain 缩放和 Y 通道内容。
void check_large_progressive() {
  const std::string path =
      std::string(EPUB_FIXTURE_DIR) + "/progressive_large.jpg";
  auto* frame16 = static_cast<uint8_t*>(std::malloc(kWidth * kHeight));
  assert(frame16 != nullptr);
  std::memset(frame16, 15, kWidth * kHeight);
  assert(reader::epub::render_image_file(path.c_str(), reader::epub::kImageJpeg,
                                         frame16, kWidth, kHeight, true, 1.0f) ==
         READER_OK);

  const reader::image::Cover cover =
      reader::image::compute_contain(1374, 2048, kWidth, kHeight);
  assert(cover.dst_w == kWidth);
  assert(cover.dst_h > 0 && cover.dst_h < kHeight);
  for (int y = cover.offset_y; y < cover.offset_y + cover.dst_h; ++y) {
    bool has_ink = false;
    for (int x = 0; x < cover.dst_w; ++x) {
      if (frame16[static_cast<size_t>(y) * kWidth + x] < 15) {
        has_ink = true;
        break;
      }
    }
    assert(has_ink);
  }
  assert(frame16[0] == 15);
  std::free(frame16);
}

}  // namespace

int main() {
  const std::string book_path = std::string(EPUB_FIXTURE_DIR) + "/epub3_deflate.epub";
  std::string book;
  assert(read_file(book_path, book));

  Memory memory{std::move(book)};
  reader::epub::ZipIo io{&memory, memory_read, memory.bytes.size()};
  reader::epub::ZipArchive archive;
  assert(archive.open(io) == reader::epub::Status::Ok);

  const std::string jpeg = extract(archive, "OEBPS/Images/photo.jpg");
  const std::string bmp = extract(archive, "OEBPS/Images/cover.bmp");
  const std::string jpeg_path = "/tmp/reader_epub_test_photo.jpg";
  const std::string bmp_path = "/tmp/reader_epub_test_cover.bmp";
  assert(write_file(jpeg_path, jpeg));
  assert(write_file(bmp_path, bmp));

  auto* frame16 = static_cast<uint8_t*>(std::malloc(kWidth * kHeight));
  assert(frame16 != nullptr);

  // JPEG：320x240，cover 到 480x800 需要按高度放大、左右裁剪。
  std::memset(frame16, 7, kWidth * kHeight);
  assert(reader::epub::render_image_file(jpeg_path.c_str(), reader::epub::kImageJpeg,
                                         frame16, kWidth, kHeight, true, 1.0f) ==
         READER_OK);
  check_frame(frame16);

  // 4 张霍夫曼表（DC0/DC1/AC0/AC1）：LUT 会把工作池撑到 8 KiB 以上，
  // 池子太小这里会返回 READER_ERR_NOT_SUPPORTED（真实商业书踩过）。
  check_four_tables();

  // progressive JPEG（SOF2）：tjpgd 不支持，走 stb_image 兜底。
  check_progressive();

  // 放大路径：baseline 和 progressive 都必须真正缩放，且不能有白行。
  check_upscale("upscale_baseline.jpg");
  check_upscale("upscale_progressive.jpg");

  // 2.8 MP progressive：验证 Y-only 低内存解码 + contain 缩放。
  check_large_progressive();

  // BMP：300x400，两轴都装得下 → 1:1 居中，四角留白。
  std::memset(frame16, 0, kWidth * kHeight);
  assert(reader::epub::render_image_file(bmp_path.c_str(), reader::epub::kImageBmp,
                                         frame16, kWidth, kHeight, true, 1.0f) ==
         READER_OK);
  check_frame(frame16);
  assert(frame16[0] == 15);
  assert(frame16[kWidth - 1] == 15);
  assert(frame16[(kHeight - 1) * kWidth] == 15);

  std::free(frame16);
  std::remove(jpeg_path.c_str());
  std::remove(bmp_path.c_str());
  std::printf("PASS epub image\n");
  return 0;
}
