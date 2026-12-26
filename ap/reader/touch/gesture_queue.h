#pragma once

#include <atomic>
#include "gesture.h"
#include "config.h"

namespace reader::touch {

// Only body navigation can be combined. A right swipe leaves the reader,
// and vertical swipes starting in the header open the chapter list.
inline int page_step(const Gesture& g, int header) {
  if (g.type == GestureType::Tap) return g.at.x < EPD_WIDTH / 2 ? -1 : 1;
  if (g.type != GestureType::Swipe) return 0;
  if (g.swipe == SwipeDir::Left) return 1;
  if (g.at.y < header) return 0;
  if (g.swipe == SwipeDir::Up) return 1;
  if (g.swipe == SwipeDir::Down) return -1;
  return 0;
}

// Single producer (recognizer), single consumer (UI). Only publish complete
// gestures. A full queue drops the incoming gesture, never half a touch.
class GestureQueue {
 public:
  static constexpr unsigned capacity = 16;

  bool push(const Gesture& gesture) {
    const unsigned head = head_.load(std::memory_order_relaxed);
    if (head - tail_.load(std::memory_order_acquire) == capacity) return false;
    events_[head % capacity] = gesture;
    head_.store(head + 1, std::memory_order_release);
    return true;
  }

  bool pop(Gesture& gesture) {
    const unsigned tail = tail_.load(std::memory_order_relaxed);
    if (tail == head_.load(std::memory_order_acquire)) return false;
    gesture = events_[tail % capacity];
    tail_.store(tail + 1, std::memory_order_release);
    return true;
  }

  // Clamp each step in order so "back, forward" on page zero lands on page one.
  // Stop at the first non-turn. Never delay a solitary tap to await more taps.
  int combine(int first, uint32_t page, uint32_t count, int header) {
    int delta = 0;
    auto step = [&](int dir) {
      const int64_t next = static_cast<int64_t>(page) + delta + dir;
      if (next >= 0 && next < count) delta += dir;
    };
    step(first);
    unsigned tail = tail_.load(std::memory_order_relaxed);
    const unsigned end = head_.load(std::memory_order_acquire);
    while (tail != end) {
      const int dir = page_step(events_[tail % capacity], header);
      if (!dir) break;
      step(dir);
      ++tail;
    }
    tail_.store(tail, std::memory_order_release);
    return delta;
  }

  void discard() {
    tail_.store(head_.load(std::memory_order_acquire), std::memory_order_release);
  }

 private:
  Gesture events_[capacity]{};
  std::atomic<unsigned> head_{0}, tail_{0};
};

}  // namespace reader::touch
