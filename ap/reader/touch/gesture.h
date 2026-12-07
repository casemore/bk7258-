#pragma once

// READER 触摸手势识别
//
// 输入是触摸面板上报的原始点（down/move/up），输出是高层动作。
// 本文件刻意不含任何硬件依赖，可以在宿主机上单测。
//
// 识别规则（阈值见 config.h）：
//   Tap         按下->抬起，时长 <= TOUCH_TAP_MAX_MS，位移 <= TOUCH_TAP_MAX_MOVE_PX
//   DoubleTap   两次 Tap，间隔 <= TOUCH_DOUBLE_TAP_MS
//   LongPress   按住 >= TOUCH_LONGPRESS_MS（在按住期间就发出，不必等抬起）
//   Swipe       位移 >= TOUCH_SWIPE_MIN_PX 且时长 <= TOUCH_SWIPE_MAX_MS

#include <cstdint>

namespace reader::touch {

struct Point {
  int x = 0;
  int y = 0;
};

enum class SwipeDir : uint8_t { None, Up, Down, Left, Right };

enum class GestureType : uint8_t {
  None,
  Tap,
  DoubleTap,
  LongPress,
  Swipe,
};

struct Gesture {
  GestureType type = GestureType::None;
  Point at;           // Tap/DoubleTap: 抬起点；LongPress: 按下点；Swipe: 起点
  SwipeDir swipe = SwipeDir::None;
  /* 触发这个手势的触摸事件时间戳（Tap/DoubleTap/Swipe 是抬起时刻，
   * LongPress 是按下时刻）。用于端到端延迟测量。
   *
   * 注意不能用"手势产生时刻"：Tap 要等双击窗口（TOUCH_DOUBLE_TAP_MS=300ms）
   * 过去才由 tick() 补发，用产生时刻会把这段等待漏掉，测出来的延迟偏小
   * 整整 300ms。 */
  uint32_t event_ms = 0;
};

/**
 * 手势识别器。
 *
 * 用法：把面板上报的原始点按时间顺序喂给 on_down / on_move / on_up，
 * 每次调用后检查 poll() 是否产生了手势。
 *
 * 注意：LongPress 需要在按住期间由 tick() 驱动（面板没点就不上报），
 * 所以调用方应周期性调用 tick(now_ms)。
 */
class Recognizer {
 public:
  void on_down(Point at, uint32_t now_ms);
  void on_move(Point at, uint32_t now_ms);
  void on_up(Point at, uint32_t now_ms);

  /** 周期调用，用于在"按住不动"时触达长按判定阈值。 */
  void tick(uint32_t now_ms);

  /** 取出一个已识别的手势；没有则返回 type == None。 */
  Gesture poll();

  bool pressed() const { return pressed_; }

  /** 清空内部状态（切换界面时调用，避免跨界面的误配对）。 */
  void reset();

 private:
  void emit_tap(Point at, uint32_t now_ms);
  void push(Gesture gesture);

  bool pressed_ = false;
  Point down_at_;
  Point last_at_;
  uint32_t down_ms_ = 0;
  bool long_sent_ = false;

  // 待配对的第一次 tap
  bool tap_pending_ = false;
  uint32_t tap_ms_ = 0;
  Point tap_at_;

  Gesture pending_[4];
  int pending_count_ = 0;

  // 位置缓存：移动过远就不再是 tap
  int max_move_ = 0;
};

}  // namespace reader::touch
