// The time zones and the automatic update.
#include "device.h"

#include "esphome/components/update/update_entity.h"
#include "esphome/core/time.h"

using namespace settings;
using esphome::ESPTime;

namespace {

// Seconds that the local time is ahead of UTC.
int ahead(time_t at) {
  const ESPTime local = ESPTime::from_epoch_local(at), utc = ESPTime::from_epoch_utc(at);
  int days = local.day_of_year - utc.day_of_year;
  return days * 86400 + (local.hour - utc.hour) * 3600 + (local.minute - utc.minute) * 60;
}

// Offsets in hours, and the two changes of 2026 (0: the zone has none).
UI_TEST(settings_time_zones) {
  constexpr time_t JANUARY = 1768478400;  // 2026-01-15 12:00 UTC
  const struct {
    const char *name;
    int winter, summer;
    time_t start, end;
  } zones[] = {
      {"America/New_York", -5, -4, 1772953200, 1793512800},
      {"America/Chicago", -6, -5, 1772956800, 1793516400},
      {"America/Denver", -7, -6, 1772960400, 1793520000},
      {"America/Phoenix", -7, -7, 0, 0},
      {"America/Los_Angeles", -8, -7, 1772964000, 1793523600},
      {"America/Anchorage", -9, -8, 1772967600, 1793527200},
      {"Pacific/Honolulu", -10, -10, 0, 0},
      {"Europe/London", 0, 1, 1774746000, 1792890000},
      {"Europe/Berlin", 1, 2, 1774746000, 1792890000},
      {"UTC", 0, 0, 0, 0},
  };
  CHECK(esphome::panel_settings::ZONE_COUNT == std::size(zones));
  Device d;
  d.start();
  for (const auto &z : zones) {
    d.set("tz", z.name);
    CHECK(d.settings.time_zone() == z.name);
    CHECK(ahead(JANUARY) == z.winter * 3600);
    CHECK(ahead(JANUARY + 181 * 86400) == z.summer * 3600);
    if (z.start != 0) {
      CHECK(ahead(z.start - 60) == z.winter * 3600 && ahead(z.start) == z.summer * 3600);
      CHECK(ahead(z.end - 60) == z.summer * 3600 && ahead(z.end) == z.winter * 3600);
    }
    // After a restart the clock has the zone again.
    CHECK(esphome::panel_settings::apply_zone(z.winter == 0 ? "America/Chicago" : "UTC"));
    Device again(KEEP);
    again.start();
    CHECK(again.settings.time_zone() == z.name && ahead(JANUARY) == z.winter * 3600);
  }
  d.set("tz", "Europe/Berlin");
  for (const std::string &bad : {std::string("Europe/Paris"), std::string(), std::string(60, 'z'),
                                 std::string("europe/london")}) {
    d.set("tz", bad);
    CHECK(d.settings.time_zone() == "Europe/Berlin" && ahead(JANUARY) == 3600);
  }
}

struct Updating : Device {
  esphome::update::UpdateEntity update;
  Updating() {
    this->settings.set_update(&this->update);
    this->update.state = esphome::update::UPDATE_STATE_AVAILABLE;
    this->update.update_info.latest_version = "9.9.9";
  }
  // How often an install starts in the next minute.
  int after_a_minute() {
    const int before = this->update.performed;
    t->advance(61000);
    this->loop();
    return this->update.performed - before;
  }
};

constexpr time_t THREE_UTC = 1768446000;  // 2026-01-15 03:00 UTC

UI_TEST(settings_automatic_update) {
  Updating d;
  d.start();
  t->set_time(THREE_UTC);  // the zone of the build is UTC
  CHECK(d.after_a_minute() == 1);
  t->set_time(THREE_UTC + 3599);
  CHECK(d.after_a_minute() == 1);
  // Not again within the minute.
  t->advance(30000);
  d.loop();
  CHECK(d.update.performed == 2);
  t->set_time(THREE_UTC - 1);
  CHECK(d.after_a_minute() == 0);
  t->set_time(THREE_UTC + 3600);
  CHECK(d.after_a_minute() == 0);

  t->set_time(THREE_UTC);
  d.set("auto_update", "0");
  CHECK(d.after_a_minute() == 0);
  d.set("auto_update", "1");
  for (auto state : {esphome::update::UPDATE_STATE_UNKNOWN, esphome::update::UPDATE_STATE_NO_UPDATE,
                     esphome::update::UPDATE_STATE_INSTALLING}) {
    d.update.state = state;
    CHECK(d.after_a_minute() == 0);
  }
  d.update.state = esphome::update::UPDATE_STATE_AVAILABLE;

  // The hour is the one of the home: 03:00 in Berlin is 02:00 UTC.
  d.set("tz", "Europe/Berlin");
  CHECK(d.after_a_minute() == 0);
  t->set_time(THREE_UTC - 3600);
  CHECK(d.after_a_minute() == 1);
  d.set("update_hour", "4");
  CHECK(d.after_a_minute() == 0);
  t->set_time(THREE_UTC);
  CHECK(d.after_a_minute() == 1);

  // No clock yet: 1970 has a 3 o'clock too.
  d.set("tz", "UTC");
  d.set("update_hour", "3");
  t->set_time(3 * 3600);
  CHECK(d.after_a_minute() == 0);
}

// Each try that fails has written the flash of the Dial for nothing.
UI_TEST(settings_automatic_update_of_a_dial) {
  Updating d;
  d.settings.set_dial(true);
  d.start();
  t->set_time(THREE_UTC);
  std::vector<int> at;  // the minutes in which an install starts
  for (int minute = 1; minute <= 45; minute++)
    if (d.after_a_minute() != 0)
      at.push_back(minute);
  CHECK(at == std::vector<int>({1, 21, 41}));
  // The button always works.
  d.set("install", "1");
  CHECK(d.update.performed == 4);
}

UI_TEST(settings_install_from_the_page) {
  Updating d;
  d.start();
  d.set("auto_update", "0");
  d.set("install", "1");
  CHECK(d.update.performed == 1);
  d.update.state = esphome::update::UPDATE_STATE_NO_UPDATE;
  d.set("install", "1");
  CHECK(d.update.performed == 1);

  // What the page shows of it.
  d.update.update_info.release_url = "https://example.com/notes";
  const std::pair<esphome::update::UpdateState, const char *> states[] = {
      {esphome::update::UPDATE_STATE_AVAILABLE, "available"},
      {esphome::update::UPDATE_STATE_INSTALLING, "installing"},
      {esphome::update::UPDATE_STATE_NO_UPDATE, "none"},
      {esphome::update::UPDATE_STATE_UNKNOWN, "unknown"},
  };
  for (const auto &s : states) {
    d.update.state = s.first;
    CHECK(has(d.state(), std::string("\"updates\":true,\"update\":{\"state\":\"") + s.second +
                             "\",\"latest\":\"9.9.9\",\"notes\":\"https://example.com/notes\"},\"auto_update\":false,"
                             "\"update_hour\":3}"));
  }
}

UI_TEST(settings_no_update_check) {
  Device d;
  d.start();
  d.set("install", "1");
  t->advance(61000);
  d.loop();
  CHECK(has(d.state(), "\"updates\":true,\"update\":null,\"auto_update\":true,\"update_hour\":3}"));
}

}  // namespace
