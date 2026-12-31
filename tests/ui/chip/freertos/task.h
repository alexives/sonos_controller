// A task is a thread, and a tick is a millisecond.
#pragma once
#include <chrono>
#include <thread>
#include "FreeRTOS.h"
#include "chip.h"
inline BaseType_t xTaskCreate(void (*fn)(void *), const char *, uint32_t, void *arg, int, void *) {
  if (chip::no_task)
    return pdFAIL;
  std::thread(fn, arg).detach();
  return pdPASS;
}
inline void vTaskDelete(void *) {}
inline void vTaskDelay(TickType_t ticks) {
  chip::slept_ms += ticks;
  std::this_thread::sleep_for(std::chrono::milliseconds(ticks));
}
