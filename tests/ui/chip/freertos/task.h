// A task is a thread, and a tick is a millisecond.
#pragma once
#include <chrono>
#include <thread>
#include "FreeRTOS.h"
#include "chip.h"
inline BaseType_t xTaskCreate(void (*fn)(void *), const char *, uint32_t, void *arg, int, void *) {
  if (chip::no_task)
    return pdFAIL;
  chip::tasks++;
  std::thread([fn, arg] {
    fn(arg);
    chip::tasks--;
  }).detach();
  return pdPASS;
}
inline BaseType_t xTaskCreatePinnedToCore(void (*fn)(void *), const char *name, uint32_t stack, void *arg, int priority,
                                          void *task, int) {
  return xTaskCreate(fn, name, stack, arg, priority, task);
}
inline uint32_t uxTaskGetStackHighWaterMark(void *) { return 0; }
inline void vTaskDelete(void *) {}
// real time: a tick of the chip is a millisecond
inline void vTaskDelay(TickType_t ticks) {
  chip::slept_ms += ticks;
  do {
    std::this_thread::sleep_for(std::chrono::milliseconds(ticks));
  } while (chip::hold_delay);
}
