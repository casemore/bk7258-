# 随仓库分发的 3 级灰度字库

本目录提供一个可直接复制到 SD 卡的可用字库，解决“仓库里没有字库、字体格式说不清”的可复现性问题。

## 文件

| 文件 | 大小 | 格式 | 字符数 | 说明 |
| --- | --- | --- | --- | --- |
| `Siyuan-Song-36-3gray.rfont` | 10,267,779 B | `RFONT1` v1，文件头 `bpp=2`（2bpp 打包） | 30,847 | 思源宋体 36 px，TextAA 用 3 级灰度 |

SHA-256：

```text
a59c0fe3a6ce52eae15dbf2b681477b673258bcb4a5dc59b0668afc3f2dd1748  Siyuan-Song-36-3gray.rfont
```

> 这里的“3gray / 3 级灰度”指像素只有 **0（无墨）、1（中间灰）、3（全墨）**
> 三种覆盖度；容器仍是 **2bpp 打包（每像素 2 bit）**，所以 `.rfont`
> 文件头第 10 字节是 `2`，不是 `3`。

## 使用

设备扫描的是 SD 卡上的：

```text
/sdcard/reader/fonts/*.rfont
```

也就是把文件放到 SD 卡根目录下的 `reader/fonts/` 目录（该目录是系统保留目录，文件浏览器不显示）：

```bash
mkdir -p /path/to/sdcard/reader/fonts
cp fonts/Siyuan-Song-36-3gray.rfont /path/to/sdcard/reader/fonts/
```

插卡开机后进入：

```text
设置 → 阅读 → 阅读字体
```

点击即可在该目录的 3gray 字库之间轮换，选择会写入 KV，下次开机自动加载。
固件只接受文件头 `bpp=2` 的 packed 2bpp 字库；旧的 1bpp `.rfont` 会打印警告并跳过。
如果没有可用的 SD 字库，固件仍可用内置 1bpp 保底字体启动，但该字体只有 212 字形且
没有中间灰，阅读页会按 0/3 两级走 TextAA 波形，不能代表正常的灰阶阅读效果。

## 来源与许可

- 生成源字体：`SourceHanSerifCN-Bold-2.otf`（思源宋体 / Source Han Serif CN Bold，
  Adobe，SIL Open Font License 1.1），`--face-index 0`。
- 本仓库分发的是由该字体栅格化得到的位图字库；许可全文见
  [`../licenses/OFL-1.1.txt`](../licenses/OFL-1.1.txt)。

## 复现生成

生成工具源码已随仓库放在 [`../tools/fontconv/`](../tools/fontconv/)（依赖 FreeType 2）：

```bash
cmake -S tools/fontconv -B tools/fontconv/build
cmake --build tools/fontconv/build
```

生成同样的字库：

```bash
tools/fontconv/build/fontconv \
  --font /path/to/SourceHanSerifCN-Bold-2.otf \
  --face-index 0 \
  --size 36 \
  --render gray3 \
  --format rfont \
  --name Siyuan-Song-36-3gray \
  --output Siyuan-Song-36-3gray \
  --all
```

`--render gray3` 使用 FreeType 灰度渲染后直接量化到 0/1/3 三档，并默认启用
autohinter（`--hinting force`）；不要用 `--render mono` 生成给 TextAA 阅读页用的字库。

已按上述参数重新生成校验：产物 30,847 字形（365 个源字体缺字），SHA-256 与仓库内
`Siyuan-Song-36-3gray.rfont` 完全一致。

## `.rfont` 文件格式（`reader_font.cpp` 当前读取的版本）

所有整数为小端：

| 偏移 | 大小 | 字段 |
| --- | --- | --- |
| 0 | 8 | 魔数 `RFONT1\0\0` |
| 8 | 2 | 版本，固定 `1` |
| 10 | 1 | `bpp`，固定 `2`（packed 2bpp；`3gray` 只用值 0/1/3） |
| 11 | 1 | 保留 |
| 12 | 2 | `pixel_size` |
| 14 | 2 | `line_height` |
| 16 | 2 | `ascender` |
| 18 | 2 | `descender`（绝对值，正数） |
| 20 | 4 | 字形数 `glyph_count` |
| 24 | 4 | 位图字节数 `bitmap_size` |
| 28 | 4 | 字形表偏移 `glyphs_offset`（当前为 40） |
| 32 | 4 | 位图偏移 `bitmap_offset`（= glyphs_offset + count * 24） |
| 36 | 4 | 文件总字节数 |

字形表每项 24 字节（含结构体对齐填充）：
`codepoint(u32), width(u16), height(u16), bearing_x(i16), bearing_y(i16),
advance(i16), padding(u16=0), offset(u32), size(u32)`。
位图按行 MSB 在上、每像素 2 bit（每字节 4 像素）；每个字形的
`size == ((width + 3) / 4) * height`。字形按 `codepoint` 升序排列。
