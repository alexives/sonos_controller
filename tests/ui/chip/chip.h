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
// free_psram: what a part asks for with MALLOC_CAP_SPIRAM. lowest_heap: since the start.
inline std::atomic<size_t> free_psram{32 << 20}, lowest_heap{1 << 20};
inline std::atomic<bool> no_memory{false};  // heap_caps_malloc() gives nullptr
inline std::atomic<size_t> largest_malloc{SIZE_MAX};  // it gives nullptr for more than this
inline std::atomic<bool> no_task{false};    // xTaskCreate() fails
inline std::atomic<int> tasks{0};           // how many run
inline std::atomic<uint32_t> slept_ms{0};   // by vTaskDelay(), all tasks together
inline std::atomic<int> semaphore_waits{0};  // xSemaphoreTake() calls that may wait
inline std::atomic<int> restarts{0}, nvs_erased{0};  // the program goes on after both
// esp_reset_reason(): 1 power, 3 the firmware itself, 4 a crash, 6 a watchdog.
inline std::atomic<int> reset_reason{1};
// What RAM with __NOINIT_ATTR has after the power was away: anything.
void lose_power();

// What is not given back yet: esp_http_client clients, and blocks of
// heap_caps_malloc(). The program ends without the leak check of asan.
inline std::atomic<int> http_clients{0}, heap_blocks{0};
// The same for esp_transport and esp_tls.
inline std::atomic<int> connections{0};

// vTaskDelay() does not return while this is set.
inline std::atomic<bool> hold_delay{false};

// How long esp_http_client_open() takes, as with a server that is not there.
inline std::atomic<int> http_connect_ms{0};
// How long esp_http_client waits for the server. 0: as the caller asked.
inline std::atomic<int> http_timeout_ms{0};
// esp_http_client_write() fails, as when the connection ends there.
inline std::atomic<bool> http_no_write{false};
// The TLS handshake does not end: the server says nothing.
inline std::atomic<bool> tls_waits{false};
// Where TLS breaks.
enum TlsFault { TLS_NO_FAULT, TLS_HANDSHAKE, TLS_WRITE, TLS_READ };
inline std::atomic<TlsFault> tls_fault{TLS_NO_FAULT};
// Nobody listens at the address that a lookup gives.
inline std::atomic<bool> refused{false};
// esp_http_client_init() gives nullptr; esp_transport_init() and
// esp_tls_init() do after this many more (-1: never).
inline std::atomic<bool> no_http_client{false};
inline std::atomic<int> connections_left{-1};
// Before each lookup of a server's address, on the thread that asks.
inline std::function<void()> on_lookup;
// With is_async and https, esp_http_client_open() says so many times that the
// TLS handshake goes on. INT_MAX: without end.
inline std::atomic<int> tls_steps{0};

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
  std::vector<uint8_t> bytes = std::vector<uint8_t>(704 * 1024 + 70 * 20 * 1024, 0xFF);  // dial_art/__init__.py
  bool missing = false;
  std::atomic<bool> fail_map{false}, fail_erase{false}, fail_write{false}, fail_read{false};
  std::atomic<int> erases{0}, writes{0};
  std::atomic<int> writes_left{-1};  // the writes after this many fail; -1: none
  // Before each read and each erase, on the thread that does it. Set it while nothing runs.
  std::function<void()> on_read, on_erase;
};
inline Flash flash;

}  // namespace chip
