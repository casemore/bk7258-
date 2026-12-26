#!/usr/bin/env bash
# READER 宿主机单元测试
#
# 这些测试直接编译 projects/reader/ap/reader 下的"平台无关内核"，
# 与固件共用同一份源码，用来保证排版/分页/索引格式在移植后行为一致。
#
# 用法：  projects/reader/tests/run_host_tests.sh

set -euo pipefail

HERE="$(cd "$(dirname "${BASH_SOURCE[0]}")" && pwd)"
ROOT="$(cd "$HERE/.." && pwd)"
AP="$ROOT/ap"
CORE="$AP/reader"
EPUB="$CORE/epub"
MINIZ="$CORE/third_party/miniz"
OUT="${TMPDIR:-/tmp}/reader_host_tests"
mkdir -p "$OUT"

CXX="${CXX:-g++}"
CC="${CC:-gcc}"
FLAGS=(-std=c++17 -Wall -Wextra -Werror -I"$CORE" -I"$EPUB" -I"$MINIZ" \
       -I"$CORE/third_party/tjpgd" -I"$CORE/third_party/stb" -I"$AP/pal" -I"$AP" -I"$HERE/stubs")

# tinfl / tjpgd 是 C 源码，用 C 编译器单独编译，避免 g++ 按 C++ 解释 .c。
MINIZ_OBJ="$OUT/miniz.o"
TJPGD_OBJ="$OUT/tjpgd.o"
"$CC" -std=c11 -O2 -c "$MINIZ/miniz.c" -o "$MINIZ_OBJ"
"$CC" -std=c11 -O2 -c "$CORE/third_party/tjpgd/tjpgd.c" -o "$TJPGD_OBJ"

