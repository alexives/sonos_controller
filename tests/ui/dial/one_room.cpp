// The Dial's room in another group or another system, and a room that is gone.
#include <atomic>

#include "speakers.h"

#include "esphome/components/sonos/clock.h"

using namespace dial;

namespace {

std::atomic<int64_t> skipped{0};
int64_t moved_clock() {
  using namespace std::chrono;
  // real time: the clock of the controller runs, and the test can move it forward
  return duration_cast<milliseconds>(steady_clock::now().time_since_epoch()).count() + skipped;
}

int sent(const std::string &action) { return t->net.get(K).count(action) + t->net.get(B).count(action); }

// The kitchen goes into the group of the bath, which plays "Other" and does not say so yet.
bool joins_a_slow_group() {
  t->net.leave(B);
  if (!gone("Kitchen + 1") || !t->quiet())
    return false;
  t->net.with(B, [](fake::Speaker &s) {
    s.uri = "x-rincon-queue:" + B + "#0";
    s.queue = {{"Other", "Zoe", "EP", "x-sonos-http:9"}};
    s.state = "PLAYING";
    s.refuse_subscribe = true;  // no event tells it either
    s.fault = fake::Fault::HANG;
    s.fault_action = "GetTransportInfo";
  });
  t->on_main([] { t->sonos()->controller().join(K, B); });
  return see("All 2 rooms");
}

void answers_again() {
  t->net.with(B, [](fake::Speaker &s) {
    s.refuse_subscribe = false;
    s.fault = fake::Fault::NONE;
  });
}

UI_TEST(group_change_before_the_read) {
  CHECK(home());
  change([](auto &v) { v.ring_group = true; });
  CHECK(joins_a_slow_group());
  // The old song stays, but nothing goes to a group that is not read.
  CHECK(t->shown("First") == 1 && t->shown("Ann") == 1);
  CHECK(arc().color == TRACK && !arc().drawn);
  t->turn(3);
  t->press();
  swipe_left();
  settle();
  CHECK(t->shown_part("fixed") == 0 && t->shown_part("Cannot") == 0 && t->shown("Favorites") == 0);
  CHECK(sent("SetGroupVolume") + sent("SnapshotGroupVolume") + sent("SetVolume") == 0);
  CHECK(sent("Pause") + sent("Play") + sent("Stop") + sent("Next") == 0);
  CHECK(t->shown("First") == 1);
  answers_again();
  CHECK(see("Other"));
  CHECK(see("Zoe"));
  CHECK(ring(30, MINT));
  t->turn(1);
  CHECK(t->until([] { return sent("SetGroupVolume") >= 1; }));
}

UI_TEST(group_change_that_is_never_read) {
  CHECK(home());
  change([](auto &v) { v.ring_group = true; });
  CHECK(joins_a_slow_group());
  CHECK(t->shown("First") == 1);
  t->advance(5000);
  CHECK(see("Nothing playing"));
  CHECK(t->shown("First") == 0);
}

// The room says that it follows another one before the list of the groups does.
UI_TEST(group_change_told_by_the_room) {
  CHECK(home());
  CHECK(t->quiet());
  t->net.with(K, [](fake::Speaker &s) { s.uri = "x-rincon:" + B; });
  t->net.play_track(K, 0);
  CHECK(t->quiet());
  t->press();
  settle();
  CHECK(t->shown("First") == 1 && t->shown("Ann") == 1 && t->shown("Favorites") == 0);
  CHECK(sent("Pause") + sent("Play") + sent("Stop") == 0);
  // The group did not change after all: the buttons work again.
  t->advance(5000);
  settle();
  t->press();
  CHECK(t->until([] { return sent("Pause") + sent("Stop") + sent("Play") == 1; }));
}

// The number of the ring was for the old group.
UI_TEST(group_change_after_a_turn) {
  CHECK(home());
  CHECK(t->quiet());
  change([](auto &v) { v.ring_group = true; });
  CHECK(ring(30, MINT));
  t->net.with(K, [](fake::Speaker &s) {
    s.fault = fake::Fault::HANG;
    s.fault_action = "SetGroupVolume";
  });
  t->turn(5);
  CHECK(ring(40, MINT));
  t->net.leave(B);
  CHECK(ring(20, YELLOW));
}

UI_TEST(room_not_found) {
  sonos_core::clock_for_test = moved_clock;
  CHECK(home());
  CHECK(t->quiet());
  change([](auto &v) { v.default_room = "RINCON_Z"; });
  CHECK(see("Looking for speakers"));
  skipped += 20000;
  settle();
  CHECK(t->shown("Looking for speakers") == 1);
  CHECK(t->until([] {
    skipped += 1000;
    return t->shown("Room not found") == 1;
  }));
  CHECK(t->shown("Swipe up for settings") == 1 && t->shown("Looking for speakers") == 0);
  // run.py compares it with dial/room_not_found.png.
  t->picture("room_not_found");
  t->turn(1);
  t->press();
  settle();
  CHECK(t->shown("Room not found") == 1 && sent("Pause") + sent("SetVolume") == 0);
  swipe_up();
  CHECK(see("Settings"));
  t->press();
  CHECK(see("Scan for settings"));
  change([](auto &v) { v.default_room = K; });
  t->press();
  CHECK(see("Kitchen + 1"));
}

// add_speakers() has a second system.
UI_TEST(room_of_the_other_system) {
  CHECK(home());
  t->turn(1);
  CHECK(t->until([] { return t->net.get(K).volume == 22; }));
  change([](auto &v) { v.default_room = "RINCON_O"; });
  CHECK(t->until([] { return t->shown("Far") == 1 && t->shown("Cleo") == 1 && t->shown("8") == 1; }));
  CHECK(t->shown("First") == 0 && t->shown_part("Kitchen") == 0);
  t->turn(1);
  CHECK(t->until([] { return t->net.get("RINCON_O").volume == 10; }));
  CHECK(t->net.get(K).volume == 22);
  change([](auto &v) { v.default_room = K; });
  CHECK(see("Kitchen + 1"));
  CHECK(see("First"));
}

}  // namespace
