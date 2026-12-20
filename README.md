# bk7258-触摸墨水屏阅读器

用BK7258做的墨水屏阅读器：TXT/EPUB阅读、EPUB插图与BMP/JPEG图片灰度显示、WiFi网页传书，全触摸无按键。

> **READER —— BK7258 墨水屏阅读器（TXT / EPUB）**
>
> 本项目是 **Armino AVDK SMP v3.0.1** 工程，构建命令 `make bk7258 PROJECT=reader`。
>
> 已支持 TXT 阅读（**UTF-8 / UTF-16 / GBK 自动识别**）、EPUB 阅读（含内嵌
> JPEG/BMP 插图）以及独立 BMP/JPEG 图片查看。

## 硬件配置

| 项目 | 配置 |
| --- | --- |
| MCU | BK7258（CP: Cortex-M33 ×1，AP: Cortex-M33 ×2 SMP） |
| 构建 | Armino `make bk7258 PROJECT=reader` |
| 存储 | 4 线 SDIO（GPIO14~19）+ GDMA，40 MHz |
| 文件系统 | bk_vfs + FatFS（`FF_LFN_UNICODE=0`；显示层由 `filename_codec` 做 CP936↔UTF-8 转码） |
| 输入 | **电容触摸屏（无按键）** |
| 休眠 | **无**（无唤醒源，只有物理断电开关，见下文） |
| 键值存储 | EasyFlash V4 / FlashDB KV |
| 电池检测 | BAT_ADC=GPIO1(ADC13)，BAT_CTL=GPIO23，R14/R15 1/2 分压（P-MOS 控制，空闲零漏电） |
| 墨水屏驱动 | bk_spi（大帧必须走 DMA，见下） |

## 目录结构

```text
projects/reader/
├── CMakeLists.txt / Makefile / pj_config.mk
├── README.md / PLAN_EPUB.md / NOTICE / LICENSE / 参赛资料.md
├── ap/
│   ├── ap_main.c              # C 入口：bk_init() + A0 自检
│   ├── CMakeLists.txt
│   ├── board_pins.h           # ★ 唯一引脚来源（引脚已定案；可选项用 -1）
│   ├── pal/                   # 平台抽象层（唯一允许调用 SDK 的地方）
│   │   ├── pal_err.[ch] / pal_log.h / pal_time.[ch] / pal_rtos.[ch]
│   │   ├── pal_mem.[ch] / pal_kv.[ch]
│   │   └── pal_file.[ch] / pal_dir.[ch] / pal_wifi.[ch] / pal_net.[ch]
│   ├── font/font_ui_32.[ch]   # 内置 32 px UI 字库（212 字形）
│   ├── reader/                # ★ 平台无关阅读内核
│   │   ├── txt_reader.* / text_codec.* / text_layout.* / chapter_detector.*
│   │   ├── reader_index.* / reading_session.* / reader_progress.*
│   │   ├── reader_font.* / font_engine.* / font_settings.*
│   │   ├── ui_renderer.* / ui_gfx.* / ui_icons.* / menu.*
│   │   ├── file_browser.* / filename_codec.* / recent_files.* / display_settings.*
│   │   ├── image_scale.* / image_frame16.* / image_dither.* / bmp_decoder.*
│   │   ├── battery* / epd_driver.[ch] / config.h
│   │   ├── epub/              # ZIP/deflate、XHTML→文本、标记、缓存、插图（JPEG/BMP/progressive）
│   │   ├── third_party/       # tjpgd、stb_image、miniz、u8g2（图形）
│   │   ├── touch/             # 驱动封装 + 手势 + 命中测试
│   │   ├── reader_ipc.c / reader_cli.c / reader_sdcard.[ch] / touch_probe.[ch]
│   │   └── wifi_*.cpp         # SoftAP + HTTP 传书 / 文件管理
│   └── config/bk7258_ap/
│       ├── config             # Kconfig 覆盖
│       └── usr_gpio_cfg.h     # 开机 GPIO 复用表
├── cp/                        # CP 侧（含 reader_ipc_cli.c 调试转发）
├── fonts/                     # 随仓库分发的 3gray 字库 + 格式说明
├── licenses/OFL-1.1.txt
├── partitions/bk7258/{auto_partitions.csv, ram_regions.csv}
├── patches/                   # 8 个 SDK 补丁 + apply.sh
├── tests/                     # 宿主单元测试（当前 35 项）
└── tools/
    ├── flash_table.py
    └── fontconv/              # .rfont 字库生成器源码（FreeType 2）
```

## 编译

```bash
cd /path/to/bk_avdk_smp-release-v3.0.1
export PATH=/opt/gcc-arm-none-eabi-10.3-2021.10/bin:$PATH
export TOOLCHAIN_DIR=/opt/gcc-arm-none-eabi-10.3-2021.10
make bk7258 PROJECT=reader
```

> 本机 Docker 不可用，因此不走 `dbuild.sh`。

产物：

```text
build/bk7258/reader/package/all-app.bin     # 整片烧录 @ 0x00000000
build/bk7258/reader/package/app_pack.rbl    # OTA 包
```

烧录前校验分区：

```bash
python3 projects/reader/tools/flash_table.py
```

> 必须整片烧 `all-app.bin`（0x0）。本工程开启了 `CONFIG_FLASH_CRC_ENABLE`，
> flash 里每个 32 字节块后跟 2 字节 CRC；`package/tmp/app1.bin` 是**未包装**的
> 原始 AP 镜像，不能直接写 0x165000，否则 CRC 校验失败，板子仍跑旧镜像。
> 只更新 AP 时请写 `all-app.bin` 中 0x165000 起的那段（与全片内容一致）。
> SDK 不自带烧录器，需 Beken 官方 **BKFIL** 或 **bk_loader**。

## 串口

`CONFIG_UART_PRINT_PORT=1` → **UART1，115200 8N1**，引脚 **TXD=GPIO0**。

> **RXD(GPIO1) 本板不使用**：GPIO1 已分配给 `BAT_ADC`（ADC13，见下）。
> AP 侧日志实际走 mailbox 转发到 CP 的 UART0 控制台，UART1 只用于输出。

## 电池电压检测

电路：`BAT` → R2(100k) 上拉到 Q1(AO3401A, P-MOS) 栅极；`BAT_CTL`(GPIO23) 拉低
即导通，`BAT` 经 R14/R15(各 100k) **1/2 分压**后送 `BAT_ADC`(GPIO1 / ADC13)。

- **空闲零漏电**：`BAT_CTL` 置高阻，R2 把栅极拉回 BAT，Vgs=0，Q1 截止。
  （不能输出高电平 —— 满电时 Vgs 只有 −0.9V，正好卡在 AO3401A 的阈值上。）
- **采样周期 30s**，每次导通约 10ms，平均电流 ≈ 21µA × 0.03% ≈ 可忽略。
- **显示**：主菜单标题行右侧，例如 `4.05V`；无有效读数时显示 `--`。
- **串口**：每次采样打印 `reader.bat: raw=.. pin=..mV bat=..mV`；
  `reader s`（状态）也会带上 `bat=<n>mV`。

### 标定（已实测收敛）