# u8g2 同理：纯 C 源码，单独编译成 .o 再与 C++ 一起链接。
U8G2="$CORE/third_party/u8g2"
U8G2_OBJS=()
for src in "$U8G2"/*.c; do
    obj="$OUT/u8g2_$(basename "$src" .c).o"
    "$CC" -std=c99 -O2 -c -I"$U8G2" "$src" -o "$obj"
    U8G2_OBJS+=("$obj")
done

# EPUB 内核共用的源文件。
EPUB_CORE=("$EPUB/epub_common.cpp" "$EPUB/epub_zip.cpp" "$EPUB/epub_inflate.cpp")
HOST_PAL="$HERE/host_pal.cpp"

# CP936（GBK）码表：正文转码用的就是 FatFs 那张表（FF_CODE_PAGE=936），
# 直接从 SDK 编译 ffunicode.c —— 测的是固件里跑的那份代码，不是替身。
# 每个链了 text_codec.cpp 的用例都要它，所以直接并进公共 FLAGS：分散加到 6 个
# run_test 调用点上，迟早会漏掉一个。
FATFS_SRC="$(cd "$ROOT/../.." && pwd)/ap/components/fatfs"
FFUNICODE_OBJ="$OUT/ffunicode.o"
GBK_REAL_TABLE=0
if [[ -f "$FATFS_SRC/ffunicode.c" ]]; then
    if "$CC" -std=c11 -O2 -w -c "$FATFS_SRC/ffunicode.c" -o "$FFUNICODE_OBJ" \
            -I"$FATFS_SRC" -I"$HERE/stubs"; then
        GBK_REAL_TABLE=1
    fi
fi
if [[ $GBK_REAL_TABLE -eq 0 ]]; then
    echo "== warning: SDK ffunicode.c 不可用，GBK 断言将跳过（用空表占位）"
    cat > "$OUT/gbk_stub.c" <<'STUB'
unsigned short ff_oem2uni(unsigned short oem, unsigned short cp) {
    (void)oem; (void)cp; return 0;
}
unsigned short ff_uni2oem(unsigned short uni, unsigned short cp) {
    (void)uni; (void)cp; return 0;
}
STUB
    "$CC" -std=c11 -c "$OUT/gbk_stub.c" -o "$FFUNICODE_OBJ"
fi
FLAGS+=("$FFUNICODE_OBJ" "-DREADER_HOST_GBK_TABLE=$GBK_REAL_TABLE")

pass=0
fail=0

run_test() {
    local name="$1"; shift
    # Sources/objects and link-only flags may be mixed; -l/-pthread style flags
    # must come after the objects, so they are collected and appended.
    local sources=() link_flags=()
    local arg
    for arg in "$@"; do
        case "$arg" in
            -l*|-pthread|-Wl,*|-L*) link_flags+=("$arg") ;;
            *) sources+=("$arg") ;;
        esac
    done
    printf "== %-28s " "$name"
    if "$CXX" "${FLAGS[@]}" "${sources[@]}" -o "$OUT/$name" "${link_flags[@]}" \
        && "$OUT/$name"; then
        echo "PASS"
        pass=$((pass + 1))
    else
        echo "FAIL"
        fail=$((fail + 1))
    fi
}

run_test test_text_codec \
    "$HERE/test_text_codec.cpp" "$CORE/text_codec.cpp"

run_test test_chapter_detector \
    "$HERE/test_chapter_detector.cpp" "$CORE/chapter_detector.cpp"

run_test test_text_aa \
    "$HERE/test_text_aa.cpp" "$CORE/text_aa.c"

run_test test_dirty_rect \
    "$HERE/test_dirty_rect.cpp" "$CORE/dirty_rect.cpp"

# 电池电压的换算逻辑：分压比、标定偏移、合法性区间、格式化。
# 纯整数实现，不依赖 SDK 浮点格式化。
run_test test_battery_math \
    "$HERE/test_battery_math.cpp" "$CORE/battery_math.cpp"

# 电池标定的持久化往返。同时验证 host_pal_kv 的 get_blob 语义与真实现
# 一致（容量不足必须失败）—— 现场"标定后重启失效"就是被不一致的 stub
# 掩盖掉的。
run_test test_battery_calibration_kv \
    "$HERE/test_battery_calibration_kv.cpp" "$HERE/host_pal_kv.cpp" \
    "$AP/pal/pal_err.c"

# EasyFlash ENV 的 RAM 索引（SDK 补丁 0007）。直接编译 SDK 里的 ef_env.c，
# 用 RAM 冒充 flash，测的就是固件里跑的那份代码。三种 EF_ENV_INDEX_SIZE：
#   0   —— 打补丁前的纯扫描实现，当基准
#   192 —— 固件默认值
#   4   —— 极端溢出，逼索引整体降级为全量扫描
# 三者必须给出完全相同的读写结果。
EF_SRC="$(cd "$ROOT/../.." && pwd)/ap/components/easy_flash/easy_flash_V4.X"
if [[ -d "$EF_SRC/src" ]]; then
    EF_UTILS="$OUT/ef_utils.o"
    "$CC" -std=c11 -O2 -c "$EF_SRC/src/ef_utils.c" -o "$EF_UTILS" \
        -I"$HERE/host_ef" -I"$EF_SRC/inc"
    for size in 0 192 4; do
        EF_ENV="$OUT/ef_env_$size.o"
        if ! "$CC" -std=c11 -O2 -w -DEF_ENV_INDEX_SIZE=$size -c "$EF_SRC/src/ef_env.c" \
                -o "$EF_ENV" -I"$HERE/host_ef" -I"$EF_SRC/inc" -I"$EF_SRC/port"; then
            printf "== %-28s FAIL (ef_env.c did not compile)\n" "test_ef_env_index[$size]"
            fail=$((fail + 1))
            continue
        fi
        run_test "test_ef_env_index_$size" \
            "-DEF_ENV_INDEX_SIZE=$size" "-I$HERE/host_ef" "-I$EF_SRC/inc" \
            "$HERE/test_ef_env_index.cpp" "$EF_ENV" "$EF_UTILS"
    done
else
    echo "== test_ef_env_index skipped (SDK easy_flash not found at $EF_SRC)"
fi

run_test test_text_layout \
    "$HERE/test_text_layout.cpp" "$CORE/text_layout.cpp" "$CORE/chapter_detector.cpp" \
    "$CORE/font_engine.cpp" "$EPUB/epub_marker.cpp" "$EPUB/epub_common.cpp"

# UTF-16 索引窗口策略：必须与逐页参考实现给出相同的页边界，
# 且转码字节量随文件线性增长（回归 98 秒建索引那次约 50 倍写放大）。
run_test test_index_pipeline \
    "$HERE/test_index_pipeline.cpp" "$CORE/text_codec.cpp" "$CORE/text_layout.cpp" \
    "$CORE/chapter_detector.cpp" "$CORE/font_engine.cpp" "$EPUB/epub_marker.cpp" \
    "$EPUB/epub_common.cpp"

run_test test_reader_index \
    "$HERE/test_reader_index.cpp" "$CORE/reader_index.cpp"

# 真实 Reader 的 UTF-16 分页：索引必须覆盖整本书，且每一页都要能被 read_page()
# 读出来（页跨度不得超过 16 KiB）。test_index_pipeline 用的是手写的分页模型，
# 固件里的双重推进 bug 它看不见，所以这里直接驱动 txt_reader.cpp。
run_test test_utf16_index \
    "$HERE/test_utf16_index.cpp" "$CORE/txt_reader.cpp" "$CORE/text_layout.cpp" \
    "$CORE/text_codec.cpp" "$CORE/chapter_detector.cpp" "$CORE/reader_index.cpp" \
    "$CORE/font_engine.cpp" "$EPUB/epub_marker.cpp" "$EPUB/epub_common.cpp" \
    "$HERE/host_reader_env.cpp" "$CORE/ui_metrics.cpp" "$HOST_PAL" "$CORE/../pal/pal_err.c" -pthread

# GBK 正文：网上抓的中文 TXT 绝大多数是 GBK（无 BOM）。必须和 UTF-8 一样能
# 分页、索引、读回 —— 这正是"这个 txt 不支持"那类报告。
run_test test_gbk_index \
    "$HERE/test_gbk_index.cpp" "$CORE/txt_reader.cpp" "$CORE/text_layout.cpp" \
    "$CORE/text_codec.cpp" "$CORE/chapter_detector.cpp" "$CORE/reader_index.cpp" \
    "$CORE/font_engine.cpp" "$EPUB/epub_marker.cpp" "$EPUB/epub_common.cpp" \
    "$HERE/host_reader_env.cpp" "$CORE/ui_metrics.cpp" "$HOST_PAL" "$CORE/../pal/pal_err.c" -pthread

# 判断「要不要显示建索引提示」必须看索引内容而不是文件是否存在：文件存在但
# 签名过期时曾经静默重建整本（实教28.txt 重建 992 页却没有提示页）。
run_test test_index_freshness \
    "$HERE/test_index_freshness.cpp" "$CORE/txt_reader.cpp" "$CORE/text_layout.cpp" \
    "$CORE/text_codec.cpp" "$CORE/chapter_detector.cpp" "$CORE/reader_index.cpp" \
    "$CORE/font_engine.cpp" "$EPUB/epub_marker.cpp" "$EPUB/epub_common.cpp" \
    "$HERE/host_reader_env.cpp" "$CORE/ui_metrics.cpp" "$HOST_PAL" "$CORE/../pal/pal_err.c" -pthread

# 章节标题前有一个空行时，那一行不能被单独提交成一页（实教28.txt 第 348 页
# 只有 2 字节，就是一个换行，阅读时显示为空白页）。
run_test test_blank_line_chapter \
    "$HERE/test_blank_line_chapter.cpp" "$CORE/txt_reader.cpp" "$CORE/text_layout.cpp" \
    "$CORE/text_codec.cpp" "$CORE/chapter_detector.cpp" "$CORE/reader_index.cpp" \
    "$CORE/font_engine.cpp" "$EPUB/epub_marker.cpp" "$EPUB/epub_common.cpp" \
    "$HERE/host_reader_env.cpp" "$CORE/ui_metrics.cpp" "$HOST_PAL" "$CORE/../pal/pal_err.c" -pthread

# EPUB 缓存分页：章节标记行正好结束在 512 KiB 读块边界时，不能提交一个只有
# 隐形标记的空页（固件里曾出现 20 字节的空白页）。
run_test test_epub_block_boundary \
    "$HERE/test_epub_block_boundary.cpp" "$CORE/txt_reader.cpp" "$CORE/text_layout.cpp" \
    "$CORE/text_codec.cpp" "$CORE/chapter_detector.cpp" "$CORE/reader_index.cpp" \
    "$CORE/font_engine.cpp" "$EPUB/epub_marker.cpp" "$EPUB/epub_common.cpp" \
    "$HERE/host_reader_env.cpp" "$CORE/ui_metrics.cpp" "$HOST_PAL" "$CORE/../pal/pal_err.c" -pthread

# 文件浏览：.jpg/.jpeg/.JPG/.JPEG 必须进入图片项（假 VFS，不需要 SD 卡）
run_test test_file_browser \
    "$HERE/test_file_browser.cpp" "$CORE/file_browser.cpp" "$AP/pal/pal_err.c"

# 触摸手势识别：不含硬件依赖，可完整在宿主验证
run_test test_gesture \
    "$HERE/test_gesture.cpp" "$CORE/touch/gesture.cpp" -pthread

# 章节跳转列表的行几何：最后一行必须落在左下角"返回"按钮上方，否则章节一多
# 就"返回键和章节标题重影"（现场问题）。同时校验点返回键不会被当成跳章。
run_test test_chapter_rows \
    "$HERE/test_chapter_rows.cpp" "$CORE/touch/hit_test.cpp" \
    "$CORE/ui_metrics.cpp" "$AP/pal/pal_err.c"

# UI 全尺寸字体几何：状态栏/设置页/关于页等动态布局不能互相压住。
run_test test_ui_metrics \
    "$HERE/test_ui_metrics.cpp" "$CORE/ui_metrics.cpp" \
    "$CORE/touch/hit_test.cpp" "$AP/pal/pal_err.c"

# u8g2 图形适配层：u8g2 画的图形必须逐位正确落到 1bpp 帧上。
# 依赖 display_settings（inverted 语义）与 host_pal（pal_psram_malloc：
# tile 缓冲放 PSRAM，不占内部 SRAM），KV 走内存版 host_pal_kv。
run_test test_ui_gfx \
    "$HERE/test_ui_gfx.cpp" "$CORE/ui_gfx.cpp" "$CORE/display_settings.cpp" \
    "$CORE/ui_metrics.cpp" "$HERE/host_ui_font.cpp" \
    "$HERE/host_pal_kv.cpp" "$HOST_PAL" "$AP/pal/pal_err.c" -I"$U8G2" "${U8G2_OBJS[@]}"

# 图片通路：cover 几何 / YUYV 行缩放 / 16 级抖动 / 灰阶桶位平面 / 控制器顺序打包。
# 纯计算，不需要屏和 SDK。
run_test test_image_pipeline \
    "$HERE/test_image_pipeline.cpp" "$CORE/image_scale.cpp" "$CORE/image_frame16.cpp" \
    "$AP/pal/pal_err.c"

# WiFi 传书：HTTP / multipart 解析与流式 boundary 扫描（纯函数）
run_test test_wifi_http \
    "$HERE/test_wifi_http.cpp" "$CORE/wifi_http_util.cpp"

# ── EPUB 提取内核 ─────────────────────────────────────────────
# 与固件共用同一份 ap/reader/epub 源码；ZIP 解析、XML、XHTML→文本、
# 标记行、meta.bin 都在宿主完整验证。deflate 走真实的 tinfl（miniz）。

run_test test_epub_xml \
    "$HERE/test_epub_xml.cpp" "$EPUB/epub_xml.cpp" "$EPUB/epub_common.cpp"

run_test test_epub_marker \
    "$HERE/test_epub_marker.cpp" "$EPUB/epub_marker.cpp" "$EPUB/epub_common.cpp"

run_test test_epub_zip \
    "$HERE/test_epub_zip.cpp" "${EPUB_CORE[@]}" "$MINIZ_OBJ" "$HOST_PAL"

run_test test_epub_meta \
    "$HERE/test_epub_meta.cpp" "${EPUB_CORE[@]}" "$EPUB/epub_meta.cpp" \
    "$MINIZ_OBJ" "$HOST_PAL"

run_test test_epub_html \
    "$HERE/test_epub_html.cpp" "$EPUB/epub_html.cpp" "$EPUB/epub_xml.cpp" \
    "$EPUB/epub_common.cpp"

run_test test_epub_layout \
    "$HERE/test_epub_layout.cpp" "$CORE/text_layout.cpp" "$CORE/chapter_detector.cpp" \
    "$CORE/font_engine.cpp" "$EPUB/epub_marker.cpp" "$EPUB/epub_common.cpp"

run_test test_epub_cache \
    "-DEPUB_CACHE_ROOT=\"$OUT/epub_cache_root\"" \
    "$HERE/test_epub_cache.cpp" "${EPUB_CORE[@]}" "$EPUB/epub_html.cpp" \
    "$EPUB/epub_xml.cpp" "$EPUB/epub_meta.cpp" "$EPUB/epub_marker.cpp" \
    "$EPUB/epub_cache.cpp" "$MINIZ_OBJ" "$HOST_PAL"

run_test test_epub_fixtures \
    "-DEPUB_CACHE_ROOT=\"$OUT/epub_fixture_cache\"" \
    "-DEPUB_FIXTURE_DIR=\"$HERE/fixtures\"" \
    "$HERE/test_epub_fixtures.cpp" "${EPUB_CORE[@]}" "$EPUB/epub_html.cpp" \
    "$EPUB/epub_xml.cpp" "$EPUB/epub_meta.cpp" "$EPUB/epub_marker.cpp" \
    "$EPUB/epub_cache.cpp" "$MINIZ_OBJ" "$HOST_PAL"

# tjpgd 缩放通路：scale=1/2 必须等于 scale=0 的 box 平均，且为 R,G,B 顺序。
run_test test_tjpgd_scale \
    "-DEPUB_FIXTURE_DIR=\"$HERE/fixtures\"" \
    "$HERE/test_tjpgd_scale.cpp" "$TJPGD_OBJ"

# 插图通路：夹具里的 deflate JPEG/BMP 经真实 tjpgd 渲染成 480x800 灰度帧。
run_test test_epub_image \
    "-DEPUB_FIXTURE_DIR=\"$HERE/fixtures\"" \
    "$HERE/test_epub_image.cpp" "${EPUB_CORE[@]}" "$EPUB/epub_image.cpp" \
    "$EPUB/epub_jpeg_progressive.cpp" "$CORE/third_party/stb/stb_image_impl.cpp" \
    "$CORE/image_scale.cpp" "$CORE/image_frame16.cpp" "$CORE/image_dither.cpp" \
    "$CORE/bmp_decoder.cpp" "$MINIZ_OBJ" "$TJPGD_OBJ" "$HOST_PAL" "$AP/pal/pal_err.c"

# Exercise the exact compiled UI assets and both bitmap formats.
run_test test_firmware_ui \
    "-DTEST_FONT_DIR=\"$ROOT/fonts\"" \
    -DREADER_HOST_REAL_FONT "$HERE/host_reader_env.cpp" -pthread \
    "$CORE/reading_session.cpp" "$CORE/text_aa.c" "$CORE/txt_reader.cpp" "$CORE/text_codec.cpp" "$CORE/reader_index.cpp" \
    "$HERE/test_firmware_ui.cpp" "$AP/font/rikka.S" "-Wa,-I$AP/font" -I"$AP/font" \
    "$CORE/ui_renderer.cpp" "$CORE/ui_metrics.cpp" "$CORE/touch/hit_test.cpp" \
    "$CORE/menu.cpp" "$CORE/reader_font.cpp" "$CORE/font_engine.cpp" "$CORE/font_settings.cpp" \
    "$CORE/file_browser.cpp" "$CORE/filename_codec.cpp" "$CORE/display_settings.cpp" \
    "$CORE/reader_progress.cpp" "$CORE/recent_files.cpp" "$CORE/shelf.cpp" \
    "$CORE/text_layout.cpp" "$CORE/chapter_detector.cpp" "$EPUB/epub_marker.cpp" \
    "-DEPUB_CACHE_ROOT=\"$OUT/shelf_cache\"" "-DEPUB_FIXTURE_DIR=\"$HERE/fixtures\"" \
    "$EPUB/epub_cache.cpp" "$EPUB/epub_meta.cpp" "${EPUB_CORE[@]}" \
    "$EPUB/epub_xml.cpp" "$EPUB/epub_html.cpp" "$EPUB/epub_image.cpp" \
    "$EPUB/epub_jpeg_progressive.cpp" "$CORE/third_party/stb/stb_image_impl.cpp" \
    "$CORE/image_scale.cpp" "$CORE/image_frame16.cpp" "$CORE/image_dither.cpp" \
    "$CORE/bmp_decoder.cpp" "$MINIZ_OBJ" "$TJPGD_OBJ" \
    "$HERE/host_pal_kv.cpp" "$HOST_PAL" "$AP/pal/pal_err.c"

# Python 原型测试（排版/分页/索引格式的主机参考实现）
PYTEST=""
for cand in pytest "python3 -m pytest" "python -m pytest" "$HOME/anaconda3/bin/python -m pytest"; do
    if $cand --version >/dev/null 2>&1; then
        PYTEST="$cand"
        break
    fi
done

echo
if [ -n "$PYTEST" ]; then
    printf "== %-28s " "pytest"
    if (cd "$HERE" && $PYTEST -q >/dev/null 2>&1); then
        echo "PASS"
        pass=$((pass + 1))
    else
        echo "FAIL"
        fail=$((fail + 1))
    fi
else
    echo "== pytest skipped (not installed)"
fi

echo
echo "----------------------------------------"
echo "passed: $pass   failed: $fail"
test "$fail" -eq 0