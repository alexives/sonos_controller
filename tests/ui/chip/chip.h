// The state of the chip that a test can read and set. The other files here are
// test versions of the ESP-IDF headers that our components include, and
// instead/ has those of a few ESPHome headers: they go before the real ones.
// components/chip has the code.
// After a new file in instead/, run make -C tests clean: a build that is there
// already does not notice that the header now comes from another place.
#pragma once

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <map>
#include <mutex>
#include <vector>

namespace chip {

// Moves millis() forward, also for LVGL and set_timeout(). The clock on the
// wall (UiTest::set_time) and the one of the Sonos core (sonos/clock.h) are
// apart, so that a jump does not end the subscriptions of the speakers.
void pass(uint32_t ms);

// network::is_connected(). The WiFi component has its own state: see
// components/wifi/wifi_component.h.
inline std::atomic<bool> online{true};
// network::get_ip_addresses(): four numbers, or 0 for none. With one, the
// speakers send their events there, so set it after the start.
inline std::atomic<uint32_t> ip{0};
constexpr uint32_t EXAMPLE_IP = 192u << 24 | 0 << 16 | 2 << 8 | 10;  // 192.0.2.10 (RFC 5737)

inline std::atomic<size_t> free_heap{1 << 20}, largest_block{1 << 20};
inline std::atomic<bool> no_memory{false};  // heap_caps_malloc() gives nullptr
inline std::atomic<size_t> largest_malloc{SIZE_MAX};  // it gives nullptr for more than this
inline std::atomic<bool> no_task{false};    // xTaskCreate() fails
inline std::atomic<uint32_t> slept_ms{0};   // by vTaskDelay(), all tasks together
inline std::atomic<int> restarts{0}, nvs_erased{0};  // the program goes on after both

// What is not given back yet: esp_http_client clients, and blocks of
// heap_caps_malloc(). The program ends without the leak check of asan.
inline std::atomic<int> http_clients{0}, heap_blocks{0};

// How long esp_http_client waits for the server. 0: as the caller asked.
inline std::atomic<int> http_timeout_ms{0};
// esp_http_client_write() fails, as when the connection ends there.
inline std::atomic<bool> http_no_write{false};

// What ESPHome's preferences hold. In RAM: a component that sets up again
// finds what it saved. The host platform itself takes no more than 255 bytes.
struct Nvs {
  std::mutex lock;
  std::map<uint32_t, std::vector<uint8_t>> blobs;
  bool full = false;  // save() fails
  std::atomic<bool> fail_sync{false};  // sync() says no, as when another component's setting is not written
};
inline Nvs nvs;

// The data partition that esp_partition_find_first() finds. As in real flash,
// a write only clears bits: without an erase first, the data is wrong.
struct Flash {
  std::vector<uint8_t> bytes = std::vector<uint8_t>(704 * 1024 + 41 * 20 * 1024, 0xFF);  // dial_art/__init__.py
  bool missing = false;
  std::atomic<bool> fail_map{false}, fail_erase{false}, fail_write{false}, fail_read{false};
  std::atomic<int> erases{0}, writes{0};
  std::atomic<int> writes_left{-1};  // the writes after this many fail; -1: none
  // Before each read, on the thread that reads. Set it while nothing runs.
  std::function<void()> on_read;
};
inline Flash flash;

}  // namespace chip