> [!TIP]
> **不用手算系数，也不用改代码。** 量完电池实际电压，直接在串口敲：
>
> ```text
> reader_bat 4120        # 当前实际 4.12V（单位 mV）
> reader_bat             # 看当前读数与生效的标定值
> reader_bat reset       # 恢复出厂默认（1/2 分压、无偏移）
> ```
>
> 固件会按 `新比例 = 旧比例 × 实际 / 显示` 反算并写入 EasyFlash，立即生效。

只做一个数据点时无法区分增益误差与偏移误差，所以固件按**比例**修正
（分压电阻误差和 ADC 增益误差本来就都是比例误差）。若以后要做两点标定，
`battery/offset_mv` 已经预留好了。

#### 本板的实测值

| 项目 | 数值 |
| --- | --- |
| 标定前读数 | 实测 4.12V → 显示 **3.99V**（偏低 3.26%） |
| 标定后系数 | `scale_permille` = **2065**（×2.065），`offset_mv` = 0 |
| 标定后偏差 | 全量程 **±3mV 以内** |
| 引脚电压 | 4.12V 电池 → 2.06V（1/2 分压） |

> [!NOTE]
> 系数 2065 已写入本板的 EasyFlash，**新板子需要各自标定一次** ——
> 分压电阻（1%）和 ADC 增益都是板级/芯片级误差，不能跨板复制。
> 出厂默认仍是 2000，未标定的板子读出来会偏低约 3%。

| 键 | 含义 | 默认 |
| --- | --- | --- |
| `battery/scale_permille` | 分压比 × 1000（2000 = ×2.000） | 2000 |
| `battery/offset_mv` | 固定偏移（mV），加在换算结果上 | 0 |

#### 关于 ADC 量程

**引脚输入上限约 2V**。依据是 SDK 的两点标定表
`cp/.../adc_driver.c:77` 的 `saradc_val = {0x55, 0x354}`：
1V → 0x55、2V → 0x354，斜率 **767 counts/V**，且 ADC 为 12 位
（`ADC_ACURACY_12_BIT=1`）。表只标到 2V，2V 以上是外推区。

本板 1/2 分压后满电 4.2V 对应引脚 **2.1V**，正好压在这条边界上 ——
这正是标定前偏差 3.26% 的原因。引脚读数超过 2V 时日志会打
`pin ... near ADC full scale`，提醒该做标定了。

### 实现时踩到的五个坑

1. **`pal_kv_get_blob()` 的 `size` 是输入输出参数，不能传 0。**
   它把 `*size` 当**缓冲区容量**传给 `bk_get_env_enhance()`，返回后再写回
   实际长度。传 0 进去等于"读 0 字节"，返回 0 被判成 `NOT_FOUND` ——
   表现是**标定值明明写进 flash 了，重启却回到默认**。
   正确写法：`size_t size = sizeof(value);`
   宿主机 stub 原来"容量不足也返回 OK"，把这个问题掩盖了；现在
   `tests/host_pal_kv.cpp` 与真实现语义一致（容量不足返回
   `READER_ERR_INVALID_SIZE`），并有 `test_battery_calibration_kv` 守着。

2. **`bk_adc_read()` 不能连续调用两次。**
   CP 侧 `adc_isr()` 采满 32 个样本后先 `set_semaphore`，紧接着就
   `bk_adc_stop()`（`cp/.../adc_driver.c:766-769`），而 `bk_adc_stop()`
   会把 `s_adc_buf.sample_cnt` 清零并关中断。所以"丢掉第一笔再读第二笔"
   的写法只会等满 1s 超时、读到清零的缓冲 —— **读数偏低**。
   建立时间用 `kSettleMs` 保证就够了。

3. **`bk_adc_data_calculate()` 返回毫伏，不是伏特。**
   CP 的 `saradc_data_calculate_handler()`（`cp/.../saradc_server.c:272`）
   已经乘过 1000。SDK 自带 `ap/components/bk_cli/cli_adc.c:86-87`
   又乘一次 —— 那是它的 bug。

4. **`gpio_driver.h` 没有 `extern "C"` 包裹。**
   `.c` 文件（如 `epd_driver.c`）include 它没事；`.cpp` 文件 include 后
   拿到的是 C++ 修饰名，链接期 `undefined reference to gpio_dev_unmap(...)`。
   在 C++ 侧要自己声明：`extern "C" bk_err_t gpio_dev_unmap(gpio_id_t);`

5. **`bk_gpio_set_config()` 遇到第二功能位就整条丢弃。**
   GPIO23 开机表里原本是 `LCD_R3` + `GPIO_SECOND_FUNC_ENABLE`，不先
   `gpio_dev_unmap()` 的话，连 `io_mode` 都不会被设置。已把开机表改成
   `GPIO_SECOND_FUNC_DISABLE`，驱动里仍然先 unmap 再配置（双保险）。

> [!TIP]
> **排查标定是否真的落盘**：开机日志里有
> `reader.bat: calibration loaded: scale=.. offset=..`。
> 如果打的是 `no calibration stored (factory default)`，说明读回来是默认值
> —— 要么没标定过，要么读取路径有问题。
> `reader_bat 4120` 成功时会打 `... (persisted)`，并回读校验一次。

> [!NOTE]
> `sys_hal_set_ana_pwd_gadc_buf()` 和 `sys_hal_set_ana_vref_sel()` 在
> BK7258 上都是**空函数**（寄存器写入被注释掉了），所以 SDK CLI 示例里
> 那两行调用没有实际作用，不必照抄。

## 宿主单元测试

```bash
./projects/reader/tests/run_host_tests.sh
```

当前 **35 项全绿**（`run_host_tests.sh` 的 `passed: 35`）：

- 基础内核：text_codec（UTF-8 / UTF-16 / **GBK** 检测与转码）/ chapter_detector /
  dirty_rect / text_aa / text_layout / reader_index / index_pipeline /
  **utf16_index** / **gbk_index** / **index_freshness** / **blank_line_chapter** /
  **epub_block_boundary** / gesture / **chapter_rows**（章节跳转列表行几何，含"别压到
  返回键"）/ image_pipeline / **tjpgd_scale** / wifi_http /
  **file_browser** / **ui_gfx**（u8g2 图形适配层）/ **battery_math**
  （分压换算、现场标定收敛、格式化）/ **battery_calibration_kv**
  （标定持久化往返，并校验 KV stub 与真实现语义一致）/ **ef_env_index**
  （0 / 192 / 4 三规模各跑一遍）；
- EPUB 提取：epub_xml / epub_marker / epub_zip / epub_meta / epub_html /
  epub_layout / epub_cache / epub_fixtures / **epub_image**；
- pytest（Python 原型）。

其中 `test_epub_image` 用真实的 tjpgd / bmp_decoder 解码夹具里的
baseline JPEG、BMP，以及 `progressive.jpg`（SOF2，走 stb_image 兜底），
还覆盖 `upscale_baseline.jpg` / `upscale_progressive.jpg` 的 fill
缩放（不能出现白行）、Contain（缩放完整显示）上下留白，以及
`progressive_large.jpg`（1374x2048，验证 Y-only 低内存路径）和
1/24-bit BMP 的 frame16 缩放路径，验证裁剪、缩放、抖动后确实落在 480x800 灰度帧里；
`test_file_browser` 用假 VFS 验证 `.jpg/.jpeg/.JPG/.JPEG`（含尾随空格、
8.3 短名和文件头嗅探）都会进入文件浏览的图片项。
这些测试编译的是**同一份**固件源码，用来保证移植后排版、索引与图片
行为不变。

