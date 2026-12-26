// READER 触摸手势识别 —— 宿主单元测试
//
// 手势识别不含任何硬件依赖，因此可以在 PC 上完整验证阈值行为。
// 这些测试直接编译固件里同一份 gesture.cpp。

#include <cassert>
#include <cstdint>
#include <cstdio>
#include <thread>

#include "touch/gesture.h"
#include "touch/gesture_queue.h"

using reader::touch::Gesture;
using reader::touch::GestureType;
using reader::touch::Point;
using reader::touch::Recognizer;
using reader::touch::SwipeDir;

namespace {

Point pt(int x, int y) {
  Point p;
  p.x = x;
  p.y = y;
  return p;
}

// 模拟一次完整点击：按下 -> 抬起。
// 双击功能已取消，Tap 在 on_up() 里立即发出，不需要再 tick 等窗口。
Gesture tap(Recognizer& r, Point at, uint32_t start_ms) {
  r.on_down(at, start_ms);
  r.on_up(at, start_ms + 50);
  return r.poll();
}

void test_single_tap() {
  Recognizer r;
  Gesture g = tap(r, pt(100, 200), 1000);
  assert(g.type == GestureType::Tap);
  assert(g.at.x == 100 && g.at.y == 200);
  /* event_ms 是抬起时刻（按下 1000 + 50），不是手势产生时刻。
   * 端到端延迟测量依赖这个值。 */
  assert(g.event_ms == 1050);

  // 抬起即发出，之后不应再有事件
  assert(r.poll().type == GestureType::None);
  std::puts("PASS single tap");
}

void test_double_tap_disabled() {
  /* 双击功能已取消：Tap 抬起即发出，不再挂起等双击窗口。
   * 两次快速点击应该产生两个独立的 Tap（而不是一个 DoubleTap），
   * 这样每次点击都能立刻响应，省掉原来那 300ms 等待。 */
  Recognizer r;
  r.on_down(pt(100, 200), 1000);
  r.on_up(pt(100, 200), 1050);
  Gesture first = r.poll();
  assert(first.type == GestureType::Tap);        // 第一次点击立即发出
  assert(first.event_ms == 1050);                // 时间戳是抬起时刻

  r.on_down(pt(102, 201), 1150);
  r.on_up(pt(102, 201), 1200);
  Gesture second = r.poll();
  assert(second.type == GestureType::Tap);       // 第二次也是 Tap
  assert(second.event_ms == 1200);
  assert(r.poll().type == GestureType::None);
  std::puts("PASS double tap disabled: two immediate taps");
}

void test_long_press() {
  Recognizer r;
  r.on_down(pt(50, 60), 2000);
  // 按住超过长按阈值：tick 期间就应发出
  r.tick(2000 + 800);
  Gesture g = r.poll();
  assert(g.type == GestureType::LongPress);
  assert(g.at.x == 50 && g.at.y == 60);

  // 抬起后不应再产生 tap（Tap 现在立即发出，不需要等窗口）
  r.on_up(pt(50, 60), 2900);
  assert(r.poll().type == GestureType::None);
  std::puts("PASS long press");
}

void test_swipe_up() {
  Recognizer r;
  r.on_down(pt(240, 600), 3000);
  r.on_move(pt(240, 500), 3050);
  r.on_move(pt(240, 400), 3100);
  r.on_up(pt(240, 400), 3150);

  Gesture g = r.poll();
  assert(g.type == GestureType::Swipe);
  assert(g.swipe == SwipeDir::Up);
  std::puts("PASS swipe up");
}

void test_swipe_directions() {
  {
    Recognizer r;
    r.on_down(pt(240, 400), 0);
    r.on_up(pt(240, 600), 100);
    Gesture g = r.poll();
    assert(g.type == GestureType::Swipe && g.swipe == SwipeDir::Down);
  }
  {
    Recognizer r;
    r.on_down(pt(100, 400), 0);
    r.on_up(pt(400, 400), 100);
    Gesture g = r.poll();
    assert(g.type == GestureType::Swipe && g.swipe == SwipeDir::Right);
  }
  {
    Recognizer r;
    r.on_down(pt(400, 400), 0);
    r.on_up(pt(100, 400), 100);
    Gesture g = r.poll();
    assert(g.type == GestureType::Swipe && g.swipe == SwipeDir::Left);
  }
  std::puts("PASS swipe directions");
}

void test_slow_drag_is_swipe_not_tap() {
  /* 位移超过 tap 上限但仍在 swipe 时长内：应该判为滑动，而不是点击。
   * 这保证了"翻页滑动"不会因为手指停了一下就变成"单击刷新"。 */
  Recognizer r;
  r.on_down(pt(100, 100), 0);
  r.on_move(pt(100, 400), 200);
  r.on_up(pt(100, 400), 500);   // 500ms <= TOUCH_SWIPE_MAX_MS(600)
  Gesture g = r.poll();
  assert(g.type == GestureType::Swipe);
  assert(r.poll().type == GestureType::None);   // 不能再补发一次 tap
  std::puts("PASS slow drag is swipe, not tap");
}

void test_overlong_drag_is_dropped() {
  /* 时长超过 swipe 上限又不满足 tap：整段作废。 */
  Recognizer r;
  r.on_down(pt(100, 100), 0);
  r.on_move(pt(100, 400), 200);
  r.on_up(pt(100, 400), 900);   // 900ms > 600，且 < 长按 700? 不，已超长按
  /* 900ms 已过长按阈值，但 tick 没被调用，所以没发长按；
   * 抬起时 long_sent_ 为 false，走位移判断分支 -> 被丢弃。 */
  assert(r.poll().type == GestureType::None);
  std::puts("PASS overlong drag dropped");
}

void test_hold_too_long_is_not_tap() {
  Recognizer r;
  r.on_down(pt(100, 100), 0);
  // 500ms：超过 tap 上限(300) 但没到长按阈值(700)
  r.on_up(pt(100, 100), 500);
  assert(r.poll().type == GestureType::None);
  std::puts("PASS medium hold rejected");
}

void test_reset() {
  Recognizer r;
  r.on_down(pt(10, 10), 0);
  r.reset();
  assert(!r.pressed());
  r.tick(1000);
  assert(r.poll().type == GestureType::None);
  std::puts("PASS reset");
}

void test_queued_turns() {
  reader::touch::GestureQueue q;
  Recognizer r;
  const auto next = tap(r, pt(400, 200), 10);
  const auto prev = tap(r, pt(40, 200), 100);
  assert(q.push(next) && q.combine(-1, 0, 4, 60) == 1);
  assert(q.push(prev) && q.combine(1, 3, 4, 60) == -1);
  assert(q.push(prev) && q.combine(1, 2, 4, 60) == 0);
  Gesture g;
  g.type = GestureType::Swipe;
  g.at = pt(120, 20);
  g.swipe = SwipeDir::Up;
  assert(q.push(next) && q.push(g) && q.push(prev));
  assert(q.combine(1, 0, 8, 60) == 2);
  assert(q.pop(g) && g.swipe == SwipeDir::Up);
  assert(q.pop(g) && g.at.x == prev.at.x);
  g.type = GestureType::Swipe;
  g.swipe = SwipeDir::Right;
  assert(q.push(g) && q.push(next) && q.combine(1, 0, 8, 60) == 1);
  assert(q.pop(g) && g.swipe == SwipeDir::Right);
  q.discard();
  assert(!q.pop(g));
  for (unsigned i = 0; i < q.capacity; ++i) assert(q.push(next));
  assert(!q.push(prev));
  assert(q.combine(1, 0, 100, 60) == 1 + int(q.capacity));

  std::thread producer([&] {
    Gesture event = next;
    for (unsigned i = 0; i < 50000; ++i) {
      event.event_ms = i;
      while (!q.push(event)) std::this_thread::yield();
    }
  });
  for (unsigned i = 0; i < 50000; ++i) {
    while (!q.pop(g)) std::this_thread::yield();
    assert(g.event_ms == i);
  }
  producer.join();
  assert(!q.pop(g));
  std::puts("PASS queued turns and concurrent gesture delivery");
}

}  // namespace

int main() {
  test_single_tap();
  test_double_tap_disabled();
  test_long_press();
  test_swipe_up();
  test_swipe_directions();
  test_slow_drag_is_swipe_not_tap();
  test_overlong_drag_is_dropped();
  test_hold_too_long_is_not_tap();
  test_reset();
  test_queued_turns();
  std::puts("ALL TESTS PASSED");
  return 0;
}
