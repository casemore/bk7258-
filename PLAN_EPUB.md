# EPUB 移植方案 —— JPEG 解码与内存管理（v2）

> 目标：把 ESP32-S3 版本的 EPUB 阅读能力搬到本项目（BK7258 SMP / Armino AVDK v3.0.1）。
>
> **v2 修正两处**：① 两块屏除尺寸外参数相同，本工程有 4 级 / 16 级灰度图片通路（`epd_display_image_gray4` / `epd_display_gray16`），
> 所以图片页的中间格式是 **8bpp 16 级灰度帧 frame16（384 KB）**，不是 1bpp；② 图片页 0.5 s 级刷新下，解码速度是硬指标。
>
> 标注：**【实测】** 本机构建产物 / 真机日志；**【源码】** 静态阅读；**【推断】** 未在板上验证。

---

## 0. 结论

1. **图片页 = 解码 → 16 级灰度抖动 → frame16 → `epd_display_image_gray4()`**，与上游同构，直接复用本工程已有的灰度波形通路。
2. **解码优先走硬件 JPEGDEC 行模式**：YUYV 条带进 SRAM，当场降采样 + 抖动，**不落整帧 YUYV**。tjpgd 只做"宽 > 1200 px 或硬件失败"的兜底。
3. **时间大头可能不是解码，而是灰度波形**：`epd_display_image_gray4()` 是 **5 次激活**（擦白 1 次 + 4 个灰阶各 1 次）≈ 26 帧，而该通路 `lut[100..104]` 仍是 0（**实测帧周期 90 ms**）→ 单张图片页约 **2.3 s【推断】**。不同时解决它，解码压到 30 ms 也看不出来。
4. 内存：**frame16 留在 PSRAM**（384 KB，与上游一致），SRAM 只放条带 / 抖动行 / 降采样行；大块走开机签出的固定 arena。

---

## 1. 基线（实测 / 源码）

| 项目 | 数值 | 来源 |
| --- | --- | --- |
| AP FLASH | 1 114 112 B，已用 891 376（80.0%），**剩 222 736 B** | 【实测】`build_summary.txt` |
| AP RAM | 344 064 B，已用 151 148（43.9%），**剩 192 916 B** | 【实测】同上 |
| AP PSRAM heap | 15.6 MB，静态占用 0 | 【实测】`ram_regions.csv` |
| PSRAM 属性 | MPU 0x6000_0000–0x63FF_FFE0，`ARM_MPU_ATTR(0x4,0x4)` = **non-cacheable** | 【源码】`mpu_cfg.c:123,143-149` |
| 帧格式 | 1bpp 48 000 B / 2bpp 96 000 B / 8bpp 384 000 B | 【源码】`epd_driver.h:38-40` |
| 灰度通路 | `epd_display_gray4`（**1 次激活 + 0x8f 帧率**）、`gray4_partial`、`epd_display_image_gray4`（**5 次激活**）、`gray16`（校准矩阵，多次激活） | 【源码】`epd_driver.c:1013-1600` |
| 帧周期 | 0x8f 时间基只用在 `gray4_combined`；**图片通路 `lut[100..104]=0` → 90 ms/帧【实测，驱动注释】** | 【源码】`epd_driver.c:846-869,1278-1285` |
| 硬件 JPEGDEC | driver 在 `ap/middleware/driver/jpeg_dec/`，`CONFIG_JPEGDEC_HW` **未开**，app.map 无符号 | 【实测】project config:89 + `app.map` |
| 硬件输出 | 仅 YUYV/VUYY/VYUY/YYUV；**无缩放**（写长度恒 `w*h*2`） | 【源码】`jpeg_dec_driver.c:176-206`、`jpeg_dec_hal.c:619-628` |
| 硬件行模式 | `LINE_8..48` 行中断；双缓冲窗口 `4*w*lines`（pipeline 里 `mux_buf[1]=buf0+w*2*lines`） | 【源码】`jpeg_dec_pipeline.c:676`、`jpeg_dec_hal.c:632` |
| 软件解码器 | `libtjpg_sram.a` 已链接（未拉入符号）；工作区 `jd_workbuf_t` = 10 240 + 0x110 B | 【实测】`app.map:12306`、`tjpgd.h:52-56` |
| 上游 EPUB 的 ESP 依赖 | 8 个文件共 19 处（heap_caps / esp_log / esp_timer / FreeRTOS） | 【源码】`grep -c` |

