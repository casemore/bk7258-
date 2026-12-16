// READER —— CP936（GBK）码表入口。
//
// 码表本身**不打进本工程**：FatFs 配的是 FF_CODE_PAGE=936，`ffunicode.c` 里的
// 那张 CP936 表为了解析中文文件名本来就已经链进固件了。这里只声明它的两个
// 查表函数，正文转码和文件名转码共用同一份表，省掉几十 KB flash。
//
// 注意：`ff_oem2uni`/`ff_uni2oem` 在 ff.h 里声明，但 ff.h 会带进一堆 FatFs
// 宏和 `FF_SYNC_t`（依赖 FreeRTOS 类型），所以这里自己声明，不 include ff.h。

#pragma once

namespace reader::gbk {

// FatFs 的 OEM 代码页编号（CP936 = 简体中文 GBK）。
constexpr unsigned short kCodePage = 936;

}  // namespace reader::gbk

extern "C" {

// OEM（CP936）-> Unicode；无对应字符返回 0。
unsigned short ff_oem2uni(unsigned short oem, unsigned short cp);

// Unicode -> OEM（CP936）；无对应字符返回 0。
unsigned short ff_uni2oem(unsigned short uni, unsigned short cp);
}