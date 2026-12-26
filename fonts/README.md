# 思源宋体原生三灰度字库

将本目录的五个 `.rfont` 文件复制到 SD 卡根目录下的 `reader/fonts/`。五档共 37.12 MiB，每档包含相同的 30,847 个字形。固件使用 FreeType 预先生成的原生点阵，每次只把一个字号的字形表和位图加载到 PSRAM。

| 字号 | 文件 | 文件大小（字节） |
| --- | --- | ---: |
| 26 px | `Siyuan-Song-26-3gray.rfont` | 6,021,630 |
| 28 px | `Siyuan-Song-28-3gray.rfont` | 6,562,680 |
| 30 px | `Siyuan-Song-30-3gray.rfont` | 7,708,348 |
| 32 px | `Siyuan-Song-32-3gray.rfont` | 8,367,400 |
| 36 px | `Siyuan-Song-36-3gray.rfont` | 10,267,779 |

## 使用

- 未保存过字体偏好时，固件优先加载思源宋体，默认 32 px。旧版已保存的字号继续生效。
- 在「设置 → 阅读排版」中点击「正文字体」切换字体，点击「正文字号」按从小到大的顺序循环。选择会在重启后恢复。
- 同一字体的文件命名为 `字体名-字号-3gray.rfont`，字号应与文件头一致。未安装的字号会跳过，恢复时优先使用最接近的可用字号。只装 36 px 文件时只能使用 36 px。
- 没有可用 SD 字库时，内置黑体以原生 24 px、1bpp 显示。主动选择内置黑体后会保留这一选择。

## 来源与校验

原字体为 Adobe 的 `SourceHanSerifCN-Bold-2.otf`，使用 SIL Open Font License 1.1。许可全文见 [OFL-1.1.txt](../licenses/OFL-1.1.txt)。

Copyright 2017 Adobe Systems Incorporated (http://www.adobe.com/), with Reserved Font Name 'Source'.

SHA-256

```text
5712e7758b1534f6b74978e8be90b4b1941967cce09a630ba3ed07226364e4b7  Siyuan-Song-26-3gray.rfont
135132d02486f10eaa13324b98f6e77375fab01eb2a59166c8816e0afdaf8e5c  Siyuan-Song-28-3gray.rfont
7843263916cc124882a435ffa3e9aa76a60a9f60a6920e2e865f1c280ed22d96  Siyuan-Song-30-3gray.rfont
9d613481a284e3f43ef66b5d400578af8b112ec725fd6a8ec6b0ea42e776a7f0  Siyuan-Song-32-3gray.rfont
a59c0fe3a6ce52eae15dbf2b681477b673258bcb4a5dc59b0668afc3f2dd1748  Siyuan-Song-36-3gray.rfont
```

## 重新生成

在项目根目录使用 FreeType 2 和仓库中的转换工具。默认的 `gray3` 模式使用自动微调，只产生 0、1、3 三档墨色覆盖度。

```bash
cmake -S tools/fontconv -B tools/fontconv/build
cmake --build tools/fontconv/build
for px in 26 28 30 32 36; do
  tools/fontconv/build/fontconv \
    --font /path/to/SourceHanSerifCN-Bold-2.otf --face-index 0 \
    --size "$px" --render gray3 --format rfont --all \
    --output "fonts/Siyuan-Song-${px}-3gray"
done
```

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