---

## 2. 解码器选型（速度优先）

| 方案 | 速度（估） | 缩放 | 内存 | 结论 |
| --- | --- | --- | --- | --- |
| **硬件 + 行中断** | 硬件解码，CPU 只做降采样+抖动；2 MP **≈40–80 ms** | 无（自己做 box） | 条带 `4*w*16`（w=480 → 30 KB）SRAM | **首选** |
| 硬件 + 整帧 | 解码快，但 CPU 要顺序读 `w*h*2` 非缓存字节（2 MP = 3.8 MB） | 无 | 最多 3.8 MB PSRAM | w>1200 时的次选 |
| vendor tjpgd | **≈250–350 ms**（480×800；1/2 缩放可砍到 1/4 像素） | 1/2、1/4、1/8 | workbuf 10.2 KB + 暂存 | 兜底 |
| 全量 libjpeg | 慢、内存大 | 不明 | 整帧 RGB | 否 |

**宽度约束**：行模式条带 = `4*w*lines`。w=1200 @LINE_16 → 76.8 KB（可用）；w=2400 → 153 KB（不可用）。
所以 **w > 1200 px 一律走 tjpgd 1/2 或 1/4**，顺带解决"大图不需要全解析度"。

**行模式的最大未知**：`jpeg_decode_line_start_continue()` 每次中断后只调 `bk_jpeg_dec_by_line_start()`，**从不重设 `dst_addr`**，而 `mux_buf[1]` 就放在 `buf0 + w*2*lines`。是"硬件自增写到第二缓冲就停"，还是"一直线性写"，决定这套设计成立与否 → E1/E2。

---

## 3. 内存架构

### 3.1 分层

| 层 | 内容 | 规则 |
| --- | --- | --- |
| **SRAM（余 192 KB）** | YUYV 条带、16 级抖动误差行、降采样累加行、tjpgd 兜底工作区、任务栈 | 所有逐像素运算 |
| **PSRAM** | **frame16 384 KB**（图片页最终格式）、可选 4 个灰阶位平面（4×48 KB）、整份 JPEG 字节、inflate 状态 | 顺序、字对齐访问；固定 arena |
| **SD** | `.reader_cache/<hash>/{content.etxt, meta.bin, img_N.jpg}` | 不入 RAM |

### 3.2 frame16 必须留在 PSRAM，但要少扫它

- 384 KB > SRAM 余量 192 KB，只能进 PSRAM；non-cacheable ⇒ 每次访问都是一次总线事务。
- 现有 `epd_display_image_gray4()` 为按灰阶分桶 **对 frame16 做 4 次全帧扫描**，且循环是 x 外层 / y 内层（最差的访问顺序），共 4 × 384 000 = **154 万次单字节非缓存读【源码】**，粗算 100–300 ms【推断】。
- 两个改法，按收益排序：
  1. **分桶摊到抖动阶段**：抖动时已知每个像素属于哪个桶，直接写 4 个位平面（逻辑顺序、行内 8 像素一字节），最后 8×8 转置成控制器顺序；之后 `image_gray4` 只按桶写 plane，不再扫 frame16。
  2. 退一步：循环改成 y 外层 / x 内层 + 32 bit 读（一次取 4 像素）。

### 3.3 预算