## 图片显示（BMP / JPEG）

| 来源 | 支持情况 | 解码通路 |
| --- | --- | --- |
| 文件浏览里的 `.bmp` | ✅ 未压缩 1 / 2 / 24-bit | 1-bit → `frame16`；2-bit → 2bpp TextAA 灰度帧；24-bit → `frame16` |
| 文件浏览里的 `.jpg/.jpeg` | ✅ baseline + progressive | baseline: tjpgd 流式；progressive: stb_image → 灰度 → `render_gray` |
| EPUB 内嵌 JPEG（`.jpg/.jpeg`） | ✅ baseline + progressive | 同上（缓存阶段接受 SOF2） |
| EPUB 内嵌 BMP | ✅ 未压缩 1 / 2 / 24-bit | `bmp_decoder` → `frame16`（1/2-bit 展开） |

- 文件扩展名大小写不敏感（`.JPG/.JPEG` 也识别），并兼容 `.jpe/.jfif`
  以及尾部空格/点；扩展名不认识时会读文件头，按 `FF D8 FF` / `BM`
  兜底识别 JPEG/BMP。
- **progressive JPEG（SOF2）**：tjpgd 返回 `JDR_FMT3` 后自动切到
  stb_image（JPEG-only）。本地补丁在 `req_comp=1` 时**只给 Y 分配块和
  系数**，跳过 Cb/Cr 的 AC scan，输出前释放 Y 系数；实测 1374x2048
  （2.8 MP）峰值约 **8.1 MiB**。上限约 **3 MP**；更大的图会打印
  `progressive JPEG too large`，PSRAM 不够时打印
  `progressive grayscale needs ... psram free=...; skipping`。
  AP FLASH 增量约 20 KB。

- 图片页的最终格式是 **480x800、灰度帧 `frame16`（384 KB，PSRAM）**；
  默认按 **4 级**直接误差扩散并走 `epd_display_image_gray4()`（单次激活
  X4 factory 绝对灰度波形），设置里可切 **16 级**直接误差扩散 +
  `epd_display_gray16()`（校准矩阵，很慢，照片质量优先）。
- 显示方式（设置 → 图片 → 浏览图片显示 / 小说插图显示，两项独立）：
  - **填充**（默认，当前行为）：`compute_fill()` cover 到页面但**绝不放大**；
    能填满就居中裁掉超出部分，某一轴装不下就留白。例如 1080x1919 →
    480x800，640x480 → 480x480 居中。
  - **缩放**：`compute_contain()` 只缩小不放大、居中留白，保证整张图完整
    显示在页面内。例如 640x480 → 480x360 居中，1080x1600 → 480x711。
  - 「浏览图片显示」管文件浏览器打开的 BMP / JPEG，「小说插图显示」管 EPUB
    内嵌插图；JPEG（baseline/progressive）与 BMP（1/2/24-bit）都遵守该设置。
  JPEG 的 IDCT scale 从 1/8 往 1/1 选第一个仍覆盖目标尺寸的档位；不再
  强制 1.5x 超采样（该约束来自已排除的“像素撕裂”假设）。源图小于目标
  时保持 1/1、不放大；解码耗时和分辨率不再绑定，日志会打印
  `source=... output=...`。
- 抖动：Floyd–Steinberg / Atkinson 可选，按当前目标级数（4 级或 16 级）直接做误差扩散；gamma 可在设置里 1.0~3.0 循环。
- baseline JPEG 的 tjpgd 工作区（14 KB）放在 `.dtcm_cpu0`，解码 worker 固定
  core0；池子不够时自动回退 SRAM 16 KB。抖动结果先写入 16 行 SRAM
  staging，再以 32-bit 连续写 `frame16`（non-cacheable PSRAM），避免逐行
  单字节写。tjpgd 配置为 `JD_FORMAT=2`，直接输出 Y（灰度），跳过 Cb/Cr
  的 IDCT 和 RGB888→BT.601 反算；`compute_fill()` 的源像素裁剪会传给
  tjpgd，crop 外的 Y block 跳过 dequant/IDCT、整个 MCU 跳过输出构建。
  progressive / BMP 仍走原逐行通路。
- 独立图片查看器会在文件浏览条目里找 `.bmp / .jpg / .jpeg`：
  上滑/下滑切换下一张/上一张，右滑、长按或点左上角返回文件列表。
- **每次打开图片都会在串口打印解码器和处理分辨率**，例如：
  ```text
  JPEG soft=tjpgd 640x480 -> idct 1/1 640x480, crop x[80,560) y[0,480) -> 480x480 @(0,160)
  JPEG soft=tjpgd 1080x1919 -> idct 1/1 1080x1919, crop x[0,1080) y[59,1859) -> 480x800 @(0,0)
  JPEG soft=stb 1374x2048 progressive -> fill 480x800 @(0,0), page 480x800
  BMP soft=bmp 300x400 24bpp -> page 480x800
  ```
  当前**没有启用硬件 JPEG 解码**，全部是软件解码：baseline 是
  `soft=tjpgd`，progressive 是 `soft=stb`，BMP 是 `soft=bmp`。`idct 1/N`
  是 tjpgd 的 IDCT 缩小比例，后面的 `-> WxH @(x,y)` 是最终落到页面上的
  尺寸和位置。
- WiFi 上传白名单是 `.txt / .bmp / .jpg / .jpeg / .epub`；Web 上传页的
  文件选择器、拖放校验和固件端 `upload_extension_allowed()` 已同步。
- 目录刷新会在串口打印一行统计，例如
  `browser: /sdcard: 12 entries (dir=1 txt=2 epub=0 bmp=1 jpeg=8), skipped=0`。
  若卡上确有 JPEG 但 `jpeg=0`，日志里的 `stat failed` / `skip unsupported`
  会指出是 VFS 统计失败还是扩展名/文件头未被识别。

## TXT 编码（UTF-8 / UTF-16 / GBK）

网上抓的中文 TXT 绝大多数是 **GBK（CP936）**，没有 BOM。以前"没有 BOM 就当
UTF-8"，于是整本书解成 U+FFFD，表现就是"这个 txt 不支持"。

现在三种编码都支持，`Reader::open()` 按下面的顺序判定：

1. **BOM**（`FF FE` / `FE FF` / `EF BB BF`）── 有就是它，不用再猜；
2. 取开头 4 KiB 做 UTF-8 严格校验（长度、过长编码、代理区、超范围）：全部合法
   就是 UTF-8 —— 允许少量坏字节（样本的 3%），因为把"轻微损坏的 UTF-8 书"
   当 GBK 会整本变乱码，比几个替换字符糟糕得多；
3. 否则统计高位字节能否组成合法 CP936 字符：能，就是 GBK；
4. 样本是纯 ASCII 时不能下结论（书可能以英文前言开头），再从文件**中间**取
   4 KiB 重判一次。

转码复用 **FatFs 的 CP936 表**（`ffunicode.c`，`FF_CODE_PAGE=936`）：这张表为了
解析中文文件名本来就在固件里，正文转码直接调 `ff_oem2uni()`，**不额外占 flash**。
`gbk_tables.h` 只声明那两个查表函数（不 include `ff.h`，避免把 FatFS 宏和
`FF_SYNC_t` 带进 C++ 翻译单元），文件名转码与正文转码共用同一份。

