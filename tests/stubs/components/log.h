// 宿主单测用的 components/log.h 替身：PAL 日志宏在测试里保持静默。
#pragma once

#define BK_LOGE(tag, fmt, ...) ((void)(tag), (void)0)
#define BK_LOGW(tag, fmt, ...) ((void)(tag), (void)0)
#define BK_LOGI(tag, fmt, ...) ((void)(tag), (void)0)
#define BK_LOGD(tag, fmt, ...) ((void)(tag), (void)0)
#define BK_LOGV(tag, fmt, ...) ((void)(tag), (void)0)
