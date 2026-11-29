#include "image_scale.h"

namespace reader::image {
namespace {

long long min_ll(long long a, long long b) { return a < b ? a : b; }

}  // namespace

Cover compute_cover(int src_w, int src_h, int page_w, int page_h) {
  Cover c;
  if (src_w <= 0 || src_h <= 0 || page_w <= 0 || page_h <= 0) return c;

  // 两边都装得下：1:1 居中，不放大。
  if (src_w <= page_w && src_h <= page_h) {
    c.src_w = src_w;
    c.src_h = src_h;
    c.dst_w = src_w;
    c.dst_h = src_h;
    c.offset_x = (page_w - src_w) / 2;
    c.offset_y = (page_h - src_h) / 2;
    return c;
  }

  // 填满页面：选缩放比更大的那根轴贴合（= page/src 更小的那根），
  // 另一根按比例算出后用中心窗口裁掉多出来的部分。先裁后缩等价于先缩后裁。
  const long long ratio_w = static_cast<long long>(page_w) * src_h;  // page_w/src_w
  const long long ratio_h = static_cast<long long>(page_h) * src_w;  // page_h/src_h

  if (ratio_w >= ratio_h) {
    // 宽度贴合。
    const long long scaled_h =
        (static_cast<long long>(src_h) * page_w + src_w / 2) / src_w;
    c.src_w = src_w;
    c.dst_w = page_w;
    c.offset_x = 0;
    c.dst_h = static_cast<int>(min_ll(scaled_h, page_h));
    const long long used_h =
        (static_cast<long long>(c.dst_h) * src_w + page_w / 2) / page_w;
    c.src_h = static_cast<int>(min_ll(used_h, src_h));
    c.src_y0 = static_cast<int>((src_h - c.src_h) / 2);
    c.offset_y = (page_h - c.dst_h) / 2;
  } else {
    // 高度贴合。
    const long long scaled_w =
        (static_cast<long long>(src_w) * page_h + src_h / 2) / src_h;
    c.src_h = src_h;
    c.dst_h = page_h;
    c.offset_y = 0;
    c.dst_w = static_cast<int>(min_ll(scaled_w, page_w));
    const long long used_w =
        (static_cast<long long>(c.dst_w) * src_h + page_h / 2) / page_h;
    c.src_w = static_cast<int>(min_ll(used_w, src_w));
    c.src_x0 = static_cast<int>((src_w - c.src_w) / 2);
    c.offset_x = (page_w - c.dst_w) / 2;
  }
  c.scaled = true;
  return c;
}

void build_bounds(int src_begin, int src_count, int dst_count, int* bounds) {
  if (bounds == nullptr) return;
  if (dst_count <= 0) {
    bounds[0] = src_begin;
    return;
  }
  for (int i = 0; i <= dst_count; ++i) {
    bounds[i] = src_begin + static_cast<int>(
                                (static_cast<long long>(i) * src_count) / dst_count);
  }
  // 右端闭合到源区间末尾，最后几个源像素不会被丢掉。
  bounds[dst_count] = src_begin + src_count;
}

void scale_row_yuyv(const uint8_t* row, const int* bounds, int dst_count, int y_index,
                    uint8_t* luma) {
  for (int i = 0; i < dst_count; ++i) {
    const int x0 = bounds[i];
    const int x1 = bounds[i + 1];
    const size_t base = static_cast<size_t>(x0) * 2 + static_cast<size_t>(y_index);
    if (x1 <= x0 + 1) {
      luma[i] = row[base];
      continue;
    }
    unsigned sum = 0;
    for (int x = x0; x < x1; ++x) {
      sum += row[static_cast<size_t>(x) * 2 + static_cast<size_t>(y_index)];
    }
    luma[i] = static_cast<uint8_t>(
        (sum + static_cast<unsigned>(x1 - x0) / 2) / static_cast<unsigned>(x1 - x0));
  }
}

void scale_row_gray(const uint8_t* row, const int* bounds, int dst_count, uint8_t* luma) {
  for (int i = 0; i < dst_count; ++i) {
    const int x0 = bounds[i];
    const int x1 = bounds[i + 1];
    if (x1 <= x0 + 1) {
      luma[i] = row[x0];
      continue;
    }
    unsigned sum = 0;
    for (int x = x0; x < x1; ++x) sum += row[x];
    luma[i] = static_cast<uint8_t>(
        (sum + static_cast<unsigned>(x1 - x0) / 2) / static_cast<unsigned>(x1 - x0));
  }
}

void copy_row_yuyv(const uint8_t* row, int count, int y_index, uint8_t* luma) {
  for (int i = 0; i < count; ++i) {
    luma[i] = row[static_cast<size_t>(i) * 2 + static_cast<size_t>(y_index)];
  }
}

}  // namespace reader::image
