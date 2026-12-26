// Host stand-ins needed to link the real reader::text::Reader in a unit test.
//
// txt_reader.cpp depends on the font metrics (pagination), the layout height
// (pagination), the RTOS queue/task API (the SD producer thread) and bk_vfs_*
// (the atomic .ridx rename). None of that is under test here, so this file
// supplies the smallest implementation that lets the paginator run:
//
//   * one synthetic font where every codepoint has the same advance, so page
//     boundaries are independent of which glyphs a font happens to contain;
//   * the production layout height;
//   * a queue/task shim that runs the producer on a std::thread (the consumer
//     blocks on the queue, so it cannot run inline);
//   * bk_vfs_unlink/bk_vfs_rename mapped onto std::remove/std::rename.

#include <chrono>
#include <condition_variable>
#include <cstdio>
#include <cstring>
#include <deque>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include "config.h"
#include "display_settings.h"
#include "pal/pal_rtos.h"
#include "reader_font.h"
#include "ui_metrics.h"

#ifndef READER_HOST_REAL_FONT
namespace reader::font {
namespace {

constexpr int kAdvance = 34;
constexpr int kLineHeight = 46;

Glyph g_notdef{0xfffd, 0, 0, 0, 0, kAdvance, 0, 0};
Font g_font{static_cast<uint16_t>(kAdvance), static_cast<uint16_t>(kLineHeight), 37, 10, 1, 0,
            &g_notdef, nullptr};

}  // namespace

const Font& body_font() { return g_font; }
const Font& gray4_body_font() { return g_font; }
bool is_gray4_font(const Font&) { return false; }
bool body_font_is_gray4() { return false; }
bool sd_font_loaded() { return true; }
uint8_t body_font_bpp() { return 1; }
uint32_t body_font_layout_hash() { return 0; }
reader_err_t discover_sd_fonts() { return READER_ERR_NOT_FOUND; }
void release_sd_font() {}

}  // namespace reader::font

namespace reader::display {
int text_layout_height() {
  return EPD_HEIGHT - LAYOUT_MARGIN_TOP -
         ui_metrics::reader_status_bar(reader::font::body_font(), EPD_HEIGHT).height;
}
}  // namespace reader::display
#endif

extern "C" {
int bk_vfs_unlink(const char* path) { return std::remove(path) == 0 ? 0 : -1; }
int bk_vfs_rename(const char* from, const char* to) { return std::rename(from, to) == 0 ? 0 : -1; }
}

namespace {

struct HostQueue {
  std::deque<std::vector<uint8_t>> items;
  size_t item_size = 0;
  size_t depth = 0;
  std::mutex mutex;
  std::condition_variable changed;

  template <class Predicate>
  bool wait(std::unique_lock<std::mutex>& lock, uint32_t ms, Predicate ready) {
    if (ms == PAL_NO_WAIT) return ready();
    if (ms == PAL_WAIT_FOREVER) {
      changed.wait(lock, ready);
      return true;
    }
    return changed.wait_for(lock, std::chrono::milliseconds(ms), ready);
  }
};

}  // namespace

extern "C" {

int reader_task_create_on_core(int core, reader_task_fn_t fn, const char* name, uint32_t stack_bytes,
                               void* arg, int priority) {
  (void)core;
  (void)name;
  (void)stack_bytes;
  (void)priority;
  std::thread worker(fn, arg);
  worker.detach();
  return 0;
}

int reader_task_create(reader_task_fn_t fn, const char* name, uint32_t stack_bytes, void* arg,
                       int priority) {
  return reader_task_create_on_core(0, fn, name, stack_bytes, arg, priority);
}

void reader_task_delete_self(void) {}

int reader_current_core(void) { return 0; }

reader_queue_t reader_queue_create(uint32_t depth, uint32_t item_size) {
  if (depth == 0 || depth > PAL_QUEUE_MAX_DEPTH || item_size == 0) return nullptr;
  HostQueue* queue = new HostQueue();
  queue->depth = depth;
  queue->item_size = item_size;
  return queue;
}

void reader_queue_delete(reader_queue_t queue) { delete static_cast<HostQueue*>(queue); }

bool reader_queue_send(reader_queue_t queue, const void* item, uint32_t wait_ms) {
  HostQueue* q = static_cast<HostQueue*>(queue);
  if (!q || !item) return false;
  const uint8_t* bytes = static_cast<const uint8_t*>(item);
  std::unique_lock<std::mutex> lock(q->mutex);
  if (!q->wait(lock, wait_ms, [&] { return q->items.size() < q->depth; })) return false;
  q->items.emplace_back(bytes, bytes + q->item_size);
  q->changed.notify_all();
  return true;
}

bool reader_queue_recv(reader_queue_t queue, void* item, uint32_t wait_ms) {
  HostQueue* q = static_cast<HostQueue*>(queue);
  if (!q || !item) return false;
  std::unique_lock<std::mutex> lock(q->mutex);
  if (!q->wait(lock, wait_ms, [&] { return !q->items.empty(); })) return false;
  std::memcpy(item, q->items.front().data(), q->item_size);
  q->items.pop_front();
  q->changed.notify_all();
  return true;
}

reader_sem_t reader_sem_create(uint32_t) { return nullptr; }
void reader_sem_delete(reader_sem_t) {}
bool reader_sem_take(reader_sem_t, uint32_t) { return false; }
bool reader_sem_give(reader_sem_t) { return false; }

reader_mutex_t reader_mutex_create(void) { return nullptr; }
void reader_mutex_delete(reader_mutex_t) {}
bool reader_mutex_lock(reader_mutex_t) { return false; }
bool reader_mutex_unlock(reader_mutex_t) { return false; }

}  // extern "C"
