// The list of the last restarts and the text about them (restart_log.h).
#include <ctime>
#include <string>

#include "restart_log.h"
#include "test.h"

using namespace esphome::panel_settings;

namespace {

using Reason = RestartReason;
constexpr uint32_t NOON = 1798718400;  // 2026-12-31 12:00 UTC

void write_time(uint32_t at, char *out, size_t size) {
  const time_t t = at;
  strftime(out, size, "%Y-%m-%d %H:%M", gmtime(&t));
}

bool has(const std::string &text, const std::string &part) { return text.find(part) != std::string::npos; }

DeviceStatus status() {
  DeviceStatus s{};
  s.device = "Sonos Panel";
  s.version = "1.4.0";
  return s;
}

std::string text(const RestartLog &log, const DeviceStatus &now = status()) {
  std::string out;
  log.write(out, now, write_time);
  return out;
}

// What flash gives back at the next start.
RestartLog next(RestartLog &log) {
  const RestartRecord stored = log.seal();
  RestartLog out;
  out.load(stored);
  return out;
}

Crash crash() {
  Crash c{};
  c.pc = 0x42012344;
  c.kind = 1;
  c.core = 1;
  c.has_cause = c.has_address = 1;
  c.cause = 7;
  c.address = 0x10;
  c.count = 2;
  c.frames[0] = 0x42012344;
  c.frames[1] = 0x4200ABCD;
  c.other_count = 1;
  c.other[0] = 0x40380000;
  return c;
}

// A device that ran version 1.3.0 for 100 s and then started with this code.
RestartLog after(uint8_t code, const Crash *kept = nullptr, const char *version = "1.3.0") {
  RestartLog log;
  log.start(1, "1.3.0", nullptr, nullptr);
  log.run(100, 0);
  RestartLog out = next(log);
  out.start(code, version, kept, nullptr);
  return out;
}

TEST(empty) {
  RestartLog log;
  CHECK(log.count() == 0 && log.starts() == 0);
  CHECK(has(text(log), "Last restarts (0 in total)\n") && !has(text(log), "Last crash"));
  CHECK(!log.run(5, NOON));
  // The first start of a device: nothing is known about the time before.
  log.start(1, "1.4.0", nullptr, nullptr);
  CHECK(log.count() == 1 && log.starts() == 1 && log.restart(0).reason == Reason::POWER);
  CHECK(has(text(log), "\nTime not known: Power on, or the reset button\n"));
}

TEST(each_reason) {
  const struct {
    uint8_t code;
    Reason reason;
    const char *text;
  } all[] = {
      {0, Reason::UNKNOWN, "Unknown (code 0)"},
      {1, Reason::POWER, "Power on, or the reset button"},
      {2, Reason::POWER, "Power on, or the reset button"},
      {3, Reason::SOFTWARE, "Restart by the firmware"},
      {4, Reason::CRASH, "Crash"},
      {5, Reason::WATCHDOG, "Watchdog: the firmware hung (code 5)"},
      {6, Reason::WATCHDOG, "Watchdog: the firmware hung (code 6)"},
      {7, Reason::WATCHDOG, "Watchdog: the firmware hung (code 7)"},
      {8, Reason::UNKNOWN, "Unknown (code 8)"},
      {9, Reason::LOW_VOLTAGE, "Low voltage: check the power supply and its cable"},
      {10, Reason::UNKNOWN, "Unknown (code 10)"},
      {11, Reason::USB, "Restart over USB"},
      {12, Reason::USB, "Restart over USB"},
      {13, Reason::UNKNOWN, "Unknown (code 13)"},
      {14, Reason::LOW_VOLTAGE, "Low voltage: check the power supply and its cable"},
      {15, Reason::CRASH, "Crash"},
      {200, Reason::UNKNOWN, "Unknown (code 200)"},
  };
  for (const auto &a : all) {
    const RestartLog log = after(a.code);
    CHECK(log.restart(0).reason == a.reason && log.restart(0).code == a.code);
    CHECK(has(text(log), std::string("\nTime not known: ") + a.text + ". Version 1.3.0 had run for at least 1 min\n"));
  }
}

TEST(planned_restarts) {
  for (Reason reason : {Reason::UPDATE, Reason::USER, Reason::SOFTWARE}) {
    RestartLog log;
    log.start(1, "1.3.0", nullptr, nullptr);
    log.stop(reason, 7260);
    log = next(log);
    RestartLog same = log;
    log.start(3, "1.3.0", nullptr, nullptr);
    CHECK(log.restart(0).reason == reason && log.restart(0).ran_s == 7260 && log.restart(0).exact);
    CHECK(has(text(log), std::string(reason_text(reason)) + ". Version 1.3.0 had run for 2 h 1 min\n"));
    // The chip can call it a watchdog, but not when it kept a crash.
    RestartLog really = same;
    same.start(7, "1.3.0", nullptr, nullptr);
    CHECK(same.restart(0).reason == reason);
    const Crash c = crash();
    really.start(7, "1.3.0", &c, nullptr);
    CHECK(really.restart(0).reason == Reason::WATCHDOG);
    // The plan is for one restart.
    log = next(log);
    log.start(3, "1.3.0", nullptr, nullptr);
    CHECK(log.restart(0).reason == Reason::SOFTWARE && !log.restart(0).exact);
  }
  // The power went, or it crashed, before the planned restart.
  for (uint8_t code : {1, 4}) {
    RestartLog log;
    log.start(1, "1.3.0", nullptr, nullptr);
    log.stop(Reason::UPDATE, 50);
    log = next(log);
    log.start(code, "1.3.0", nullptr, nullptr);
    CHECK(log.restart(0).reason == (code == 1 ? Reason::POWER : Reason::CRASH));
  }
}

// Another version is an update, also when nobody said so.
TEST(another_version) {
  const RestartLog log = after(3, nullptr, "1.4.0");
  CHECK(log.restart(0).reason == Reason::UPDATE && std::string(log.restart(0).version) == "1.3.0");
  CHECK(after(3, nullptr, "1.3.0").restart(0).reason == Reason::SOFTWARE);
  CHECK(after(1, nullptr, "1.4.0").restart(0).reason == Reason::POWER);
  // A first start with this list: the version before is not known.
  RestartLog first;
  first.start(3, "1.4.0", nullptr, nullptr);
  CHECK(first.restart(0).reason == Reason::SOFTWARE);
  // A name that is too long is the same version at each start.
  const std::string long_name(60, 'v');
  RestartLog cut;
  cut.start(1, long_name.c_str(), nullptr, nullptr);
  cut = next(cut);
  cut.start(3, long_name.c_str(), nullptr, nullptr);
  CHECK(cut.restart(0).reason == Reason::SOFTWARE && std::string(cut.restart(0).version) == long_name.substr(0, 20));
}

TEST(eleven_restarts) {
  RestartLog log;
  for (int i = 0; i < 11; i++) {
    const uint8_t code = i == 0 ? 9 : i == 10 ? 11 : 1;
    log.start(code, ("1.0." + std::to_string(i)).c_str(), nullptr, nullptr);
    log.run(i, 0);
    CHECK(log.count() == std::min<size_t>(i + 1, 10));
    log = next(log);
  }
  CHECK(log.count() == 10 && log.starts() == 11);
  // The newest first; the one with low voltage is gone.
  CHECK(log.restart(0).reason == Reason::USB && std::string(log.restart(0).version) == "1.0.9");
  CHECK(log.restart(0).ran_s == 9 && std::string(log.restart(9).version) == "1.0.0");
  const std::string all = text(log);
  CHECK(has(all, "Last restarts (11 in total)\n") && !has(all, "Low voltage"));
  CHECK(all.find("1.0.9") < all.find("1.0.8") && all.find("1.0.1 ") < all.find("1.0.0"));
}

TEST(damaged_record) {
  RestartLog log = after(4);
  const RestartRecord good = log.seal();
  RestartLog out;
  out.load(good);
  CHECK(out.count() == 2 && out.starts() == 2);
  // Each byte counts.
  size_t taken = 0;
  for (size_t i = 0; i < sizeof good; i++) {
    RestartRecord bad = good;
    reinterpret_cast<uint8_t *>(&bad)[i] ^= 0x10;
    out.load(good);
    out.load(bad);
    taken += out.count() != 0 || out.starts() != 0;
  }
  CHECK(taken == 0);
  // And it goes on with an empty list.
  out.start(1, "1.4.0", nullptr, nullptr);
  CHECK(out.count() == 1 && out.starts() == 1);
  out.load(RestartRecord{});
  CHECK(out.count() == 0);
}

// What the check cannot see: a record that is whole, from other firmware.
uint32_t check_of(RestartRecord r) {
  r.check = 0;
  uint32_t hash = 2166136261u;
  for (size_t i = 0; i < sizeof r; i++)
    hash = (hash ^ reinterpret_cast<const uint8_t *>(&r)[i]) * 16777619u;
  return hash;
}

TEST(other_format) {
  RestartLog log = after(4);
  const RestartRecord good = log.seal();
  CHECK(check_of(good) == good.check);
  const auto count_of = [&good](void (*change)(RestartRecord &)) {
    RestartRecord r = good;
    change(r);
    r.check = check_of(r);
    RestartLog out;
    out.load(r);
    return out.count();
  };
  CHECK(count_of([](RestartRecord &) {}) == 2);
  CHECK(count_of([](RestartRecord &r) { r.format = 2; }) == 0);
  CHECK(count_of([](RestartRecord &r) { r.magic = 1; }) == 0);
  CHECK(count_of([](RestartRecord &r) { r.count = 11; }) == 0);
  CHECK(count_of([](RestartRecord &r) { r.crash.count = 17; }) == 0);
  CHECK(count_of([](RestartRecord &r) { r.crash.other_count = 17; }) == 0);
  // A text with no end stays in its place.
  RestartRecord r = good;
  memset(r.version, 'v', sizeof r.version);
  memset(r.restarts[1].version, 'w', sizeof r.restarts[1].version);
  memset(r.crash.restart.version, 'x', sizeof r.crash.restart.version);
  r.check = check_of(r);
  RestartLog out;
  out.load(r);
  CHECK(has(text(out), " " + std::string(20, 'w') + " had") && has(text(out), " " + std::string(20, 'x') + " had"));
  out.start(1, "1", nullptr, nullptr);
  CHECK(std::string(out.restart(0).version) == std::string(20, 'v'));
}

TEST(last_crash) {
  Crash c = crash();
  RestartLog log = after(4, &c);
  log.run(10, NOON);
  CHECK(has(text(log), "\nLast crash\n2026-12-31 11:59: Crash. Version 1.3.0 had run for at least 1 min\n"
                       "Exception on core 1, cause 7, memory address 0x00000010\n"
                       "Program address: 0x42012344\n"
                       "Backtrace: 0x42012344 0x4200abcd\n"
                       "Other core: 0x40380000\n"));
  CHECK(!has(text(log), "another build"));
  // It stays after other restarts, also when it left the list.
  for (int i = 0; i < 12; i++) {
    log = next(log);
    log.start(1, "1.4.0", nullptr, nullptr);
  }
  CHECK(has(text(log), "\nLast crash\n2026-12-31 11:59: Crash. Version 1.3.0") && has(text(log), "0x4200abcd"));
  // A newer one takes its place, also when the chip kept nothing of it.
  log = next(log);
  log.start(5, "1.4.0", nullptr, nullptr);
  CHECK(has(text(log), "\nLast crash\nTime not known: Watchdog: the firmware hung (code 5). Version 1.4.0"));
  CHECK(has(text(log), "The chip kept no address of it\n") && !has(text(log), "0x"));
}

TEST(crash_kinds) {
  const char *const names[] = {"Crash on core 0\n",         "Exception on core 0\n",          "Abort on core 0\n",
                               "Task watchdog on core 0\n", "Interrupt watchdog on core 0\n", "Crash on core 0\n"};
  for (uint8_t kind = 0; kind < 6; kind++) {
    Crash c{};
    c.kind = kind;
    c.other_build = 1;
    const std::string all = text(after(4, &c));
    CHECK(has(all, std::string("\n") + names[kind]));
    CHECK(has(all, "another build") && !has(all, "Backtrace") && !has(all, "Other core"));
  }
}

// The chip still has a crash, but the last restart was none: the crash was in a
// start that ended before it could save it. Safe mode then restarts the device.
TEST(crash_of_an_earlier_start) {
  Crash c = crash();
  for (uint8_t code : {1, 3, 9, 11}) {
    RestartLog log = after(code, &c);
    CHECK(log.restart(0).reason != Reason::CRASH);
    log.run(10, NOON);  // the time of this start is not that of the crash
    CHECK(has(text(log), "\nLast crash\nTime not known: Crash. Version 1.3.0 had run for a time that is not known\n"
                         "Exception on core 1, cause 7"));
    CHECK(has(text(log), "Program address: 0x42012344\n"));
  }
  // Of another build: the version is not known.
  c.other_build = 1;
  const std::string all = text(after(3, &c));
  CHECK(has(all, "\nLast crash\nTime not known: Crash\n") && has(all, "another build"));
}

// Flash took the crash, but the chip could not forget it: what is known stays.
TEST(crash_that_is_saved_already) {
  Crash c = crash();
  RestartLog log = after(4, &c);
  log.run(10, NOON);
  log = next(log);
  RestartLog other = log;
  log.start(3, "1.3.0", &c, nullptr);
  CHECK(has(text(log), "\nLast crash\n2026-12-31 11:59: Crash. Version 1.3.0 had run for at least 1 min\n"));
  // A new one takes its place.
  c.frames[1]++;
  other.start(3, "1.3.0", &c, nullptr);
  CHECK(has(text(other), "\nLast crash\nTime not known: Crash. ") && has(text(other), "0x4200abce"));
}

TEST(run_time_in_ram) {
  RunTime ram{};
  uint32_t s = 42;
  CHECK(!ram.get(0, s) && s == 42);
  ram.set(3, 95);
  CHECK(ram.get(3, s) && s == 95);
  CHECK(!ram.get(2, s) && !ram.get(4, s));
  for (size_t i = 0; i < sizeof ram; i++) {
    RunTime bad = ram;
    reinterpret_cast<uint8_t *>(&bad)[i] ^= 1;
    CHECK(!bad.get(3, s));
  }

  RestartLog log;
  log.start(1, "1.3.0", nullptr, nullptr);
  log.run(3600, 0);
  ram.set(log.starts(), 5000);
  RestartLog other = next(log);
  log = next(log);
  log.start(4, "1.3.0", nullptr, &ram);
  CHECK(log.restart(0).ran_s == 5000 && log.restart(0).exact);
  // Of another run: the time in flash.
  ram.set(7, 5000);
  other.start(4, "1.3.0", nullptr, &ram);
  CHECK(other.restart(0).ran_s == 3600 && !other.restart(0).exact);
}

// The writes to flash in a run of `hours`, with the clock right after `clock_s`.
int writes(RestartLog &log, uint32_t hours, uint32_t clock_s) {
  int n = 0;
  uint32_t last = 0;
  for (uint32_t s = 1; s <= hours * 3600; s++) {
    if (!log.run(s, s >= clock_s ? NOON + s : 0))
      continue;
    CHECK(n == 0 || s - last >= 3600);
    last = s;
    n++;
  }
  return n;
}

TEST(one_write_each_hour) {
  RestartLog log;
  log.start(1, "1.4.0", nullptr, nullptr);
  CHECK(writes(log, 48, 20) == 48);  // at 20 s, and then each hour
  CHECK(log.restart(0).at == NOON);
  log = next(log);
  CHECK(log.restart(0).at == NOON);
  log.start(1, "1.4.0", nullptr, nullptr);
  CHECK(log.restart(0).ran_s == 48 * 3600);
  CHECK(writes(log, 48, UINT32_MAX) == 48);
  CHECK(log.restart(0).at == 0);
  // The clock is right only after the first write: no more writes for it.
  log.start(1, "1.4.0", nullptr, nullptr);
  CHECK(writes(log, 3, 3700) == 3 && log.restart(0).at == NOON);
}

TEST(run_times) {
  const struct {
    uint32_t s;
    const char *text;
  } all[] = {{0, "0 s"},          {59, "59 s"},       {60, "1 min"},         {3599, "59 min"},
             {3600, "1 h 0 min"}, {86399, "23 h 59 min"}, {86400, "1 d 0 h"}, {86400 * 9 + 7200, "9 d 2 h"}};
  for (const auto &a : all) {
    DeviceStatus now = status();
    now.up_s = a.s;
    CHECK(has(text(RestartLog(), now), std::string("\nRunning for: ") + a.text + "\n"));
  }
  RestartLog log;
  log.start(1, "1.3.0", nullptr, nullptr);
  log = next(log);
  log.start(1, "1.3.0", nullptr, nullptr);
  CHECK(has(text(log), "Version 1.3.0 had run for a time that is not known\n"));
}

TEST(status_now) {
  DeviceStatus now = status();
  now.clock = NOON;
  now.free_ram = 180000;
  now.lowest_ram = 150000;
  now.largest_block = 90000;
  now.has_psram = true;
  now.free_psram = 28000000;
  now.wifi = true;
  now.rssi = -61;
  now.rooms = 8;
  now.subscriptions = 31;
  CHECK(text(RestartLog(), now) == "Sonos Panel, version 1.4.0\n"
                                   "Clock: 2026-12-31 12:00\n"
                                   "Running for: 0 s\n"
                                   "Free RAM: 180000 bytes, lowest 150000, largest block 90000\n"
                                   "Free PSRAM: 28000000 bytes\n"
                                   "WiFi signal: -61 dBm\n"
                                   "Rooms: 8, subscriptions: 31\n"
                                   "\nLast restarts (0 in total)\n");
  const std::string dial = text(RestartLog());
  CHECK(has(dial, "Clock: not set\n") && has(dial, "WiFi: not connected\n") && !has(dial, "PSRAM") && !has(dial, "dBm"));
}

// The device asks for this much RAM once, before it makes the text.
TEST(longest_text) {
  const std::string name(40, 'v');
  Crash c = crash();
  c.kind = 4;
  c.cause = c.address = UINT32_MAX;
  c.count = c.other_count = Crash::FRAMES;
  c.other_build = 1;
  RestartLog log;
  for (int i = 0; i < 12; i++) {
    log.start(9, name.c_str(), nullptr, nullptr);
    log.run(UINT32_MAX - 1, UINT32_MAX);
    log = next(log);
  }
  log.start(6, name.c_str(), &c, nullptr);
  log.run(1, NOON);
  DeviceStatus now = status();
  now.version = name.c_str();
  now.up_s = UINT32_MAX;
  now.clock = NOON;
  now.free_ram = now.lowest_ram = now.largest_block = now.free_psram = UINT32_MAX;
  now.has_psram = now.wifi = true;
  now.rssi = -100;
  now.rooms = now.subscriptions = 9999;
  const std::string all = text(log, now);
  printf("the longest text: %zu bytes\n", all.size());
  CHECK(all.size() > 1500 && all.size() <= RestartLog::MAX_TEXT);
}

}  // namespace