### 实现要点

- GBK 与 UTF-16 走**同一条流水线** `build_transcoded_pages()`：
  "按窗口转码 → 排版 → 把排版消耗的 UTF-8 字节映射回原始字节"。两者只有
  转码函数和映射函数不同。
- **页偏移是原始文件的字节偏移**，所以映射回原始字节必须精确。UTF-16 可以数
  码元，GBK 不行（一个字符 1 或 2 个原始字节，而且同一个字可能有多种 CP936
  写法），所以 `gbk_raw_bytes_for_utf8_prefix()` 用**同一个解码器重走原始字节**，
  而不是从 UTF-8 那侧猜。
- GBK 尾字节范围 0x40..0xFE **不含** `\r`/`\n`，所以章节扫描可以直接按字节找
  行尾，不会切开双字节字符；判断标题前只解"第一个非空白字符"一个字。
- 索引签名里编码码分开（UTF-16LE=1 / UTF-16BE=2 / EPUB 标记=3 / GBK=4），
  同名文件换编码不会误用旧 `.ridx`。

### 实测（12.9 MB 的《神秘复苏》）

```
raw=12936666 bytes, detect(8KiB head)=GBK
transcoded 12936666/12936666 raw -> 19208118 UTF-8 bytes, U+FFFD=0
build_index: OK in 584 ms, pages=33735, chapters=1607
unreadable/oversized pages: 0/33735
```

`U+FFFD=0` 说明 650 万个字符一个都没解错；33735 页全部可读、页跨度都在
16 KiB 以内。（584 ms 是宿主机数字，设备上还要加 SD 读和排版。）

### 已知限制

- **GB18030 四字节区**（`0x81-0xFE 0x30-0x39 0x81-0xFE 0x30-0x39`，CJK 扩展块）
  没有表，整段吃成**一个** U+FFFD：位置不错乱，但那个生僻字显示不出来。
  小说里极少出现；真要支持得再引一张 GB18030 映射表。
- **标题与正文焊死在同一行、且没有独立标题行的章节认不出来**：形如
  `第6章 厕所中的手　　厕所的大门打开……。` 的行仍按正文处理（认成标题会把
  正文从中间切开）。注意**标题以句末标点结尾是支持的**：`第1章 论坛里的故事。`、
  `第25章 你哪来的爸？` 都能进目录 —— 这一条曾经整章丢失（实测那本书 1611 个
  标题漏 42 个，连第一章都漏），现在的规则是：
  分类词后面必须紧跟结束符或空格（`第3章的内容他还没看。` 不算），
  并且行内不能有"连续两个以上空格"（那是标题与正文的分隔）。
- **同一章把标题又抄一遍当正文段落开头**是支持的。网文常见版式：

  ```
  第10章 生命倒计时
  　　第10章 生命倒计时　　“都手牵手，跟着我，别走散……”
  ```

  第二行是正文。按单行规则它会被判成"章节标题"（长度正好在 40 字上限内），
  于是目录里凭空多一个"第10章"，并且标题那一页排完一行就换页 —— 翻过去是
  一张几乎空白的页（实测《神秘复苏》第 10 章）。现在排版
  （`text_layout.cpp`）与章节扫描（`txt_reader.cpp::record_chapter`）都会拿
  上一行的标题做上下文：`is_duplicate_title()` 命中时按正文处理，不换页、
  不入目录。同一本书因此少了 77 个重复"章节"和 69 张多余页。
- **目录里的标题不带首尾空白**：`trim_chapter_title()` 在入库前去掉首尾的
  空格 / 制表符 / 全角空格（`　　第10章 生命倒计时` 存成 `第10章 生命倒计时`）。
  以前 86 个标题带着缩进进了 `.ridx`，章节跳转列表里就是"第十章"前面多一格。

## 章节跳转列表的排版约束

章节列表 8 行必须整块落在**左下角"返回"按钮上方**。行距由
`touch::chapter_row_pitch()` 按"可用高度 = min(屏幕底边, 返回键顶边) − 首行 y"
反算，渲染（`render_jump_menu`）与命中判定（`chapter_row_at_y`）共用这一套。

> 曾经的 bug：行距按整个屏幕高度反算（86px），8 行铺到 y=773，而返回键从
> y=728 起 —— 章节一多，最后一行卡片和标题就压在返回键上（"返回键和章节
> 标题重影"）。章节少时列表不满屏，最后一行在上方，所以只有章节够多才暴露。
>
> `hit_test.cpp` 里有编译期断言守着这条边界，`test_chapter_rows` 在宿主上
> 校验"最后一行底边 ≤ 返回键顶边"以及"返回键整条横带不会映射成章节行"。

## ★ 移植时必须知道的坑

### 1. 墨水屏实际走 SPI1；SPI0 的映射表有 SDK 缺陷

**本工程定案：SPI1，GPIO2=SCK / 3=CSN / 4=MOSI**（`spi_ll.h:41-44`、
`gpio_map.h:30-32` 第一功能逐一吻合），`SPI_SET_PIN(1)` 用 `gpio_dev_map()`
逐个绑定，不经过下面那张有问题的表。

> ⚠️ **本节旧版写错了**：曾写「SPI0 组 B：GPIO44=SCK / GPIO45=CSN，墨水屏用这组」。
> 那是从`gpio_driver.h`的枚举注释抄来的，**照那个配会踩 SDK 缺陷**。

#### SDK 缺陷：`GPIO_SPI0_MAP_TABLE` 第二行 CSN / SCK 互换

`ap/middleware/soc/bk7258_ap/soc/gpio_map.h:260-264`：

```c
{BIT(14)|BIT(15)|BIT64(16)|BIT64(17),     {SPI0_SCK, SPI0_CSN, SPI0_MOSI, SPI0_MISO}}, /* ✅ */\
{BIT64(44)|BIT64(45)|BIT64(46)|BIT64(47), {SPI0_CSN, SPI0_SCK, SPI0_MOSI, SPI0_MISO}}, /* ❌ 44/45 反了 */\
```

判定依据：`gpio_map.h:72-75` 引脚功能表里 GPIO44=`SPI0_SCK`、GPIO45=`SPI0_CSN`；
而 I2C1 那张表（`:246-250`）两行顺序一致，说明 SPI0 这行破坏了约定。

`gpio_hal_devs_map()` 按下标绑定 → `mode=1` 时 **GPIO44 变 CSN、GPIO45 变 SCK**，
屏拿到「CS 脚有时钟、SCK 脚有片选」，SPI 完全不通。且只在 `CONFIG_SYSTEM_CTRL`
为假时才走 `gpio_spi_sel()`（`spi_driver.c:191-193`），于是出现两套映射来源、一套是错的。

**要用 SPI0 就别依赖这张表** —— 在 `usr_gpio_cfg.h` 里按引脚功能表直接写
`GPIO_DEV_SPI0_SCK/CSN/MOSI/MISO`，或用 `bk_gpio_dev_map()` 手工绑定。

### 2. `bk_spi_write_bytes` 单次最多 4095 字节

