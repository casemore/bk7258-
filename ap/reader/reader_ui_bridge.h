#pragma once

// 供 C 侧（CLI）驱动 C++ 状态机的桥接层。
//
// 之所以分这一层：cli 组件是纯 C，直接 include C++ 的 menu.h 会失败。

#ifdef __cplusplus
extern "C" {
#endif

typedef enum {
    READER_UI_UP = 0,
    READER_UI_DOWN,
    READER_UI_OK,
    READER_UI_BACK,
    READER_UI_DOUBLE,
} reader_ui_action_t;

void reader_ui_inject(reader_ui_action_t action);
void reader_ui_dump_state(void);
void reader_ui_rescan(void);

int reader_cli_init(void);

#ifdef __cplusplus
}
#endif
