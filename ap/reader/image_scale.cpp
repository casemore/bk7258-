#include "image_scale.h"

#include <algorithm>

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

Cover compute_contain(int src_w, int src_h, int page_w, int page_h) {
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

  // 只缩小，不裁剪：按较小的缩放比贴合页面，另一边留白。
  const long long ratio_w = static_cast<long long>(page_w) * src_h;  // page_w/src_w
  const long long ratio_h = static_cast<long long>(page_h) * src_w;  // page_h/src_h
  c.src_w = src_w;
  c.src_h = src_h;
  c.src_x0 = 0;
  c.src_y0 = 0;
  if (ratio_w <= ratio_h) {
    c.dst_w = page_w;
    c.dst_h = static_cast<int>(
        (static_cast<long long>(src_h) * page_w) / src_w);
    c.offset_x = 0;
    c.offset_y = (page_h - c.dst_h) / 2;
  } else {
    c.dst_h = page_h;
    c.dst_w = static_cast<int>(
        (static_cast<long long>(src_w) * page_h) / src_h);
    c.offset_x = (page_w - c.dst_w) / 2;
    c.offset_y = 0;
  }
  if (c.dst_w < 1) c.dst_w = 1;
  if (c.dst_h < 1) c.dst_h = 1;
  c.scaled = true;
  return c;
}

Cover compute_fill(int src_w, int src_h, int page_w, int page_h) {
  Cover c;
  if (src_w <= 0 || src_h <= 0 || page_w <= 0 || page_h <= 0) return c;

  // 比较 page_w/src_w 与 page_h/src_h，避免浮点。
  const long long ratio_w = static_cast<long long>(page_w) * src_h;
  const long long ratio_h = static_cast<long long>(page_h) * src_w;

  if (ratio_w >= ratio_h) {
    if (page_w < src_w) {
      // 宽度贴合页面后仍高于页面：按宽度缩，再垂直居中裁剪。
      c.dst_w = page_w;
      const long long scaled_h =
          (static_cast<long long>(src_h) * page_w + src_w - 1) / src_w;
      c.dst_h = static_cast<int>(min_ll(scaled_h, page_h));
      const long long crop_h =
          (static_cast<long long>(c.dst_h) * src_w + page_w - 1) / page_w;
      c.src_w = src_w;
      c.src_h = static_cast<int>(min_ll(crop_h, src_h));
      c.src_y0 = (src_h - c.src_h) / 2;
      c.offset_y = (page_h - c.dst_h) / 2;
      c.scaled = true;
    } else {
      // 不放大：只裁掉超过页面的部分。
      c.src_w = std::min(src_w, page_w);
      c.src_h = std::min(src_h, page_h);
      c.src_x0 = (src_w - c.src_w) / 2;
      c.src_y0 = (src_h - c.src_h) / 2;
      c.dst_w = c.src_w;
      c.dst_h = c.src_h;
      c.offset_x = (page_w - c.dst_w) / 2;
      c.offset_y = (page_h - c.dst_h) / 2;
    }
  } else {
    if (page_h < src_h) {
      // 高度贴合页面后仍宽于页面：按高度缩，再水平居中裁剪。
      c.dst_h = page_h;
      const long long scaled_w =
          (static_cast<long long>(src_w) * page_h + src_h - 1) / src_h;
      c.dst_w = static_cast<int>(min_ll(scaled_w, page_w));
      const long long crop_w =
          (static_cast<long long>(c.dst_w) * src_h + page_h - 1) / page_h;
      c.src_h = src_h;
      c.src_w = static_cast<int>(min_ll(crop_w, src_w));
      c.src_x0 = (src_w - c.src_w) / 2;
      c.offset_x = (page_w - c.dst_w) / 2;
      c.scaled = true;
    } else {
      c.src_w = std::min(src_w, page_w);
      c.src_h = std::min(src_h, page_h);
      c.src_x0 = (src_w - c.src_w) / 2;
      c.src_y0 = (src_h - c.src_h) / 2;
      c.dst_w = c.src_w;
      c.dst_h = c.src_h;
      c.offset_x = (page_w - c.dst_w) / 2;
      c.offset_y = (page_h - c.dst_h) / 2;
    }
  }
  return c;
}

Cover compute_fit(ImageFit fit, int src_w, int src_h, int page_w, int page_h) {
  return fit == ImageFit::Contain ? compute_contain(src_w, src_h, page_w, page_h)
                                  : compute_fill(src_w, src_h, page_w, page_h);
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
  if (row == nullptr || bounds == nullptr || luma == nullptr || dst_count <= 0) return;

  // 放大时源区间会出现空区间（bounds[i] == bounds[i+1]）。直接取 row[x0]
  // 等价于最近邻且整体偏半像素，边缘会呈阶梯/错位；这里改成按目标像素
  // 中心做双线性插值。缩小仍用 box 平均，避免摩尔纹。
  const int src_count = bounds[dst_count] - bounds[0];
  if (src_count > 0 && src_count < dst_count) {
    const long long denom = 2LL * dst_count;
    for (int i = 0; i < dst_count; ++i) {
      const long long center = (2LL * i + 1) * src_count;
      int x0 = static_cast<int>(center / denom);
      const long long frac = center % denom;
      int x1 = x0 + 1;
      if (x1 >= src_count) x1 = src_count - 1;
      const long long value =
          static_cast<long long>(row[x0]) * (denom - frac) +
          static_cast<long long>(row[x1]) * frac;
      luma[i] = static_cast<uint8_t>((value + denom / 2) / denom);
    }
    return;
  }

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
