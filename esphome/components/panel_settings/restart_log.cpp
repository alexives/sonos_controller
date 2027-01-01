#include "restart_log.h"

#include <algorithm>
#include <cinttypes>
#include <cstdarg>
#include <cstdio>
#include <cstring>

namespace esphome::panel_settings {

static const uint32_t MAGIC = 0x53505231;      // "SPR1"
static const uint32_t RUN_MAGIC = 0x53505254;  // "SPRT"
static const uint32_t FORMAT = 1;

// esp_reset_reason_t of ESP-IDF.
enum : uint8_t {
  RESET_POWER_ON = 1,
  RESET_PIN = 2,
  RESET_SOFTWARE = 3,
  RESET_PANIC = 4,
  RESET_INTERRUPT_WATCHDOG = 5,
  RESET_TASK_WATCHDOG = 6,
  RESET_OTHER_WATCHDOG = 7,
  RESET_BROWNOUT = 9,
  RESET_USB = 11,
  RESET_JTAG = 12,
  RESET_POWER_GLITCH = 14,
  RESET_CPU_LOCKUP = 15,
};

static RestartReason reason_of(uint8_t code) {
  switch (code) {
    case RESET_POWER_ON:
    case RESET_PIN:
      return RestartReason::POWER;
    case RESET_SOFTWARE:
      return RestartReason::SOFTWARE;
    case RESET_PANIC:
    case RESET_CPU_LOCKUP:
      return RestartReason::CRASH;
    case RESET_INTERRUPT_WATCHDOG:
    case RESET_TASK_WATCHDOG:
    case RESET_OTHER_WATCHDOG:
      return RestartReason::WATCHDOG;
    case RESET_BROWNOUT:
    case RESET_POWER_GLITCH:
      return RestartReason::LOW_VOLTAGE;
    case RESET_USB:
    case RESET_JTAG:  // the same USB port
      return RestartReason::USB;
    default:
      return RestartReason::UNKNOWN;
  }
}

const char *reason_text(RestartReason reason) {
  switch (reason) {
    case RestartReason::POWER:
      return "Power on, or the reset button";
    case RestartReason::UPDATE:
      return "Update";
    case RestartReason::USER:
      return "Restart by the user";
    case RestartReason::SOFTWARE:
      return "Restart by the firmware";
    case RestartReason::CRASH:
      return "Crash";
    case RestartReason::WATCHDOG:
      return "Watchdog: the firmware hung";
    case RestartReason::LOW_VOLTAGE:
      return "Low voltage: check the power supply and its cable";
    case RestartReason::USB:
      return "Restart over USB";
    default:
      return "Unknown";
  }
}

static bool has_crash(RestartReason reason) {
  return reason == RestartReason::CRASH || reason == RestartReason::WATCHDOG;
}

static bool same_crash(const Crash &a, const Crash &b) {
  return b.known && a.pc == b.pc && a.kind == b.kind && a.count == b.count &&
         memcmp(a.frames, b.frames, sizeof a.frames) == 0;
}

// FNV-1a of the record, with its own field as 0.
static uint32_t check_of(const RestartRecord &record) {
  const auto *bytes = reinterpret_cast<const uint8_t *>(&record);
  const size_t from = offsetof(RestartRecord, check), to = from + sizeof(record.check);
  uint32_t hash = 2166136261u;
  for (size_t i = 0; i < sizeof(record); i++)
    hash = (hash ^ (i >= from && i < to ? 0 : bytes[i])) * 16777619u;
  return hash;
}

template<size_t N> static void copy_text(char (&to)[N], const char *from) {
  memset(to, 0, N);
  strncpy(to, from, N - 1);
}

// ---------------------------------------------------------------- run time

static uint32_t check_of(uint32_t starts, uint32_t ran_s) { return ~(starts * 2654435761u ^ ran_s); }

void RunTime::set(uint32_t starts, uint32_t ran_s) { *this = {RUN_MAGIC, starts, ran_s, check_of(starts, ran_s)}; }

bool RunTime::get(uint32_t starts, uint32_t &ran_s) const {
  if (this->magic != RUN_MAGIC || this->starts != starts || this->check != check_of(this->starts, this->ran_s))
    return false;
  ran_s = this->ran_s;
  return true;
}

// ---------------------------------------------------------------- record

void RestartLog::load(const RestartRecord &record) {
  this->record_ = {};
  if (record.magic != MAGIC || record.format != FORMAT || record.check != check_of(record) ||
      record.count > RestartRecord::MAX || record.crash.count > Crash::FRAMES ||
      record.crash.other_count > Crash::FRAMES)
    return;
  this->record_ = record;
  this->record_.version[sizeof(record.version) - 1] = 0;
  this->record_.crash.restart.version[sizeof(Restart::version) - 1] = 0;
  for (Restart &r : this->record_.restarts)
    r.version[sizeof(r.version) - 1] = 0;
}

const RestartRecord &RestartLog::seal() {
  this->record_.magic = MAGIC;
  this->record_.format = FORMAT;
  this->record_.check = check_of(this->record_);
  return this->record_;
}

void RestartLog::start(uint8_t code, const char *version, const Crash *crash, const RunTime *ran) {
  RestartRecord &rec = this->record_;
  Restart now{};
  now.code = code;
  now.reason = reason_of(code);
  const bool planned = rec.planned != RestartReason::UNKNOWN;
  // The chip sometimes calls a restart by the firmware a watchdog.
  if (code == RESET_SOFTWARE || (code == RESET_OTHER_WATCHDOG && planned && crash == nullptr)) {
    char next[sizeof(rec.version)];
    copy_text(next, version);
    now.reason = planned ? rec.planned : RestartReason::SOFTWARE;
    if (now.reason == RestartReason::SOFTWARE && rec.version[0] != 0 && strcmp(rec.version, next) != 0)
      now.reason = RestartReason::UPDATE;
  }
  now.ran_s = rec.ran_s;
  now.exact = planned || (ran != nullptr && ran->get(rec.starts, now.ran_s));
  copy_text(now.version, rec.version);

  memmove(rec.restarts + 1, rec.restarts, sizeof(Restart) * (RestartRecord::MAX - 1));
  rec.restarts[0] = now;
  rec.count = std::min<size_t>(rec.count + 1, RestartRecord::MAX);
  if (has_crash(now.reason)) {
    rec.crash = crash != nullptr ? *crash : Crash{};
    rec.crash.known = crash != nullptr;
    rec.crash.restart = now;
  } else if (crash != nullptr && !same_crash(*crash, rec.crash)) {
    // The starts that crashed did not get as far as this, and then something
    // else restarted the device: ESPHome's safe mode does after 5 minutes.
    rec.crash = *crash;
    rec.crash.known = 1;
    rec.crash.restart = {};
    rec.crash.restart.reason = RestartReason::CRASH;
    if (!crash->other_build)
      copy_text(rec.crash.restart.version, version);
  }
  rec.starts++;
  rec.ran_s = 0;
  rec.planned = RestartReason::UNKNOWN;
  copy_text(rec.version, version);
  this->written_ = false;
  this->written_at_s_ = 0;
}

bool RestartLog::run(uint32_t up_s, uint32_t clock) {
  RestartRecord &rec = this->record_;
  rec.ran_s = up_s;
  bool write = up_s - this->written_at_s_ >= WRITE_EVERY_S;
  if (rec.count > 0 && rec.restarts[0].at == 0 && clock > up_s) {
    rec.restarts[0].at = clock - up_s;
    if (has_crash(rec.restarts[0].reason))
      rec.crash.restart.at = clock - up_s;
    // The first write of this run does not wait for the hour: the power can go
    // before that, and the time with it.
    write = write || !this->written_;
  }
  if (write) {
    this->written_ = true;
    this->written_at_s_ = up_s;
  }
  return write;
}

void RestartLog::stop(RestartReason reason, uint32_t up_s) {
  this->record_.planned = reason;
  this->record_.ran_s = up_s;
}

// ---------------------------------------------------------------- text

static __attribute__((format(printf, 2, 3))) void add(std::string &out, const char *format, ...) {
  char buf[96];
  va_list args;
  va_start(args, format);
  vsnprintf(buf, sizeof buf, format, args);
  va_end(args);
  out += buf;
}

static void add_time(std::string &out, uint32_t s) {
  const uint32_t min = s / 60, h = min / 60, d = h / 24;
  if (d > 0)
    add(out, "%" PRIu32 " d %" PRIu32 " h", d, h % 24);
  else if (h > 0)
    add(out, "%" PRIu32 " h %" PRIu32 " min", h, min % 60);
  else if (min > 0)
    add(out, "%" PRIu32 " min", min);
  else
    add(out, "%" PRIu32 " s", s);
}

static void add_restart(std::string &out, const Restart &r, RestartLog::WriteTime write_time) {
  char when[24] = "Time not known";
  if (r.at != 0)
    write_time(r.at, when, sizeof when);
  add(out, "%s: ", when);
  out += reason_text(r.reason);
  if (r.reason == RestartReason::UNKNOWN || r.reason == RestartReason::WATCHDOG)
    add(out, " (code %u)", r.code);
  if (r.version[0] != 0) {
    add(out, ". Version %s had run ", r.version);
    if (r.exact || r.ran_s > 0) {
      out += r.exact ? "for " : "for at least ";
      add_time(out, r.ran_s);
    } else {
      out += "for a time that is not known";
    }
  }
  out += '\n';
}

static void add_frames(std::string &out, const char *name, const uint32_t *frames, size_t count) {
  if (count == 0)
    return;
  out += name;
  for (size_t i = 0; i < count; i++)
    add(out, " 0x%08" PRIx32, frames[i]);
  out += '\n';
}

static void add_crash(std::string &out, const Crash &c, RestartLog::WriteTime write_time) {
  // esphome::CrashReason
  static const char *const KINDS[] = {"Crash", "Exception", "Abort", "Task watchdog", "Interrupt watchdog"};
  out += "\nLast crash\n";
  add_restart(out, c.restart, write_time);
  if (!c.known) {
    out += "The chip kept no address of it\n";
    return;
  }
  add(out, "%s on core %u", KINDS[c.kind < sizeof(KINDS) / sizeof(KINDS[0]) ? c.kind : 0], c.core);
  if (c.has_cause)
    add(out, ", cause %" PRIu32, c.cause);
  if (c.has_address)
    add(out, ", memory address 0x%08" PRIx32, c.address);
  add(out, "\nProgram address: 0x%08" PRIx32 "\n", c.pc);
  add_frames(out, "Backtrace:", c.frames, c.count);
  add_frames(out, "Other core:", c.other, c.other_count);
  if (c.other_build)
    out += "These addresses are of another build than the one that started next\n";
}

void RestartLog::write(std::string &out, const DeviceStatus &now, WriteTime write_time) const {
  add(out, "%s, version %s\n", now.device, now.version);
  char clock[24] = "not set";
  if (now.clock != 0)
    write_time(now.clock, clock, sizeof clock);
  add(out, "Clock: %s\nRunning for: ", clock);
  add_time(out, now.up_s);
  add(out, "\nFree RAM: %zu bytes, lowest %zu, largest block %zu\n", now.free_ram, now.lowest_ram, now.largest_block);
  if (now.has_psram)
    add(out, "Free PSRAM: %zu bytes\n", now.free_psram);
  if (now.wifi)
    add(out, "WiFi signal: %d dBm\n", now.rssi);
  else
    out += "WiFi: not connected\n";
  add(out, "Rooms: %zu, subscriptions: %zu\n", now.rooms, now.subscriptions);
  add(out, "\nLast restarts (%" PRIu32 " in total)\n", this->record_.starts);
  for (size_t i = 0; i < this->record_.count; i++)
    add_restart(out, this->record_.restarts[i], write_time);
  if (has_crash(this->record_.crash.restart.reason))
    add_crash(out, this->record_.crash, write_time);
}

}  // namespace esphome::panel_settings