`spi_struct.h:73` 的 `tx_trans_len` 只有 **12 bit（0xFFF）**。超长数据会被
**静默截断**，而且传 **4096 会被掩成 0**（一个字节都不发）。
一整帧墨水屏数据是 48000 字节，必须走 `bk_spi_dma_write_bytes()`
（内部按 `SPI_MAX_LENGTH=0x10000` 分块）；驱动里 FIFO 路径的分块上限取 2048。

### 2.1 墨水屏驱动要点（`ap/reader/epd_driver.c`）

目标屏 GDEQ0426T82-T01C 是 **SSD1677**，原生 800x480，产品按竖屏 480x800 使用。
板厂例程（Arduino 软 SPI）已经逐条移植，只把底层换成 BK7258 的 SPI1 + DMA。

**① 必须转置**：逻辑帧是 480x800 竖屏（1bpp，MSB 在左，1=白），
控制器 RAM 却是 `RAM-X = 逻辑 y（0..799，8 像素/字节）`、
`RAM-Y = 逻辑 x（0..479，100 字节/行）`。所以 `epd_build_ram()` 做 8x8 转置，
不能把帧缓冲直接发给 0x24。该映射已用板厂 `gImage_basemapT` 反向解码验证：
转置后得到一张完整、正立的 480x800 图片。

**② LUT 必须写**：`0x22=0xC7` 只使用寄存器里已有的波形，不写 `0x32` 就没有正确波形。
6 组板厂 LUT（`WS_0_5` … `WS_80_127`）已按温度分档原样内置。
本板 EPD 没有 MISO 回读，读不到屏内温度计，默认按 25°C 选 `WS_20_80`；
板上有温度传感器时调用 `epd_set_temperature_c()` 覆盖。

**③ 刷新方式（已移除 1bpp 单色刷新）**：

应用层只保留 TextAA 灰度路径，不再有“关掉灰度抗锯齿”的 1bpp 模式：

| 画面 | 入口 | 说明 |
| --- | --- | --- |
| 阅读页文字 | `epd_display_textaa(frame2bpp)` | 固定 2bpp 灰阶帧；内置 1bpp 保底字库也画成 0/3 两级走此入口 |
| UI（菜单/列表/设置） | `epd_display_textaa_dual(frame1bpp, gray2bpp, inverted)` | 1bpp 图形层 + 2bpp 文字灰阶层合成 |
| 图片页 | `epd_display_image_gray4()` / `epd_display_gray16()` | 4/16 级图片灰度波形 |

- `epd_display()` 这个 1bpp 单色整屏/局刷入口已从驱动与 `app.cpp` 删除；
  `EPD_REFRESH_FULL/FAST/PARTIAL` 仅保留为应用层“强制重刷/清残影”的意图标记，
  不再选择单色 LUT。
- `epd_clear()` / `epd_selftest()` 仍保留例程的 1bpp 白/黑整屏作为硬件自检，
  不参与正常界面刷新。
- 每次 TextAA 刷新由驱动内部的电荷跟踪决定哪些像素驱动；应用层 `present_frame()`
  对相同画面跳过重复刷新（显式清残影请求除外）。
- 触摸“点第 N 行”是靠注入 N-1 次 Down 事件实现的，`tap_*` 函数用
  `begin_present_batch()` 把这些中间渲染压住，只上屏最后一次（否则点第 5 行要刷 5 次）。

**④ BUSY 等待要留 20ms 让屏先拉高**：硬件 SPI 发 `0x20` 只要几微秒，
立刻读 BUSY 会读到低电平而提前返回。板厂是软 SPI、发完命令时 BUSY 已经起来了，
所以他们的例程里没有这个等待。

但这 20ms 只对"刚发完激活命令"有意义。写 LUT（`0x32`）不触发激活，BUSY 一直是低，
所以 `Write_LUT()` 用的是 `Epaper_wait_if_busy()`：BUSY 已经是低就立刻返回，
不再白等 20ms（一次 TextAA 刷新省 20ms）。

### 2.1.1 TextAA 翻页耗时与电源策略

实测一次 TextAA 翻页（480x800，WS_TEXT_AA 28 帧）：

| 段 | 耗时 | 说明 |
| --- | --- | --- |
| 排版 + 画字 | 12 ms | CPU，480 MHz 下很快 |
| `textaa_build_inputs` + compose | ~45 ms | 逐像素从 2bpp 帧生成两个平面 |
| 写 `0x24`/`0x26` | ~55 ms | 96 KB SPI + PSRAM 搬运 |
| **波形 `textaa/refresh`** | **394 ms** | 28 帧 x 14 ms，占 70% |
| 上电 `0x22=0xC0` | 0 / 85 ms | 保持上电时为 0（仅图片通路之后才需要） |
| 下电 `0x22=0x03` | 0 ms（图片末包 +200 ms） | TextAA 不主动下电；图片最后一次激活后显式下电 |

**结论：瓶颈是波形，不是 CPU。** 想再快只能改 LUT 帧率（`0x33`）或电压
（`VSH1`），但那会牵动对比度和残影，必须上机反复调，不建议轻易动。

已落地的优化：

1. `Write_LUT()` 不再死等那 20ms（见上）；
2. TextAA 的两个输入平面（各 48 KB）改成随 `epd_textaa_enable()` 常驻，
   翻页时不再 malloc/free —— 这段原来约 64 ms。代价是开 AA 时多占 96 KB PSRAM；
3. **TextAA 一律保持上电，图片灰度在最后一次激活后显式下电**。TextAA 用
   `0x22=0xCC` 刷新，低两位不带 `ANALOG_OFF|CLOCK_OFF`，本身就不会下电。之前
   是刷完显式补一次下电（`0x22=0x03`，138 ms），下一次刷新再花 85 ms 升压 ——
   而 UI 交互是连续的（翻菜单、改设置、翻页），这两笔开销每次都付。现在 TextAA
   刷完只把 `s_power_on` 置 true，后续刷新直接跳过升压。

   图片通路有两处下电：
   - 进入时 `prepare_custom_gray()` **先下电再硬件复位**，因为灰度矩阵每一级都
     靠绝对剂量算灰阶，而带电状态下的 RST 是“热复位”，拉不回 OTP 校准值；
   - 最后一次灰度激活后 `trigger_custom_gray(..., power_off=true)` 再发一次
     `0x22=0x03` 关闭 ANALOG/CLOCK 并等 BUSY 落稳。16 级自定义多包波形结束时
     高压轨和 `VSH1=0x4B` 还在工作，如果用户直接关整机开关，残电会在面板上
     泄放，几秒后出现线条残影；显式下电后 4 级/16 级都以干净状态结束。

> 实测面板长时间带电不影响 TextAA 的电荷追踪：`median` 稳定、无残影。
>
> 早先试过按"空闲 2 秒"下电，但 2 秒远小于实际阅读间隔，等于每页都要重新
> 升压 —— 省不到任何时间，已撤回（见 commit `c5c0aeb`）。也试过"阅读期间常开、
> 其余每次刷完下电"，但那让每次点菜单都要多付 223 ms（下电 138 + 升压 85），
> 现在是"TextAA 保持上电，图片显示结束时显式下电"。

### 3. C++ 标准被 SDK 钉在 gnu++11

