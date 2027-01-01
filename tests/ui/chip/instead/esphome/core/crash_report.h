// What the chip kept of a crash before this start: a test sets it. As in
// ESPHome, it stays until crash_report_clear(), also over a restart.
#pragma once
#include <array>
#include <cstdint>

namespace esphome {

constexpr uint8_t CRASH_REPORT_MAX_BACKTRACE = 16, CRASH_REPORT_MAX_CORES = 2;

enum CrashReportFlag : uint8_t {
  CRASH_REPORT_FLAG_NONE = 0,
  CRASH_REPORT_FLAG_PRESENT = 1 << 0,
  CRASH_REPORT_FLAG_BUILD_MATCHES = 1 << 1,
  CRASH_REPORT_FLAG_CAUSE = 1 << 2,
  CRASH_REPORT_FLAG_FAULT_ADDRESS = 1 << 3,
};

enum class CrashReason : uint8_t {
  CRASH_REASON_UNKNOWN = 0,
  CRASH_REASON_EXCEPTION = 1,
  CRASH_REASON_ABORT = 2,
  CRASH_REASON_TASK_WATCHDOG = 3,
  CRASH_REASON_INTERRUPT_WATCHDOG = 4,
};

struct CrashCoreBacktrace {
  uint8_t core{0}, count{0};
  std::array<uint32_t, CRASH_REPORT_MAX_BACKTRACE> addresses{};
};

struct CrashReport {
  uint8_t flags{CRASH_REPORT_FLAG_NONE};
  CrashReason reason{CrashReason::CRASH_REASON_UNKNOWN};
  uint8_t crashed_core{0}, core_count{0};
  uint32_t pc{0}, cause{0}, fault_address{0}, build_time{0};
  std::array<CrashCoreBacktrace, CRASH_REPORT_MAX_CORES> cores{};
};

inline CrashReport test_crash;

inline bool crash_report_get(CrashReport &out) {
  if ((test_crash.flags & CRASH_REPORT_FLAG_PRESENT) == 0)
    return false;
  out = test_crash;
  return true;
}
inline void crash_report_clear() { test_crash = {}; }

}  // namespace esphome
