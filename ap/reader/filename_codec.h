#pragma once

// SD 卡文件名编码转换。
//
// FatFs 的 API 在 FF_LFN_UNICODE=0 时按 OEM 代码页返回/接收文件名。
// 本 SDK 用 FF_CODE_PAGE=936（GBK），所以：
//   * bk_vfs_readdir / open / stat 的路径字节是 GBK；
//   * 界面与日志是 UTF-8。
// 目录项只在显示前转成 UTF-8；Entry::path 保持 GBK 原样，直接交给
// bk_vfs_* 使用（FatFs 会再转回盘上的 UTF-16 LFN）。

#include <string>
#include <string_view>

namespace reader::text {

// GBK -> UTF-8。非法/无法映射的字节替换为 U+FFFD。
std::string gbk_to_utf8(std::string_view gbk);

// UTF-8 -> GBK。供将来从界面/CLI 生成路径使用；无法映射的码点用 '?'。
std::string utf8_to_gbk(std::string_view utf8);

}  // namespace reader::text
