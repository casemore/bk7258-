#pragma once

// 图片几何与行缩放 —— 从"解码器给出的原始分辨率"走到"480x800 页面的 16 级灰度"。
//
// 纯计算：不分配内存、不碰 EPD、不依赖 SDK，固件与宿主单测共用同一份。
// 供 JPEG 行模式（YUYV 条带）和 tjpgd（灰度/RGB 行）两种后端调用。

#include <cstddef>
#include <cstdint>

namespace reader::image {

// 图片显示方式：Fill = 当前填充（cover 到页面、居中裁剪、绝不放大）；
// Contain = 缩放完整显示（只缩小不放大、居中留白，整张图都在页面内）。
enum class ImageFit : uint8_t { Fill = 0, Contain = 1 };

// cover 几何：填满页面后居中裁剪；两边都装得下时 1:1 不放大、居中留白。
// 只有一轴溢出时按较大的缩放比贴合
// （此时另一轴可能被放大，例如 400x2000 的竖长图进 480x800）。
struct Cover {
  int src_x0 = 0;       // 源图裁剪起点
  int src_y0 = 0;
  int src_w = 0;        // 参与映射的源像素数
  int src_h = 0;
  int dst_w = 0;        // 输出像素数（<= 页面尺寸）
  int dst_h = 0;
  int offset_x = 0;     // 输出在页面中的落点（居中）
  int offset_y = 0;
  bool scaled = false;  // 是否需要重采样（false = 1:1 裁剪）
};

Cover compute_cover(int src_w, int src_h, int page_w, int page_h);

// contain 几何：完整显示整张图，只缩小不放大，居中留白。
// 与 compute_cover 不同，它会保留全部源像素，不做中心裁剪；
// 图片查看器/插图使用这个版本，避免横图被裁成窄条后大幅放大。
Cover compute_contain(int src_w, int src_h, int page_w, int page_h);

// fill 几何：cover 到页面，
// 但绝不放大。能填满就居中裁掉超出部分；某一轴装不下就留白。
// 与 compute_cover 的区别：不会为了填满而把小图/窄图放大。
Cover compute_fill(int src_w, int src_h, int page_w, int page_h);

// 按显示方式选择几何（Fill -> compute_fill，Contain -> compute_contain）。
Cover compute_fit(ImageFit fit, int src_w, int src_h, int page_w, int page_h);

// bounds[i] = src_begin + i * src_count / dst_count，长度 dst_count + 1。
// 目标像素 i 取源区间 [bounds[i], bounds[i+1]) 的 box 平均；
// 源行方向（垂直）也用同一函数，得到每个目标行覆盖的源行区间。
void build_bounds(int src_begin, int src_count, int dst_count, int* bounds);

// 行内缩放。bounds 见上，指向该行。
//
// y_index：YUYV 里 Y 在像素对内的字节下标。BK 硬件默认输出 YUYV =
// (Y0,U,Y1,V) → 0；若实测拿到的是 (Cb,Y,Cr,Y) → 1。第一次跑通时确认一次，
// 之后固定。灰度行（tjpgd JD_FORMAT_Grayscale）用 scale_row_gray。
void scale_row_yuyv(const uint8_t* row, const int* bounds, int dst_count, int y_index,
                    uint8_t* luma);
void scale_row_gray(const uint8_t* row, const int* bounds, int dst_count, uint8_t* luma);

// 1:1 取亮度。
void copy_row_yuyv(const uint8_t* row, int count, int y_index, uint8_t* luma);

}  // namespace reader::image