| 阶段 | SRAM | PSRAM |
| --- | --- | --- |
| 图片页 · 硬件行模式 | 条带 30 KB + 误差行 3 KB + 降采样行 2 KB + 栈 ≈ **40 KB** | frame16 384 KB（+ 可选 4 plane 192 KB） |
| 图片页 · 硬件整帧（w≤1200） | ≈12 KB | frame16 384 KB + YUYV ≤3.8 MB（arena） |
| 图片页 · tjpgd 兜底 | workbuf 10.2 KB + 暂存 8 KB + MCU 行 7.7 KB ≈ 26 KB | frame16 384 KB |
| EPUB 解析对象 | — | **≤200 KB，容器显式走 PSRAM** |

---

## 4. 图片页通路（对齐上游）

```
img_N.jpg (SD)
 ① 硬件行解码 → YUYV 条带（SRAM，16 行）
 ② 行内 box 降采样到 480 宽（cover 裁剪）
 ③ Y→亮度 + gamma LUT + Floyd–Steinberg 量化到 16 级
 ④ 写 frame16（PSRAM，顺序、32 bit）
 ⑤（可选）同步产出 4 个灰阶位平面
 ▼
epd_display_image_gray4(frame16) → 5 次激活（擦白 + 4 桶）
```

- 沿用现有 `reader::image::LumaRowSource`，新增 `render_frame16()`（16 级输出、顺序行输入），即现有 `render_gray16` 换成顺序源 + 32 bit 写。
- 默认 4 级（`image_gray4`，5 次激活）；16 级（校准矩阵，每次激活 40+ 帧）作为"照片质量"设置项。

---

## 5. 灰度波形必须一起改

`epd_display_image_gray4()` 的时间账【源码推算，帧周期 90 ms】：

| 步骤 | 帧数 | 时间 |
| --- | --- | --- |
| 全屏擦白（`lut[50]=6`） | 6 | 0.54 s |
| 4 个灰阶桶（`black=4` + white 0..3） | ≈20 | 1.8 s |
| **合计** | ≈26 | **≈2.3 s** |

而 `gray4_combined_locked()` 用的是 **0x8f 帧率 + 40/5/12/23 剂量、1 次激活**。可统一：

- 把 `apply_lut_frame_rate()`（0x8f）套到图片通路，按新帧周期重标剂量（擦白帧数、每桶帧数）；
- 或用"单次激活 + 多剂量"的 4 级 LUT（同 `gray4_combined` 把 4 个灰阶塞进一次激活的 4 个 phase），26 帧 → 10 帧量级。

改的是波形不是结构，但收益可能比解码大一个数量级；必须上屏实测（灰阶可辨性、残影）。

---

## 6. 框架需要补的能力

1. `render_frame16()`：16 级输出 + 顺序行输入 + 可选同时产出 4 个灰阶位平面。
2. `epd_display_image_gray4_planes(planes[4])`：按桶直写，跳过 frame16 的 4 次扫描。
3. `txt_reader` 的 marker 支持（`\f` 章节 / `0x0e` 图片页）—— 目前没有（`grep 0x0c/0x0e` 无命中）。
4. ZIP 侧：vendor `tinfl`（SDK 无 miniz，~400 行）+ `ZipArchive` 容器显式 PSRAM 分配器。

---

## 7. 已落地的代码（宿主已验，未接固件）

新增两个纯计算模块，固件与宿主单测共用同一份，**不需要屏、不需要测量**：

| 文件 | 内容 |
| --- | --- |
| `ap/reader/image_scale.[ch]` | cover 几何（含居中裁剪、单轴放大）/ 列边界 / YUYV 与灰度行 box 缩放 |
| `ap/reader/image_frame16.[ch]` | 16 级 Floyd–Steinberg / Atkinson 抖动 → frame16，同时产出 4 个灰阶桶位平面，并打包成 SSD1677 RAM 顺序 |
| `tests/test_image_pipeline.cpp` | 36 项断言：几何、box 平均、抖动均值与桶互斥、转置往返 |

`./tests/run_host_tests.sh` → **10 项全绿**（新增 test_image_pipeline）。固件 `make bk7258 PROJECT=reader` 通过，flash 占用不变（模块尚未被调用，`--gc-sections` 丢弃）。

