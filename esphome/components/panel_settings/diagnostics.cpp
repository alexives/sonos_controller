#include "panel_settings.h"

#include <ctime>

#include <esp_attr.h>
#include <esp_heap_caps.h>
#include <esp_system.h>

#include "esphome/components/sonos/memory.h"
#include "esphome/components/sonos/sonos_component.h"
#include "esphome/core/crash_report.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"
#include "esphome/core/time.h"

#ifdef USE_WIFI
#include "esphome/components/wifi/wifi_component.h"
#endif

namespace esphome::panel_settings {

static const char *const TAG = "diagnostics";

// In one line of the cache, so that it is written in one step.
static __NOINIT_ATTR alignas(16) RunTime run_time;

// Unix time, 0 while the clock is not right.
static uint32_t clock_now() {
  const time_t t = ::time(nullptr);
  return t > 1700000000 ? t : 0;
}

static void write_time(uint32_t at, char *out, size_t size) {
  const ESPTime t = ESPTime::from_epoch_local(at);
  snprintf(out, size, "%04u-%02u-%02u %02u:%02u", t.year, t.month, t.day_of_month, t.hour, t.minute);
}

#ifdef USE_CRASH_REPORT
// Not inlined: the report is 200 bytes, which leave the stack again here.
static __attribute__((noinline)) bool read_crash(Crash &to) {
  CrashReport from;
  if (!crash_report_get(from))
    return false;
  to.pc = from.pc;
  to.kind = static_cast<uint8_t>(from.reason);
  to.core = from.crashed_core;
  to.has_cause = (from.flags & CRASH_REPORT_FLAG_CAUSE) != 0;
  to.cause = from.cause;
  to.has_address = (from.flags & CRASH_REPORT_FLAG_FAULT_ADDRESS) != 0;
  to.address = from.fault_address;
  to.other_build = (from.flags & CRASH_REPORT_FLAG_BUILD_MATCHES) == 0;
  for (size_t i = 0; i < from.core_count && i < from.cores.size(); i++) {
    const auto &core = from.cores[i];
    const size_t n = std::min<size_t>(core.count, Crash::FRAMES);
    std::copy_n(core.addresses.begin(), n, i == 0 ? to.frames : to.other);
    (i == 0 ? to.count : to.other_count) = n;
  }
  return true;
}
#endif

void Diagnostics::setup(const std::string &version) {
  this->version_ = version;
  this->started_ = millis_64();
  this->pref_ = global_preferences->make_preference<RestartRecord>(fnv1_hash("panel_settings_restarts"), true);
  // Not on the stack. With no RAM for it, the list is empty.
  if (::sonos_core::memory_free(sizeof(RestartRecord), 2 * sizeof(RestartRecord))) {
    auto record = std::make_unique<RestartRecord>();
    if (this->pref_.load(record.get()))
      this->log_.load(*record);
  }
  Crash crash{};
  bool crashed = false;
#ifdef USE_CRASH_REPORT
  crashed = read_crash(crash);
#endif
  this->log_.start(esp_reset_reason(), version.c_str(), crashed ? &crash : nullptr, &run_time);
  run_time.set(this->log_.starts(), 0);
  ESP_LOGI(TAG, "Start %" PRIu32 ": %s (code %u)", this->log_.starts(), reason_text(this->log_.restart(0).reason),
           this->log_.restart(0).code);
  if (!this->save_())
    return;
#ifdef USE_CRASH_REPORT
  // Otherwise the chip gives the same crash again after the next restart.
  if (crashed)
    crash_report_clear();
#endif
}

uint32_t Diagnostics::up_s_() const { return (millis_64() - this->started_) / 1000; }

void Diagnostics::loop() {
  const uint32_t now = millis();
  if (now - this->last_run_ < 1000)
    return;
  this->last_run_ = now;
  const uint32_t up_s = this->up_s_();
  run_time.set(this->log_.starts(), up_s);
  bool write;
  {
    LockGuard guard(this->lock_);
    write = this->log_.run(up_s, clock_now());
  }
  if (write)
    this->save_();
}

void Diagnostics::on_shutdown() {
  {
    LockGuard guard(this->lock_);
    this->log_.stop(this->next_, this->up_s_());
  }
  this->save_();
}

bool Diagnostics::save_() {
  // The preferences make copies, and no RAM for one restarts the chip.
  bool ok = ::sonos_core::memory_free(sizeof(RestartRecord), 3 * sizeof(RestartRecord));
  if (ok) {
    LockGuard guard(this->lock_);
    ok = this->pref_.save(&this->log_.seal());
  }
  ok = ok && global_preferences->sync();
  if (!ok)
    ESP_LOGW(TAG, "Could not save the list of restarts");
  return ok;
}

std::string Diagnostics::text(const char *device, bool has_psram, sonos::SonosComponent *sonos) {
  std::string out;
  // The web server sends a copy.
  if (!::sonos_core::memory_free(RestartLog::MAX_TEXT, 2 * RestartLog::MAX_TEXT))
    return out;
  const uint32_t internal = MALLOC_CAP_INTERNAL | MALLOC_CAP_8BIT;
  DeviceStatus now{};
  now.device = device;
  now.version = this->version_.c_str();
  now.up_s = this->up_s_();
  now.clock = clock_now();
  now.free_ram = heap_caps_get_free_size(internal);
  now.lowest_ram = heap_caps_get_minimum_free_size(internal);
  now.largest_block = heap_caps_get_largest_free_block(internal);
  now.has_psram = has_psram;
  if (has_psram)
    now.free_psram = heap_caps_get_free_size(MALLOC_CAP_SPIRAM);
#ifdef USE_WIFI
  auto *wifi = wifi::global_wifi_component;
  now.wifi = wifi != nullptr && wifi->is_connected();
  if (now.wifi)
    now.rssi = wifi->wifi_rssi();
#endif
  if (sonos != nullptr) {
    sonos->controller().read([&now](const ::sonos_core::State &s) { now.rooms = s.rooms.size(); });
    now.subscriptions = sonos->controller().subscriptions();
  }
  out.reserve(RestartLog::MAX_TEXT);
  LockGuard guard(this->lock_);
  this->log_.write(out, now, write_time);
  return out;
}

}  // namespace esphome::panel_settings
