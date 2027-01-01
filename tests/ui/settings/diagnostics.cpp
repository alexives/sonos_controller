// /api/diagnostics: why the device restarted and how it is now. The list
// itself has its own tests: programs/restart_log.
#include "device.h"

#include <regex>

#include <esp_heap_caps.h>

#include "esphome/components/sonos/memory.h"
#include "esphome/core/crash_report.h"

using namespace settings;

namespace {

constexpr int POWER = 1, FIRMWARE = 3, CRASH = 4, TASK_WATCHDOG = 6;

// A device with this version, which starts after a reset of this kind.
struct Started : Device {
  Started(const std::string &version, int reset, Memory memory = KEEP) : Device(memory) {
    chip::reset_reason = reset;
    if (reset == POWER)
      chip::lose_power();
    this->settings.set_version(version);
    this->start();
  }
  std::string text() {
    const Reply r = this->get("/api/diagnostics");
    CHECK(r.status == 200 && r.type.find("text/plain") == 0);
    return r.body;
  }
  // The loop runs after this many seconds.
  void after(uint32_t s) {
    chip::pass(s * 1000);
    this->loop();
  }
  void shut_down() {
    t->on_main([this] { this->settings.on_shutdown(); });
  }
};

// The blobs, to see whether one was written. Not the Sonos systems: they are
// saved once, when the Sonos task finds them, which can be in any of these tests.
std::map<uint32_t, std::vector<uint8_t>> flash() {
  std::lock_guard<std::mutex> guard(chip::nvs.lock);
  auto blobs = chip::nvs.blobs;
  blobs.erase(esphome::fnv1_hash("panel_settings_systems"));
  return blobs;
}

size_t flash_bytes() {
  size_t n = 0;
  for (const auto &b : flash())
    n += b.second.size();
  return n;
}

void keep_a_crash() {
  auto &c = esphome::test_crash;
  c.flags = esphome::CRASH_REPORT_FLAG_PRESENT | esphome::CRASH_REPORT_FLAG_BUILD_MATCHES |
            esphome::CRASH_REPORT_FLAG_CAUSE | esphome::CRASH_REPORT_FLAG_FAULT_ADDRESS;
  c.reason = esphome::CrashReason::CRASH_REASON_EXCEPTION;
  c.crashed_core = 1;
  c.pc = 0x42012344;
  c.cause = 7;
  c.fault_address = 0x10;
  c.core_count = 2;
  c.cores[0].core = 1;
  c.cores[0].count = 2;
  c.cores[0].addresses = {0x42012344, 0x4200ABCD};
  c.cores[1].count = 1;
  c.cores[1].addresses = {0x40380000};
}

// How many rooms the device found.
size_t wait_for_rooms() {
  size_t rooms = 0;
  t->until([&rooms] {
    t->sonos()->controller().read([&rooms](const sonos_core::State &s) { rooms = s.rooms.size(); });
    return rooms > 0;
  });
  return rooms;
}

UI_TEST(settings_diagnostics_sign_in) {
  Started d("1.4.0", POWER, EMPTY);
  CHECK(d.web.request({.url = "/api/diagnostics"}).status == 401);
  const auto r = d.web.request({.url = "/api/diagnostics", .headers = {{"Cookie", "sonos_panel=wrong"}}});
  CHECK(r.status == 401 && !has(r.body, "1.4.0"));
  CHECK(has(d.text(), "Sonos Panel, version 1.4.0\n"));
}

UI_TEST(settings_diagnostics_now) {
  chip::free_heap = 180000;
  chip::lowest_heap = 150000;
  chip::largest_block = 90000;
  chip::free_psram = 28000000;
  esphome::wifi::global_wifi_component->rssi = -61;
  const size_t rooms = wait_for_rooms();
  CHECK(t->quiet());
  const size_t subscriptions = t->net.subscriptions();
  CHECK(rooms > 0 && subscriptions > 0);
  CHECK(t->until([&] { return t->sonos()->controller().subscriptions() == subscriptions; }));
  t->set_time(1798718400);  // 2026-12-31 12:00 UTC
  Started d("1.4.0", POWER, EMPTY);
  d.after(7260);
  CHECK(d.text().find("Sonos Panel, version 1.4.0\n"
                      "Clock: 2026-12-31 12:00\n"
                      "Running for: 2 h 1 min\n"
                      "Free RAM: 180000 bytes, lowest 150000, largest block 90000\n"
                      "Free PSRAM: 28000000 bytes\n"
                      "WiFi signal: -61 dBm\n"
                      "Rooms: " + std::to_string(rooms) + ", subscriptions: " +
                          std::to_string(subscriptions) + "\n") == 0);
  t->on_main([] { esphome::wifi::global_wifi_component->connected = false; });
  CHECK(has(d.text(), "WiFi: not connected\n"));

  Device dial;
  dial.settings.set_dial(true);
  dial.start();
  const std::string text = dial.get("/api/diagnostics").body;
  CHECK(text.find("Sonos Dial, version ") == 0 && !has(text, "PSRAM"));
}

UI_TEST(settings_diagnostics_restarts) {
  t->set_time(1000);  // no clock yet
  {
    Started d("1.3.0", POWER, EMPTY);
    d.after(100);
    CHECK(has(d.text(), "Last restarts (1 in total)\nTime not known: Power on, or the reset button\n"));
    CHECK(has(d.text(), "Clock: not set\n"));
    d.after(3600);
    d.after(1800);
  }
  // The power went: the time that flash has. The clock is right later.
  {
    Started d("1.3.0", POWER);
    CHECK(has(d.text(), "Version 1.3.0 had run for at least 1 h 1 min\n"));
    t->set_time(1798718400);
    d.after(120);
    CHECK(has(d.text(), "\n2026-12-31 11:58: Power on, or the reset button. Version 1.3.0 had run for at least"));
    d.set("reboot", "");  // the page does this after an upload
    d.shut_down();
  }
  // The same version again is an update too, when a file was uploaded.
  {
    Started d("1.3.0", FIRMWARE);
    CHECK(has(d.text(), ": Update. Version 1.3.0 had run for 2 min\n"));
    CHECK(has(d.text(), "\n2026-12-31 11:58: Power on"));
    d.after(60);
    d.shut_down();
  }
  {
    Started d("1.3.0", FIRMWARE);
    CHECK(has(d.text(), ": Restart by the firmware. Version 1.3.0 had run for 1 min\n"));
    d.shut_down();
  }
  Started d("1.4.0", FIRMWARE);
  CHECK(has(d.text(), "Last restarts (5 in total)\n") && has(d.text(), ": Update. Version 1.3.0 had run for 0 s\n"));
  CHECK(!has(d.text(), "Last crash"));
}

UI_TEST(settings_diagnostics_crash) {
  {
    Started d("1.4.0", POWER, EMPTY);
    d.after(100);
    d.after(200);
  }
  keep_a_crash();
  const std::string crash = "Exception on core 1, cause 7, memory address 0x00000010\n"
                            "Program address: 0x42012344\n"
                            "Backtrace: 0x42012344 0x4200abcd\n"
                            "Other core: 0x40380000\n";
  {
    Started d("1.4.0", CRASH);
    // The RAM kept the run time of up to a second before.
    CHECK(has(d.text(), ": Crash. Version 1.4.0 had run for 5 min\n"));
    CHECK(has(d.text(), crash) && !has(d.text(), "another build"));
    CHECK(esphome::test_crash.flags == 0);  // or the next start would find it again
  }
  {
    Started d("1.4.0", POWER);
    CHECK(has(d.text(), crash) && has(d.text(), "Last restarts (3 in total)\n"));
  }
  Started d("1.4.0", TASK_WATCHDOG);
  CHECK(has(d.text(), ": Watchdog: the firmware hung (code 6)."));
  CHECK(has(d.text(), "The chip kept no address of it\n") && !has(d.text(), "0x42012344"));
}

// Starts that crashed before the settings could save it; then safe mode
// restarts the device.
UI_TEST(settings_diagnostics_crash_then_safe_mode) {
  { Started d("1.4.0", POWER, EMPTY); }
  keep_a_crash();
  for (int reset : {FIRMWARE, POWER}) {
    Started d("1.4.0", reset);
    CHECK(has(d.text(), "\nLast crash\nTime not known: Crash. Version 1.4.0"));
    CHECK(has(d.text(), "Program address: 0x42012344") && esphome::test_crash.flags == 0);
  }
}

UI_TEST(settings_diagnostics_crash_of_another_build) {
  { Started d("1.3.0", POWER, EMPTY); }
  keep_a_crash();
  esphome::test_crash.flags = esphome::CRASH_REPORT_FLAG_PRESENT;
  esphome::test_crash.cores[0].count = 200;  // more than there is room for
  Started d("1.3.0", CRASH);
  CHECK(has(d.text(), "another build") && !has(d.text(), "cause") && !has(d.text(), "memory address"));
}

// Nothing of this may stop the start, and the list is then a new one.
UI_TEST(settings_diagnostics_faults) {
  { Started d("1.4.0", POWER, EMPTY); }
  const size_t size = flash_bytes();
  std::map<uint32_t, std::vector<uint8_t>> before = flash();
  {
    Started d("1.4.0", CRASH);
    CHECK(has(d.text(), "(2 in total)"));
  }
  CHECK(flash_bytes() == size);  // one blob of the same size
  // Only the list changed. Damage it.
  const auto after = flash();
  int changed = 0;
  for (const auto &[key, blob] : before) {
    if (after.at(key) == blob)
      continue;
    changed++;
    std::lock_guard<std::mutex> guard(chip::nvs.lock);
    chip::nvs.blobs[key][100] ^= 1;
  }
  CHECK(changed == 1);
  {
    Started d("1.4.0", POWER);
    CHECK(has(d.text(), "Last restarts (1 in total)\n"));
  }
  // Flash that takes nothing: the page shows this start, and the crash stays
  // for the next one.
  chip::nvs.full = true;
  keep_a_crash();
  {
    Started d("1.4.0", CRASH);
    CHECK(has(d.text(), "Last restarts (2 in total)\n") && has(d.text(), "Program address: 0x42012344"));
    CHECK(esphome::test_crash.flags != 0);
    d.after(3700);
    CHECK(has(d.text(), "Running for: 1 h 1 min\n"));
    d.shut_down();
  }
  chip::nvs.full = false;
  // Short of RAM: no list, no text, no write, and it goes on.
  before = flash();
  sonos_core::memory_for_test = [](size_t, size_t) { return false; };
  {
    Started d("1.4.0", CRASH);
    CHECK(d.get("/api/diagnostics").status == 503);
    d.after(3700);
    CHECK(flash() == before);
    sonos_core::memory_for_test = nullptr;
    CHECK(has(d.text(), "Last restarts (1 in total)\n"));
  }
}

// Flash wears out.
UI_TEST(settings_diagnostics_writes) {
  t->set_time(1000);
  Started d("1.4.0", POWER, EMPTY);
  auto last = flash();
  int writes = 0;
  for (int min = 1; min <= 5 * 60; min++) {
    d.after(60);
    auto now = flash();
    writes += now != last;
    last = std::move(now);
  }
  CHECK(writes == 5);
}

UI_TEST(settings_diagnostics_nothing_private) {
  chip::ip = chip::EXAMPLE_IP;
  esphome::wifi::global_wifi_component->ssid = "MadeUp Home WiFi";
  Started d("1.4.0", POWER, EMPTY);
  d.set("album", "https://photos.example.com/album/#MadeUpAlbum123");
  std::vector<std::string> secrets{d.settings.password(), d.settings.password_grouped(), d.settings.token(),
                                   d.settings.ap_name(),  "MadeUp",                      "photos.example.com",
                                   "RINCON",              "192.0.2"};
  CHECK(wait_for_rooms() > 0);
  t->sonos()->controller().read([&secrets](const sonos_core::State &s) {
    for (const auto &r : s.rooms)
      for (const std::string &part : {r.uuid, r.name, r.label, r.ip, r.household_id})
        if (!part.empty())
          secrets.push_back(part);
  });
  keep_a_crash();
  Started again("1.4.0", CRASH);
  again.after(60);
  const std::string text = again.text();
  CHECK(has(text, "Last crash"));
  for (const std::string &secret : secrets)
    CHECK(!has(text, secret));
  CHECK(!std::regex_search(text, std::regex(R"(\d+\.\d+\.\d+\.\d+|([0-9A-Fa-f]{2}:){3}|://)")));
}

}  // namespace
