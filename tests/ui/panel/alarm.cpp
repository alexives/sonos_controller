// The alarm screen, which covers every page while a speaker rings.
#include "speakers.h"

#include "esphome/components/panel_settings/panel_settings.h"

#include "chip.h"

using namespace panel;
using namespace esphome;

namespace {

// Speaker `uuid` rings its 7:00 alarm.
void ring(const std::string &uuid) {
  t->net.set_alarms(HOUSE, {{"7", "07:00:00", uuid}});
  CHECK(t->quiet());
  t->net.start_alarm(uuid, "7");
}

bool overlay() { return see("Snooze") && see("Stop"); }

UI_TEST(alarm_rings) {
  CHECK(panel::home());
  ring(K);
  CHECK(overlay());
  CHECK(see("Alarm") && see("7:00") && see("AM") && see("Kitchen") && see("9 minutes"));
  // What plays.
  CHECK(t->shown("Second") >= 2);
  t->picture("alarm");
  // Nothing below takes a touch: here is the pause button of the home screen.
  const auto at = t->find("Stop");
  CHECK(at.size() == 1);
  t->tap(240, 500);
  settle();
  CHECK(t->net.get(K).count("Pause") == 0 && t->shown("Snooze") == 1);
}

UI_TEST(alarm_stop) {
  CHECK(panel::home());
  ring(K);
  CHECK(overlay() && tap("Stop"));
  CHECK(see("Alarm stopped") && gone("Snooze"));
  CHECK(t->net.get(K).count("Stop") == 1 && t->net.get(K).count("SnoozeAlarm") == 0);
  CHECK(!t->net.get(K).alarm && t->net.get(K).state == "STOPPED");
}

UI_TEST(alarm_snooze) {
  CHECK(panel::home());
  ring(K);
  CHECK(overlay() && tap("Snooze"));
  CHECK(see("Snoozed for 9 minutes") && gone("Snooze"));
  CHECK(t->net.get(K).count("SnoozeAlarm") == 1 && t->net.get(K).snooze_duration == "00:09:00");
  CHECK(t->net.get(K).count("Stop") == 0);
}

// An alarm of another room: the buttons go to that room.
UI_TEST(alarm_of_another_room) {
  CHECK(panel::home());
  ring(O);
  CHECK(overlay() && see("Office"));
  CHECK(tap("Stop"));
  CHECK(gone("Snooze") && see("Kitchen + Bath"));
  CHECK(t->net.get(O).count("Stop") == 1 && t->net.get(K).count("Stop") == 0);
}

UI_TEST(alarm_stopped_elsewhere) {
  CHECK(panel::home());
  ring(K);
  CHECK(overlay());
  t->net.end_alarm(K);
  CHECK(gone("Snooze") && see("Groups"));
  CHECK(t->net.get(K).count("Stop") == 0);
}

// The speaker does not say which alarm it is: the time is the time now.
UI_TEST(alarm_that_is_not_in_the_list) {
  CHECK(panel::home());
  t->net.start_alarm(K, "99");
  CHECK(overlay());
  CHECK(see("9:41") && see("AM") && see("Kitchen + Bath"));
}

UI_TEST(alarm_chime) {
  // The title of the built-in sound is its address.
  t->net.with(O, [](fake::Speaker &s) {
    s.uri = "x-rincon-queue:" + O + "#0";
    s.queue = {{"x-rincon-buzzer:0", "", "", "x-rincon-buzzer:0"}};
  });
  CHECK(panel::home());
  ring(O);
  CHECK(overlay() && see("Sonos chime"));
}

UI_TEST(alarm_in_the_evening) {
  CHECK(panel::home());
  t->net.set_alarms(HOUSE, {{"8", "19:05:00", K}});
  CHECK(t->quiet());
  t->net.start_alarm(K, "8");
  CHECK(overlay() && see("7:05") && see("PM"));
}

// The page under the alarm stays, however long the alarm rings.
UI_TEST(alarm_holds_the_page) {
  CHECK(panel::home() && tap("Favorites") && see("Jazz radio"));
  ring(K);
  CHECK(overlay());
  chip::pass(61000);
  settle();
  CHECK(tap("Stop"));
  CHECK(gone("Snooze"));
  CHECK(t->shown("Jazz radio") == 1);
}

UI_TEST(alarm_lights_the_screen) {
  CHECK(panel::home());
  chip::pass(121000);
  CHECK(t->until([] { return backlight->remote_values.get_brightness() < 0.5f; }));
  ring(K);
  CHECK(overlay());
  CHECK(t->until([] { return backlight->remote_values.get_brightness() == 1.0f; }));
  // And it stays so while the alarm rings.
  chip::pass(121000);
  settle();
  CHECK(backlight->remote_values.get_brightness() == 1.0f);
}

}  // namespace