下一步接线只需两处：① 解码后端把条带喂给 `scale_row_yuyv` + `dither16_row`；② 给 `epd_display_image_gray4` 加一个"直接吃 4 个桶平面"的入口，跳过它对 frame16 的 4 次全帧扫描。

## 8. 时间数据从哪来（不再需要单独测）

- **每次灰度激活的耗时已经在串口里**：`Epaper_wait_busy()` 每次都会打 `BUSY released after N ms @ image white erase / image 4-gray level`。显示一张 24-bit BMP 就会打印 5 次，加起来就是图片页的波形总时间。
- 解码耗时由解码模块自己打（`pal_time` 起止），不需要外部测量脚本。
- 因此本文里 2.3 s、26 帧这些数字只是**源码推算**，真实值以板子日志为准；方案的取舍（硬件行模式 + 桶平面 + 波形帧率）在两种情况下都成立。

## 9. 分阶段（P0 / P1 已落地，宿主已验；P2 起未做）

- **P0 ✅** EPUB 文本链路（zip/xml/html/meta/marker/cache + `.etxt`/`.ridx`）。已实现于 `ap/reader/epub/`，
  宿主测试 9 项全绿（含真 tinfl 解 deflate、两本夹具端到端建缓存、5 个损坏样本的状态码）。
- **P1 ✅** JPEG → frame16 → `image_gray4`：tjpgd 流式解码（IDCT scale 取“仍覆盖目标”
  的最小档位；8 KB 预读 + 14 KB DTCM pool，
  不够回退 SRAM 16 KB；JD_FORMAT=2 直接输出 Y；源像素 crop 外的 Y block
  跳过 dequant/IDCT；JPEG 不整块驻留）→ `image_scale` 行内 box + 垂直平均 →
  `dither16_row` → 16 行 SRAM staging → 32-bit 连续写常驻 384 KB `frame16` →
  `epd_display_image_gray4()`；BMP 1/2/24-bit 也走同一出口。baseline 解码固定
  core0 worker，progressive / BMP 仍逐行写。
  **实测（宿主）**：AP FLASH 891 376 → **978 436 B（87.82%，余 135 676 B）**，AP RAM 151 148 → 152 596 B；
  `run_host_tests.sh` 10 → **19 项全绿**。
- **P2 ⬜** 硬件行模式解码替换 tjpgd（w ≤1200）。
- **P3 ⬜** 波形优化（0x8f + 重标剂量，或单次激活多剂量）。
- **P4 ⬜** 桶平面直写：`image_frame16` 已能产 4 个灰阶桶平面，但 `epd_display_image_gray4()` 仍在
  frame16 上做 4 次全帧扫描，需要给它加 `planes[4]` 入口才能省掉。

---

## 10. 与上游 ESP32 版的差异

| 项 | ESP32-S3 版 | 本方案 |
| --- | --- | --- |
| JPEG 解码 | `esp_new_jpeg`（scale + clipper + block） | 硬件行模式为主 / tjpgd 兜底 |
| 输出 | frame16 384 KB | frame16 384 KB（一致） |
| 缩放 | 解码器内建 | 硬件无缩放 → 行内 box（w>1200 用 tjpgd 频域 1/N） |
| PSRAM | cacheable + 最大块可查 | non-cacheable + 无最大块查询 → 固定 arena |
| 灰度刷新 | `refresh_image_4gray`（同样 5 次激活） | 同，另行优化帧率与剂量 |
| 文本管线 | 自带索引流水线 | 复用本项目 `txt_reader` + 新增 marker |

---

## 11. 待你定的

1. 图片页默认 **4 级**（5 次激活）还是 **16 级**（校准矩阵，秒级）？建议 4 级默认、16 级作设置项。
2. 波形优化（P3）是否纳入范围——改的是 LUT/帧率，风险在灰阶不准/残影，需要反复上屏调。
3. 是否接受 `.reader_cache` 缓存目录（每本 3 MB 正文 + 插图原始 JPEG）。