`tools/build_tools/cmake/build.cmake:140` 全局追加 `-std=gnu++11`，且它排在后面
（后出现的 `-std` 生效）。本工程在 `ap/CMakeLists.txt` 里用
`target_compile_options(${COMPONENT_LIB} PRIVATE $<$<COMPILE_LANGUAGE:CXX>:-std=gnu++17>)`
覆盖成功。

⚠️ **不要**用 `component_compile_options(${COMPONENT_LIB} ...)`：它会把
`${COMPONENT_LIB}` 当作普通编译选项塞进全局标记串，产生
`arm-none-eabi-g++: error: __armino_ap: No such file or directory`。

### 4. 没有 `xTaskCreatePinnedToCore`

BK7258 用 `rtos_core0_create_thread()` / `rtos_core1_create_thread()`，
已在 `pal_rtos.c` 里封装成 `pal_task_create_on_core(core, ...)`，语义与 ESP 一致。

### 5. FatFS 不启用 Unicode LFN（显示层已做 GBK 转码）

`ap/components/fatfs/ffconf.h`：`FF_USE_LFN=3`、`FF_MAX_LFN=255`，但
**`FF_LFN_UNICODE=0`**（OEM 代码页，不是 UTF-8）。文件名按 CP936 存取，
显示与网页路径由 `ap/reader/filename_codec.cpp` 做 GBK↔UTF-8 转换
（`gbk_to_utf8` / `utf8_to_gbk`，文件浏览与 WiFi 文件服务共用，复用 FatFs
的 CP936 表）。若将来要彻底去掉转换层，可改 `ffconf.h` 为
`FF_LFN_UNICODE=1`（需重编 FatFS，影响面大）。

### 6. 触摸驱动默认抢 GPIO6 / GPIO9 / GPIO38

`middleware/driver/tp/tp_driver.c:44-57` 里 `TP_POWER_CTRL_GPIO_ID`、
`TP_RST_GPIO_ID`、`TP_INT_GPIO_ID` 是**宏默认值**，不是 Kconfig。
必须用 `-D` 或板级头文件覆盖。I2C 固定用 `I2C1`。

SDK 已支持 GT911 / GT1151 / FT6336 / HY4633 / CST816D，可自动探测。
reader 在触摸驱动初始化前调用 `tp_sensor_devices_init()` 注册已启用的芯片表。
SDK 的媒体服务也会注册该表，独立使用触摸时需要显式完成这一步。

FT6336U 的板级接线为 SCL=GPIO42、SDA=GPIO43、INT=GPIO41、RST=GPIO40，
六针触摸接口的 5/6 脚分别接 3V3/GND。RST 低有效，自检保持低电平 50ms，
释放后按规格书表 3-5 等待至少 300ms。INT 配置为上拉输入。
启动自检会向阈值寄存器 `0x80` 写入 `0x16` 并校验回读，再打印芯片 ID。
自检失败时需结合返回码与实板的供电、复位及 I2C 波形排查。
当前原理图网表未包含 SCL/SDA 的板端上拉电阻，需确认触摸模组是否自带上拉。

### 7. PSRAM 布局

`ram_regions.csv` 已按 **16 MB** 精确对齐（合计 0x1000000）：
通用 `AP_PSRAM_HEAP` 约 **14.93 MB**（0xEEE000），ENCODE/DISPLAY slab 各缩到
256 KB，CP heap 128 KB（本工程不用硬件 JPEG 和显示服务）。
改任何一行的**大小**都必须重算总和。

## 休眠：刻意移除

本设备**没有物理按键、没有 RTC 唤醒源**，只有物理断电开关。
进入 deep sleep 后无法用触摸唤醒 —— 触摸芯片本身也没电了 —— 设备会"变砖"。

因此：

- 不配置任何 wakeup source；
- 不调用 `bk_pm_ap_sleep_mode_set(PM_MODE_DEEP_SLEEP)`；
- 不做 light sleep / low-voltage sleep。

功耗策略改为：墨水屏零功耗保持画面 + 启动时向 PM 一次性投票 480 MHz 并常驻，
不做空闲降频。

> **为什么不做空闲降频**：翻页慢的原因不是主频。实测一次 TextAA 翻页约 590 ms
> （到画面出现），其中排版+画字只有 12 ms，波形占 394 ms。降频省下的功耗
> 换不来任何观感收益，反而会让索引构建和图片解码变慢，所以保持常驻 480 MHz。
> AP 的两个核是 CPU1/CPU2（480 MHz），CPU0 是 CP（240 MHz），开机日志里
> 会打印 `actual CPU freq: CPU0=... CPU1/CPU2=...`。
>
> 注意 `CONFIG_CPU_FREQ_HZ=120000000` 只是 FreeRTOS 的 tick 参考时钟，
> 不是运行主频。

**副作用**：直接拔电可能丢失最后一次翻页后的进度。
保存策略保留：翻页后 10 秒防抖保存 + 每 20 页强制保存 + 退出阅读立即保存。

## GPIO 配置方法

1. 改 `ap/board_pins.h`（所有 `PIN_*` 宏）；
2. 改 `ap/config/bk7258_ap/usr_gpio_cfg.h` 里对应的 `GPIO_DEFAULT_DEV_CONFIG` 表项；
3. 触摸的 RST/INT 还要改 `CMakeLists.txt` 里的 `-D TP_RST_GPIO_ID / TP_INT_GPIO_ID`
   （SDK 是宏默认值 GPIO9/GPIO6，不是 Kconfig）。

第 2 步不能省：BK7258 的引脚复用由开机时的 `gpio_hal_default_map_init()` 套用这张表，
而 Kconfig 里的 `PIN_SDIO_GROUP_*` 在 bk7258_ap 上**完全无效**
（`gpio_map.h:191` 判断的 `CONFIG_PIN_SDIO_GROUP_0` 全 SDK 没有定义）。

### 引脚定案表

| 功能 | GPIO | 复用 | 备注 |
| --- | --- | --- | --- |
| EPD SCK | 2 | SPI1_SCK | 第一功能 |
| EPD CS | 3 | SPI1_CSN | 第一功能 |
| EPD MOSI | 4 | SPI1_MOSI | 第一功能 |
| EPD BUSY | 20 | GPIO | 输入，高=忙 |
| EPD RST | 21 | GPIO | 输出，低有效复位 |
| EPD DC | 22 | GPIO | 输出，低=命令 |
| TP SCL | 42 | I2C1_SCL | 第一功能 |
| TP SDA | 43 | I2C1_SDA | 第一功能 |
| TP INT | 41 | GPIO | 输入，下降沿 |
| TP RST | 40 | GPIO | 输出，低有效 |
| SDIO CLK/CMD/D0~D3 | 14~19 | SDIO_HOST | 4 线 |
| SD_DET | 5 | 让给 SPI1_MISO | SD 插入检测未启用 |

## 开源与分发

### 许可

本项目源码以 **Apache-2.0** 发布，见 [LICENSE](LICENSE)；第三方组件与字体声明见
[NOTICE](NOTICE)，字体许可全文见 [licenses/OFL-1.1.txt](licenses/OFL-1.1.txt)。

选择 Apache-2.0 的理由：SDK 本身是 Apache-2.0，且本项目的全部依赖
（FatFs / EasyFlash / FlashDB / tjpgd / stb_image / miniz / u8g2）都是宽松许可，无一
GPL；Apache-2.0 的 §4(b) 修改声明机制正好用来标注下面这些 SDK 改动。

