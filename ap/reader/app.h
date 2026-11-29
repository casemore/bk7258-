#pragma once

// READER 应用核心（C++ 侧入口）
//
// ap_main.c 只负责 bk_init() 和调用 reader_app_start()，
// 所有 UI/状态机/渲染都在这里。

#ifdef __cplusplus
extern "C" {
#endif

/** 初始化并启动阅读器主循环。返回 0 表示成功（不会返回，内部是常驻任务）。 */
int reader_app_start(void);

#ifdef __cplusplus
}
#endif
