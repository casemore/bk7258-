#pragma once

#include "pal/pal_err.h"

// READER 内部输入事件总线
//
// 重要：这不是"物理按键"抽象。本设备没有按键，输入只有电容触摸；
// 这里保留 Event/Button 这套枚举，是为了让菜单状态机与 ESP 版本的
// 代码结构保持一致（A5 阶段手势层会把触摸翻译成这些事件）。
//
// 当前实际使用情况：
//   * A3 阶段：由串口 CLI 直接调用 StateMachine::on_input() 注入事件，
//     用于在没有触摸面板时调试 UI。
//   * A5 阶段：touch_driver -> gesture -> 本枚举 -> StateMachine。

namespace reader::input {

enum class Button : unsigned char { Up, Down, Confirm };

enum class EventType : unsigned char {
  Press,
  Release,
  LongPress,
  LongPressRepeat,
  DoubleClick,
  TouchPagePrevious,
  TouchPageNext,
  TouchOpenJump,
  TouchExit,
  TouchHome,
  TouchShelf,
  TouchWifi,
  TouchSettings,
  TouchResume,
};

struct Event {
  Button button;
  EventType type;
};

}  // namespace reader::input
