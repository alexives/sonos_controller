// The Dial's alarm screen.
#include "speakers.h"

using namespace dial;

namespace {

// An alarm of 7:00 in this room starts on the Dial's group.
bool ring_alarm(const std::string &room = K) {
  if (!t->quiet())
    return false;
  t->net.set_alarms(HOUSE, {{"5", "07:00:00", room}});
  if (!t->quiet())
    return false;
  t->net.start_alarm(K, "5");
  return see("Snooze");
}

UI_TEST(alarm) {
  CHECK(home());
  CHECK(ring_alarm());
  CHECK(see("7:00"));
  CHECK(see("Kitchen alarm") && t->shown("Stop") == 1 && t->shown("First") == 0);
  // run.py compares it with dial/alarm.png.
  t->picture("alarm");
  // The ring and swipes do nothing.
  t->turn(3);
  swipe_up();
  swipe_left();
  settle();
  CHECK(t->shown("Snooze") == 1 && t->shown("Favorites") == 0);
  CHECK(t->net.get(K).volume == 20 && t->net.get(K).count("SetVolume") == 0 && t->net.get(K).count("Next") == 0);
  // And no list opened under the alarm.
  t->net.end_alarm(K);
  CHECK(gone("Snooze"));
  CHECK(t->shown("Favorites") == 0);
}

UI_TEST(alarm_press_snoozes) {
  CHECK(home());
  CHECK(ring_alarm());
  t->press();
  CHECK(gone("Snooze"));
  CHECK(see("Kitchen + 1"));
  CHECK(t->net.get(K).count("SnoozeAlarm") == 1 && t->net.get(K).snooze_duration == "00:09:00");
}

UI_TEST(alarm_taps) {
  CHECK(home());
  CHECK(ring_alarm());
  // Beside the buttons: nothing.
  t->tap(120, 50);
  t->tap(15, 137);
  t->tap(30, 195);
  settle();
  CHECK(t->net.get(K).count("SnoozeAlarm") == 0 && t->net.get(K).count("Stop") == 0);
  t->tap(120, 137);
  CHECK(gone("Snooze"));
  CHECK(t->net.get(K).count("SnoozeAlarm") == 1 && t->net.get(K).count("Stop") == 0);
}

UI_TEST(alarm_stop) {
  CHECK(home());
  CHECK(ring_alarm(B));
  CHECK(see("Bath alarm"));
  t->tap(120, 193);
  CHECK(gone("Snooze"));
  CHECK(t->until([] { return !t->net.get(K).alarm; }));
  CHECK(t->net.get(K).count("Stop") == 1 && t->net.get(K).count("SnoozeAlarm") == 0);
  CHECK(see("First"));
}

// An alarm that is in no list has no time of its own: the clock shows.
UI_TEST(alarm_without_a_time) {
  CHECK(home());
  CHECK(t->quiet());
  t->net.start_alarm(K, "9");
  CHECK(see("9:41"));
  CHECK(see("Kitchen alarm") && t->shown("Snooze") == 1);
}

UI_TEST(alarm_over_favorites) {
  CHECK(home());
  swipe_up();
  CHECK(see("Favorites"));
  CHECK(ring_alarm());
  CHECK(t->shown("Favorites") == 0);
  t->net.end_alarm(K);
  CHECK(gone("Snooze"));
  CHECK(see("Favorites"));
}

}  // namespace
