// Binary semaphores.
#pragma once
#include <chrono>
#include <condition_variable>
#include <mutex>
#include "FreeRTOS.h"
#include "chip.h"
struct TestSemaphore {
  std::mutex lock;
  std::condition_variable given;
  bool on = false;
};
using SemaphoreHandle_t = TestSemaphore *;
inline SemaphoreHandle_t xSemaphoreCreateBinary() { return new TestSemaphore; }
inline BaseType_t xSemaphoreGive(SemaphoreHandle_t s) {
  std::lock_guard<std::mutex> guard(s->lock);
  s->on = true;
  s->given.notify_one();
  return pdTRUE;
}
inline BaseType_t xSemaphoreTake(SemaphoreHandle_t s, TickType_t ticks) {
  if (ticks > 0)
    chip::semaphore_waits++;
  std::unique_lock<std::mutex> guard(s->lock);
  if (!s->given.wait_for(guard, std::chrono::milliseconds(ticks), [s] { return s->on; }))
    return pdFALSE;
  s->on = false;
  return pdTRUE;
}
