// 宿主单测用的 components/log.h 替身：PAL 日志宏在测试里保持静默。
//
// 参数必须被“求值”到，否则只在日志里使用的变量会触发
// -Wunused-but-set-variable，而宿主机测试是用 -Werror 编译的。这里用一个空的
// 变参函数吸收全部参数：不输出任何东西，但保留参数的类型检查，并同时适用于
// C 和 C++（txt_reader.cpp 用 C++ 编译，pal_*.c 用 C 编译）。
#pragma once

static inline void bk_log_sink_(const char *tag, const char *fmt, ...) {
    (void)tag;
    (void)fmt;
}

#define BK_LOGE(tag, fmt, ...) bk_log_sink_((tag), (fmt), ##__VA_ARGS__)
#define BK_LOGW(tag, fmt, ...) bk_log_sink_((tag), (fmt), ##__VA_ARGS__)
#define BK_LOGI(tag, fmt, ...) bk_log_sink_((tag), (fmt), ##__VA_ARGS__)
#define BK_LOGD(tag, fmt, ...) bk_log_sink_((tag), (fmt), ##__VA_ARGS__)
#define BK_LOGV(tag, fmt, ...) bk_log_sink_((tag), (fmt), ##__VA_ARGS__)