> 硬件设计文件（原理图 / PCB / 外壳）建议单独授权：CERN-OHL-S v2 或 CC-BY-SA 4.0。

### ★ 不要公开整个 SDK 目录

SDK 顶层是 Apache-2.0，但 `ap/components/bk_trustengine/` 下约 **93 个文件**带有
Arm Technology (China) 的专有声明（"CONFIDENTIAL and PROPRIETARY … restricting
among other things, the use, reproduction, distribution and transfer"），不在
Apache-2.0 覆盖范围内，该目录下也没有任何许可文件。

它们经 `CONFIG_PSA_MBEDTLS=y` + `CONFIG_TRUSTENGINE=y` 被 `bk_cli` /
`bk_bluetooth` / `ota` 间接拉入链接（`app.elf` 里有 28 个 `dubhe_*` / `arm_ce_*`
符号，约 1.3 KB），reader 自身不调用其中任何函数——但**公开整个 SDK 目录即构成
对专有代码的再分发**。

因此公开仓库时只放 `projects/reader/`，并让使用者自行从 Beken 官方获取 SDK：

```bash
# 1. 从 Beken 官方下载 bk_avdk_smp-release-v3.0.1 并解压
# 2. 一条命令：打 8 处补丁 + 安装本项目
./patches/apply.sh /path/to/bk_avdk_smp-release-v3.0.1

# 3. 编译
export PATH=/opt/gcc-arm-none-eabi-10.3-2021.10/bin:$PATH
export TOOLCHAIN_DIR=/opt/gcc-arm-none-eabi-10.3-2021.10
cd /path/to/bk_avdk_smp-release-v3.0.1
make bk7258 PROJECT=reader
```

`patches/apply.sh` 会校验 SDK 结构、检查是否已打过补丁（幂等，不会重复应用），
并支持 `--check` 只做预检不落盘：

```bash
./patches/apply.sh /path/to/sdk --check
```

### 对 SDK 的修改

全部 8 处，均已在文件内标注 `MODIFIED BY READER PROJECT`，补丁见 `patches/`：

| 补丁 | 文件 | 修改 |
| --- | --- | --- |
| `0001` | `ap/components/fatfs/ffconf.h` | `FF_CODE_PAGE` 437→936（GBK，中文文件名） |
| `0002` | `ap/middleware/driver/tp/tp_driver.c` | FT6336 分支：INT 改上拉输入、复位 50ms+100ms、探测前先写 `DEV_MODE=0`、探测等待 300ms |
| `0003` | `ap/components/bk_peripheral/src/tp/tp_ft6336.c` | `detect()` 改用 `LIB_VER(0xA1)` 判据，不再要求 `CIPHER==0x64` |
| `0004` | `ap/middleware/driver/sd_card/sd_card_driver.c` | CMD12 失败后复位 SDIO 状态机（原来丢弃返回值导致响应错位） |
| `0005` | `ap/middleware/driver/sdio_host/sdio_host_driver.c` | CRC 失败日志限流（前 4 次全打，之后每 32 次） |
| `0006` | `ap/middleware/soc/bk7258_ap/bk7258_ap_bsp.ld` | `.init_array` 改为无条件 `KEEP()`（原来只在 `CONFIG_GCOV` 下保留，导致 C++ 全局构造函数从不执行） |
| `0007` | `ap/components/easy_flash/easy_flash_V4.X/{inc/ef_cfg.h, src/ef_env.c}` | `ENV_AREA_SIZE` 8K→64K（与 `easyflash_ap` 分区一致）；再加一张 RAM 索引，把每次 ENV 查找从"全扫 64K"降到 O(1) |
| `0008` | `ap/middleware/driver/sd_card/sd_card_driver.c` | "连续读写"标记提到文件作用域并在 deinit / 传输失败后复位。原来它是函数内 static，一次写失败后仍停在 WRITING，下一次写会跳过 CMD25 把数据白推进 FIFO，于是这个文件后续每次写都失败 —— 也就是"WiFi 传书传到一半就报错" |

`0007` 的索引只是"提示"而不是真相来源：每次命中都要经 `read_env()` 校验
magic / CRC32 / `ENV_WRITE` / 键名，校验失败就丢掉该条目并退回原来的全量扫描
（扫描顺带把索引修好）；表写满时整体降级为全量扫描，绝不悄悄丢键。因此漏更新
最多是多花时间，不可能返回错值。

索引还记录"**已知不存在**"（`ENV_INDEX_ABSENT`）：`set_env()` 在创建节点前会先
查一次，没有这条负缓存的话，首次写入一个不存在的键要再全扫一遍 —— 而"种入默认值"
正好就是这个场景。创建路径一定会覆盖这条标记，所以它永远不会挡住后续写入。

编译时加 `-DEF_ENV_INDEX_SIZE=0` 可回到纯扫描实现。宿主机测试
`tests/test_ef_env_index.cpp` 会把 0 / 192 / 4 三种规模各跑一遍，要求读写结果
完全一致。

### 字库（内置保底 + SD 3gray 字库）

1. **内置保底字库** `ap/font/font_ui_32.c`（212 字形）由 **Noto Serif CJK SC**
   （© 2017-2024 Adobe，SIL OFL 1.1）经 FreeType 转换生成（32 px、mono、
   native hinting）。它只用于 UI 和没有 SD 字库时的保底；只有 1bpp 覆盖度，
   没有中间灰，正常中文阅读效果需要加载 SD 卡上的 3gray 字库。
2. **随仓库分发的可用字库**：
   `fonts/Siyuan-Song-36-3gray.rfont`（30,847 字形，36 px，思源宋体，OFL 1.1）。
   复制到 SD 卡的 `reader/fonts/`（设备路径 `/sdcard/reader/fonts/`）后，在
   `设置 → 阅读 → 阅读字体` 中选中一次即可，之后自动恢复。

> 这里的“3gray / 3 级灰度”是 **packed 2bpp（文件头 `bpp=2`）**
> 每像素只使用覆盖度 `0/1/3`（黑/中间灰/白）三种值，不是 3bpp；
> 旧 1bpp `.rfont` 已被固件拒绝。字库格式、来源许可、SHA-256 和可复现生成命令
> 见 [`fonts/README.md`](fonts/README.md)。

生成工具源码已随仓库放在 `tools/fontconv/`：

```bash
cmake -S tools/fontconv -B tools/fontconv/build
cmake --build tools/fontconv/build
tools/fontconv/build/fontconv \
  --font /path/to/SourceHanSerifCN-Bold-2.otf \
  --face-index 0 --size 36 --render gray3 --format rfont \
  --name Siyuan-Song-36-3gray \
  --output Siyuan-Song-36-3gray --all
```

内置 `font_ui_32` 的生成参数记录（`--render mono` 只用于内置小字库，不用于
TextAA 阅读字库）：

```bash
tools/fontconv/build/fontconv \
  --font /usr/share/fonts/noto-cjk/NotoSerifCJK-Regular.ttc \
  --face-index 2 --size 32 --render mono --hinting native --minimal \
  --name font_ui_32 --output ap/font/font_ui_32 --format c --text <212 字符集>
```

## 当前进度

