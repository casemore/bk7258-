set(incs
    .
    reader
    reader/epub
    reader/third_party/miniz
    reader/third_party/tjpgd
    reader/third_party/stb
    pal
    font
    )

# font_ui_32 是纯 C 的 const 数据表（212 字形 / 约 116 KB），直接编进本组件。
set(srcs
    ap_main.c
    font/font_ui_32.c

    reader/reader_sdcard.c
    reader/reader_cli.c
    reader/reader_ipc.c
    reader/touch_probe.c
    reader/epd_driver.c

    pal/pal_err.c
    pal/pal_time.c
    pal/pal_mem.c
    pal/pal_rtos.c
    pal/pal_kv.c
    pal/pal_file.c
    pal/pal_dir.c
    pal/pal_wifi.c
    pal/pal_net.c

    reader/app.cpp
    reader/font_engine.cpp
    reader/text_codec.cpp
    reader/chapter_detector.cpp
    reader/dirty_rect.cpp
    reader/text_layout.cpp
    reader/reader_index.cpp
    reader/file_browser.cpp
    reader/filename_codec.cpp
    reader/recent_files.cpp
    reader/reader_progress.cpp
    reader/reader_font.cpp
    reader/font_settings.cpp
    reader/display_settings.cpp
    reader/ui_renderer.cpp
    reader/image_dither.cpp
    reader/image_scale.cpp
    reader/image_frame16.cpp
    reader/bmp_decoder.cpp
    reader/menu.cpp
    reader/touch/gesture.cpp
    reader/touch/hit_test.cpp
    reader/touch/touch_driver.cpp
    reader/txt_reader.cpp
    reader/reading_session.cpp
    reader/wifi_http_util.cpp
    reader/wifi_web_ui.cpp
    reader/wifi_file_service.cpp

    # EPUB：ZIP/deflate（miniz 只编 tinfl）、流式 XHTML→文本、缓存、插图。
    reader/third_party/miniz/miniz.c
    reader/third_party/tjpgd/tjpgd.c
    reader/third_party/stb/stb_image_impl.cpp
    reader/epub/epub_common.cpp
    reader/epub/epub_xml.cpp
    reader/epub/epub_marker.cpp
    reader/epub/epub_zip.cpp
    reader/epub/epub_inflate.cpp
    reader/epub/epub_html.cpp
    reader/epub/epub_meta.cpp
    reader/epub/epub_cache.cpp
    reader/epub/epub_image.cpp
    reader/epub/epub_jpeg_progressive.cpp
    )

armino_component_register(SRCS "${srcs}" INCLUDE_DIRS "${incs}"
                          PRIV_REQUIRES "bk_cli;bk_vfs;fatfs;bk_pm;bk_system;os;driver;bk_peripheral;bk_wifi;bk_netif;lwip_intf_v2_1")

# SDK 全局 CXX 选项带 -std=gnu++11 且排在后面（后出现的 -std 生效）。
# 用 target_compile_options 追加到目标自己的选项末尾才能覆盖成功。
#
# 不能用 component_compile_options(${COMPONENT_LIB} ...)：它会把 ${COMPONENT_LIB}
# 当成普通选项塞进全局标记串，产生 "__armino_ap: No such file or directory"。
target_compile_options(${COMPONENT_LIB} PRIVATE
    $<$<COMPILE_LANGUAGE:CXX>:-std=gnu++17>
    $<$<COMPILE_LANGUAGE:CXX>:-fno-rtti>
    $<$<COMPILE_LANGUAGE:CXX>:-DREADER_PLATFORM_BK=1>
    # 阅读器的索引/排版/渲染是本机唯一的 CPU 热点，单独用 -O3（SDK 默认 -Os）。
    # 目标级选项排在全局 -Os 之后，后出现的 -O 生效。
    # 只对 reader 组件生效：SDK 第三方代码（FatFs/EasyFlash/backtrace）在 -O3
    # 下会触发 -Werror 的启发式告警，而且不在性能热路径上。
    #
    # 尝试启用 Cortex-M33 的可选 DSP 扩展：SDK 全局是 +nodsp，这里在目标
    # 选项末尾覆盖；只影响 reader 组件，预编译 SDK 库仍按 nodsp 编译。
    # 硬件必须实际实现 DSP，否则会跑出未定义指令。
    $<$<COMPILE_LANGUAGE:C>:-mcpu=cortex-m33>
    $<$<COMPILE_LANGUAGE:CXX>:-mcpu=cortex-m33>
    $<$<COMPILE_LANGUAGE:C>:-O3>
    $<$<COMPILE_LANGUAGE:CXX>:-O3>
    )
