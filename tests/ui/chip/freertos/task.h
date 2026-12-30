// A task is a thread.
#pragma once
#include <cstdint>
#include <thread>
constexpr int pdPASS = 1;
inline int xTaskCreate(void (*fn)(void *), const char *, uint32_t, void *arg, int, void *) {
  std::thread(fn, arg).detach();
  return pdPASS;
}
inline void vTaskDelete(void *) {}