- [x] **A0** 工程骨架、SD 挂载、目录枚举、编译与分区校验
- [x] **A1** PAL 抽象层 + 平台无关内核迁移 + 宿主单测
- [x] **A3** UI 层：`ui_renderer` / `reader_font` / `font_engine` / `menu` / `file_browser` /
      `display_settings` / `font_settings` / `recent_files`；**休眠已删除**（主菜单 4 项）
- [x] **A4** `txt_reader` 移植：fd I/O、双核索引流水线、章节扫描、`.ridx` 持久化；
      键值存储改用 EasyFlash；**阅读页/跳转菜单已接入状态机**
- [x] **A5** 触摸：驱动封装 + 手势识别 + 命中测试；FT6336U 已接入、编译通过
- [x] **A2** 墨水屏驱动：SSD1677 初始化 / 温补 LUT / 整屏 / 快速 / 局部刷新，
      SPI1 + DMA，已接入 `app.cpp::present_frame()`（映射已用板厂位图验证；
      TextAA 通电策略与耗时已在 §2.1.1 实测）
- [x] **A6a** 独立 BMP 图片查看：1/2/24-bit；24-bit 抖动为 16 级灰度，
      文件浏览可识别 `.bmp`，图片查看器支持上/下滑切换上一张/下一张
- [x] **A6b** EPUB 内嵌 JPEG / BMP 插图：tjpgd 流式解码（1/1~1/8 IDCT 缩放）与
      `bmp_decoder`，行内 box 缩放 + 抖动写入 480x800 `frame16`，
      再走 `epd_display_image_gray4()`（详见 `PLAN_EPUB.md` P1）
- [x] **A6c** 独立 `.jpg/.jpeg` 文件查看：文件浏览识别 JPEG（大小写/别名/
      文件头嗅探），tjpgd 解 baseline、stb_image 兜底 progressive，
      再走 `frame16` → 灰度波形；WiFi 上传白名单同步放行
- [x] **EPUB**：ZIP/deflate（tinfl）、XHTML→文本与标记行、`.reader_cache`
      持久化、插图抽取与显示（详见 `PLAN_EPUB.md` P0/P1）
- [x] **WiFi 传书**：SoftAP + HTTP 单连接服务、网页目录浏览/上传/下载/重命名/删除/新建目录
- [x] **电池检测**：BAT_ADC/BAT_CTL 30s 采样、主菜单显示、`reader_bat` 现场标定落盘
- [x] **TXT 编码**：UTF-8 / UTF-16 / GBK 自动识别；文件名 GBK↔UTF-8 转码；
      章节标题去重/去前导空白/标点结尾规则与章节列表行距约束
- [ ] 实机联调收尾（触摸坐标标定、UI 手感微调、灰度波形/LUT 调参）

## 交互设计（触摸）

| 界面 | 手势 | 动作 |
| --- | --- | --- |
| 子页面 | 点击左下角“返回”框 | 返回上一层 |
| 主菜单 | 点击菜单行 | 直接进入该项 |
| 文件浏览 | 点击列表行 | 打开文件 / 进入目录 |
| 文件浏览 | 上滑 / 下滑 | 下一页 / 上一页（整页，隐藏选中项不再逐行移动） |
| 章节跳转 | 点击章节行 | 跳到该章节 |
| 章节跳转 | 上滑 / 下滑 | 下一页 / 上一页（整页） |
| 阅读页 | 点击左半屏 / 右半屏 | 上一页 / 下一页 |
| 阅读页 | 上滑 / 下滑 | 下一页 / 上一页 |
| 阅读页 | 屏幕顶部向下滑 | 打开章节跳转 |
| 阅读页 | 右划 | 返回文件浏览 |
| 图片查看（BMP/JPEG） | 触摸左上角不可见热区 | 返回文件浏览 |
| 图片查看（BMP/JPEG） | 上滑 / 下滑 | 下一张 / 上一张图片 |
| 设置 | 点击分类（阅读/图片/显示） | 进入该分类后再展开选项 |
| 设置（分类内） | 点击选项 | 立即切换该项；点击左下角返回或长按回到分类 |

主菜单、文件和章节列表不显示常驻焦点高亮，触摸行直接执行操作。
阅读页正文左右区域点击翻页，屏幕顶部向下滑打开章节列表，右划返回文件浏览。阅读页不显示按键或返回控件。其他子页面使用左下角返回框，图片查看页不叠加任何文字、图标或标签。

手势阈值在 `ap/reader/config.h`：

```c
#define TOUCH_TAP_MAX_MS        300   // 点击时长上限
#define TOUCH_TAP_MAX_MOVE_PX   24    // 点击允许位移
#define TOUCH_DOUBLE_TAP_MS     300   // 双击窗口
#define TOUCH_LONGPRESS_MS      700   // 长按阈值
#define TOUCH_SWIPE_MIN_PX      60    // 判为滑动的最小位移
#define TOUCH_SWIPE_MAX_MS      600   // 滑动时长上限
```

### 串口 CLI 仍保留（调试后门）

触摸驱动起不来时会自动回退到 CLI，也可以随时手动验证界面：

```text
n  下一页 / 下一项        p  上一页 / 上一项
o  确认                  b  返回（长按确认）
d  双击                  s  打印当前状态
r  重新扫描 SD 目录
```

旧写法 `reader up|down|ok|back|double|state|dir` 仍可用（脚本兼容）。

### 电池调试 / 标定命令

```text
reader_bat              查看当前电压、生效的 scale/offset
reader_bat 4120         现场标定：当前实际 4.12V（单位 mV）
reader_bat reset        恢复出厂默认（1/2 分压、无偏移）
```

`reader_bat 4120` 会立刻采样一次、按 `新比例 = 旧比例 × 实际 / 显示`
反算并写入 EasyFlash，随即刷新主菜单上的电压显示。

## 资源占用（当前构建实测）

`make bk7258 PROJECT=reader` 成功后 `build_summary.txt`：

| 区域 | 大小 | 已用 | 占比 |
| --- | --- | --- | --- |
| AP FLASH（链接区） | 1920 KB（0x1E0000） | 1 045 552 B（约 1021 KB） | **53.18%** |
| AP RAM | 336 KB（0x54000） | 164 108 B | 47.70% |
| AP PSRAM heap | 14.93 MB（0xEEE000） | 运行时分配 | - |

AP FLASH 还剩 **920 528 B（约 899 KiB）**（`primary_ap_app` 分区 2040 KB，code 分区链接区 = 分区×32/34）。
`ota` 分区同步扩到 2040 KB（0x363000），覆盖 AP 写满时的压缩 OTA 包（当前 1 403 312 B）。
当前产物：`build/bk7258/reader/package/all-app.bin`（2,573,248 B）与
`app_pack.rbl`（1,403,312 B），由 `make bk7258 PROJECT=reader` 在 SDK 根目录生成。
改分区表后必须整片烧 `all-app.bin`，旧 `easyflash_ap`（阅读进度）位于旧地址，会被重新格式化。
图片页的 `frame16`（384 KB）和解码暂存是运行时从 PSRAM/SRAM 分配的，不占静态 RAM。
索引构建的 64 KiB `bmp_advances` 码点宽度表优先放内部 SRAM（逐字形随机查表），
内部 SRAM 分配失败时自动回退 PSRAM。
