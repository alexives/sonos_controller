// The last restarts of the device and its last crash, for the settings page:
// what is kept in flash, and the text that the page shows. No calls of the
// chip here: see diagnostics.cpp for those.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace esphome::panel_settings {

// Kept in flash: a new one goes at the end.
enum class RestartReason : uint8_t {
  UNKNOWN,
  POWER,
  UPDATE,
  USER,
  SOFTWARE,  // the firmware restarted itself and did not say why
  CRASH,
  WATCHDOG,
  LOW_VOLTAGE,
  USB,
};
const char *reason_text(RestartReason reason);

struct Restart {
  uint32_t at;     // when the device started again (Unix time), 0 = not known
  uint32_t ran_s;  // how long it had run before
  RestartReason reason;
  uint8_t code;       // what the chip said: esp_reset_reason()
  uint8_t exact;      // ran_s is right; otherwise it ran for that long or longer
  char version[21];   // that ran before, empty = not known
};

// Where in the source an address is, with the .elf file of that version (each
// release has it; a build of your own makes firmware.elf) and
// the addr2line of the chip (riscv32-esp-elf- on the Panel, xtensa-esp32s3-elf-
// on the Dial):
//   addr2line -pfiaC -e firmware.elf 0x40013dee 0x4001a1f8
struct Crash {
  static constexpr size_t FRAMES = 16;
  Restart restart;
  uint32_t pc, cause, address;
  uint8_t known;  // the chip kept the rest of this
  uint8_t kind;   // esphome::CrashReason
  uint8_t core;
  uint8_t has_cause, has_address;
  uint8_t other_build;  // of another build than the one that started after it
  uint8_t count, other_count;
  uint32_t frames[FRAMES];
  uint32_t other[FRAMES];  // what the other core did then
};

// What flash holds. Fixed size: ESPHome preferences store one blob per key.
struct RestartRecord {
  static constexpr size_t MAX = 10;
  uint32_t magic;
  uint32_t format;
  uint32_t check;   // of all the other bytes
  uint32_t starts;  // counts them
  uint32_t ran_s;   // this run until the last write
  RestartReason planned;  // the firmware restarts now, for this reason
  uint8_t count;
  char version[22];  // that runs now
  Restart restarts[MAX];  // the newest first
  Crash crash;            // the last one
};
// No padding: its bytes would be part of the check.
static_assert(sizeof(Restart) == 32 && sizeof(Crash) == 180 && sizeof(RestartRecord) == 44 + 320 + 180);

// How long this run is, in RAM that keeps its data when the chip restarts
// with no loss of power. After a loss it has anything in it.
struct RunTime {
  uint32_t magic, starts, ran_s, check;
  void set(uint32_t starts, uint32_t ran_s);
  // False when it is not of the run with this number.
  bool get(uint32_t starts, uint32_t &ran_s) const;
};

// What the text says of the moment.
struct DeviceStatus {
  const char *device;  // "Sonos Panel"
  const char *version;
  uint32_t up_s, clock;  // clock: Unix time, 0 = not right yet
  size_t free_ram, lowest_ram, largest_block;
  bool has_psram;
  size_t free_psram;
  bool wifi;
  int rssi;
  size_t rooms, subscriptions;
};

class RestartLog {
 public:
  // The page's text is never longer.
  static constexpr size_t MAX_TEXT = 2560;
  // The run time goes to flash once in this time.
  static constexpr uint32_t WRITE_EVERY_S = 3600;
  // Writes the date and time in `out`.
  using WriteTime = void (*)(uint32_t at, char *out, size_t size);

  // Empty when the record is damaged or of another format.
  void load(const RestartRecord &record);
  // The record for flash.
  const RestartRecord &seal();

  // This start. `code`: esp_reset_reason(). `crash`: what the chip kept of a
  // crash that is not in the record yet, or null. It can be from a start before
  // the last one, which ended too early to save it. `ran`: the run time that the RAM kept, or null.
  void start(uint8_t code, const char *version, const Crash *crash, const RunTime *ran);
  // Call it about each second. True: write the record to flash now.
  bool run(uint32_t up_s, uint32_t clock);
  // The firmware restarts itself.
  void stop(RestartReason reason, uint32_t up_s);

  uint32_t starts() const { return this->record_.starts; }
  // The newest one, 0, is why the device started now.
  size_t count() const { return this->record_.count; }
  const Restart &restart(size_t i) const { return this->record_.restarts[i]; }
  const Crash &crash() const { return this->record_.crash; }

  // For people, in plain text and with nothing private in it: it is made to be
  // sent to somebody else.
  void write(std::string &out, const DeviceStatus &now, WriteTime write_time) const;

 protected:
  RestartRecord record_{};
  bool written_{false};  // in this run
  uint32_t written_at_s_{0};
};

}  // namespace esphome::panel_settings
