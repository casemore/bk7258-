// READER 触摸手势识别实现

#include "gesture.h"

#include <cstdlib>

#include "config.h"

namespace reader::touch {
namespace {

int abs_i(int v) { return v < 0 ? -v : v; }

int max_i(int a, int b) { return a > b ? a : b; }

bool elapsed_at_least(uint32_t now, uint32_t start, uint32_t span) {
  return static_cast<int32_t>(now - start) >= static_cast<int32_t>(span);
}

}  // namespace

void Recognizer::reset() {
  pressed_ = false;
  long_sent_ = false;
  pending_count_ = 0;
  max_move_ = 0;
}

void Recognizer::push(Gesture gesture) {
  // 容量满时丢弃最旧的，保证新事件不丢（避免卡在过期状态）。
  if (pending_count_ >= 4) {
    for (int i = 1; i < 4; ++i) pending_[i - 1] = pending_[i];
    pending_count_ = 3;
  }
  pending_[pending_count_++] = gesture;
}

void Recognizer::on_down(Point at, uint32_t now_ms) {
  pressed_ = true;
  down_at_ = at;
  last_at_ = at;
  down_ms_ = now_ms;
  long_sent_ = false;
  max_move_ = 0;
}

void Recognizer::on_move(Point at, uint32_t now_ms) {
  (void)now_ms;
  if (!pressed_) return;
  last_at_ = at;
  const int dx = abs_i(at.x - down_at_.x);
  const int dy = abs_i(at.y - down_at_.y);
  max_move_ = max_i(max_move_, max_i(dx, dy));
}

void Recognizer::on_up(Point at, uint32_t now_ms) {
  if (!pressed_) return;
  pressed_ = false;
  last_at_ = at;

  const uint32_t held = now_ms - down_ms_;
  const int dx = at.x - down_at_.x;
  const int dy = at.y - down_at_.y;
  const int adx = abs_i(dx);
  const int ady = abs_i(dy);

  /* 1) 滑动：位移够大且时长够短。长按之后不认滑动。 */
  if (!long_sent_ && (adx >= TOUCH_SWIPE_MIN_PX || ady >= TOUCH_SWIPE_MIN_PX) &&
      held <= TOUCH_SWIPE_MAX_MS) {
    Gesture gesture;
    gesture.type = GestureType::Swipe;
    gesture.at = down_at_;
    gesture.event_ms = now_ms;   /* 抬起时刻 */
    if (adx > ady) {
      gesture.swipe = (dx > 0) ? SwipeDir::Right : SwipeDir::Left;
    } else {
      gesture.swipe = (dy > 0) ? SwipeDir::Down : SwipeDir::Up;
    }
    /* 滑动会打断双击配对：用户已经明确在做别的动作了。 */
    push(gesture);
    return;
  }

  /* 2) 长按：按下期间 tick() 已经发过事件，抬起时不再产生 tap。 */
  if (long_sent_) {
    return;
  }

  /* 3) 位移过大：既不是 tap 也不是 swipe（例如缓慢拖动），丢弃。 */
  if (max_move_ > TOUCH_TAP_MAX_MOVE_PX) {
    return;
  }

  /* 4) 按住太久但还没到长按阈值：不算 tap。 */
  if (held > TOUCH_TAP_MAX_MS && held < TOUCH_LONGPRESS_MS) {
    return;
  }

  emit_tap(at, now_ms);
}

void Recognizer::emit_tap(Point at, uint32_t now_ms) {
  /* 位移过大的按下-抬起不是点击。on_up() 里已经筛过一次，但慢速拖动
   * （位移很大、时长又超过 swipe 上限）会走到这里，必须再守一道，
   * 否则会被误判成 tap。 */
  if (max_move_ > TOUCH_TAP_MAX_MOVE_PX) return;

  /* ★ 立即发出，不再等双击窗口。
   *
   * 原来这里把第一次 tap 挂起（tap_pending_），等 TOUCH_DOUBLE_TAP_MS
   * （300ms）过去才由 tick() 补发，为的是让双击不被误判成两次单击。
   * 但双击在状态机里没有任何处理分支（menu.cpp 里不响应 DoubleClick），
   * 这 300ms 纯粹是白等 —— 每一次点击都要多等 300ms 才看到反应。
   *
   * 现在直接发 Tap，用户点下去立刻响应。若将来要恢复双击，把双击窗口
   * 的挂起逻辑加回来即可（GestureType::DoubleTap 仍然保留）。 */
  Gesture gesture;
  gesture.type = GestureType::Tap;
  gesture.at = at;
  gesture.event_ms = now_ms;   /* 抬起时刻 */
  push(gesture);
}

void Recognizer::tick(uint32_t now_ms) {
  /* 长按：按住期间触发长按阈值 */
  if (pressed_ && !long_sent_ && elapsed_at_least(now_ms, down_ms_, TOUCH_LONGPRESS_MS)) {
    long_sent_ = true;
    Gesture gesture;
    gesture.type = GestureType::LongPress;
    gesture.at = down_at_;
    gesture.event_ms = down_ms_;   /* 按下时刻 */
    push(gesture);
  }

}

Gesture Recognizer::poll() {
  if (pending_count_ == 0) return Gesture{};
  Gesture gesture = pending_[0];
  for (int i = 1; i < pending_count_; ++i) pending_[i - 1] = pending_[i];
  --pending_count_;
  return gesture;
}

}  // namespace reader::touch
