// The Dial's ring: the volume.
#include "speakers.h"

using namespace dial;

namespace {

// The two rooms together: twice the group's volume, give or take the rounding.
bool both(int sum) {
  return t->until([&] { return abs(t->net.get(K).volume + t->net.get(B).volume - sum) <= 1; });
}

// Snapshot and set of the group volume, and the volume of one room.
int sent(const std::string &action) { return t->net.get(K).count(action); }

UI_TEST(ring_number_goes_after_a_moment) {
  CHECK(home());
  CHECK(ring(20, YELLOW));
  t->turn(-1);
  CHECK(t->until([] { return t->shown("18") == 2; }));
  CHECK(ring(18, YELLOW));
  t->advance(300);
  settle();
  CHECK(t->shown("18") == 2);
  t->advance(1300);
  CHECK(t->until([] { return t->shown("18") == 1; }));
  CHECK(t->until([] { return t->net.get(K).volume == 18; }));
}

// The ring's volume shows until the speaker reports one, but not for ever.
UI_TEST(ring_shows_what_the_speaker_has_in_the_end) {
  CHECK(home());
  CHECK(t->quiet());
  t->net.with(K, [](fake::Speaker &s) {
    s.fault = fake::Fault::HANG;
    s.fault_action = "SetVolume";
  });
  t->turn(2);
  CHECK(t->until([] { return t->shown("24") == 2; }));
  // The big number is gone; the small one stays.
  t->advance(1600);
  settle();
  CHECK(t->shown("24") == 1);
  t->advance(1000);
  CHECK(t->until([] { return t->shown("20") == 1 && t->shown("24") == 0; }));
  CHECK(ring(20, YELLOW));
}

UI_TEST(ring_stops_at_the_maximum) {
  CHECK(home());
  change([](auto &v) { v.max_volume = 25; });
  t->turn(5);
  CHECK(t->until([] { return t->shown("25") == 2 && t->net.get(K).volume == 25; }));
  CHECK(t->shown("Maximum volume") == 0);
  CHECK(ring(25, YELLOW));
  t->turn(1);
  CHECK(see("Maximum volume"));
  CHECK(color_of("Maximum volume") == WHITE && t->shown("Ann") == 0);
  settle();
  CHECK(sent("SetVolume") == 1 && t->net.get(K).volume == 25);
  t->advance(2000);
  settle();
  CHECK(t->shown("Maximum volume") == 1);
  t->advance(2100);
  CHECK(see("Ann"));
  CHECK(color_of("Ann") == MUTED);
}

// A volume that the Sonos app set above the maximum stays until the ring turns it down.
UI_TEST(ring_above_the_maximum) {
  CHECK(home());
  change([](auto &v) { v.max_volume = 10; });
  t->turn(1);
  CHECK(see("Maximum volume"));
  CHECK(t->until([] { return t->shown("20") == 2; }));
  settle();
  CHECK(sent("SetVolume") == 0 && t->net.get(K).volume == 20);
  t->turn(-1);
  CHECK(t->until([] { return t->net.get(K).volume == 18; }));
  CHECK(ring(18, YELLOW));
}

UI_TEST(ring_from_end_to_end) {
  CHECK(home());
  t->turn(-30);
  CHECK(t->until([] { return t->shown("0") == 2 && t->net.get(K).volume == 0; }));
  CHECK(ring(0, YELLOW));
  CHECK(!arc().drawn);
  t->turn(-1);
  t->turn(60);
  CHECK(t->until([] { return t->shown("100") == 2 && t->net.get(K).volume == 100; }));
  CHECK(arc().drawn && arc().value == 100);
  // Full is full: no note about a maximum.
  t->turn(1);
  settle();
  CHECK(t->shown("Maximum volume") == 0);
}

UI_TEST(ring_fixed_volume) {
  CHECK(home());
  CHECK(t->quiet());
  t->net.with(K, [](fake::Speaker &s) { s.fixed = true; });
  t->net.set_volume(K, 20);
  CHECK(gone("20"));
  CHECK(ring(0, TRACK));
  CHECK(!arc().drawn);
  t->turn(1);
  CHECK(see("The volume is fixed"));
  settle();
  CHECK(sent("SetVolume") == 0 && t->shown("22") == 0);
}

// The speaker refuses: the screen says so and shows what it has.
UI_TEST(ring_command_fails) {
  CHECK(home());
  CHECK(t->quiet());
  t->net.with(K, [](fake::Speaker &s) {
    s.fault = fake::Fault::UPNP;
    s.fault_action = "SetVolume";
  });
  t->turn(2);
  CHECK(see("That did not work"));
  CHECK(t->until([] { return t->shown("24") == 0; }));
  CHECK(ring(20, YELLOW));
  CHECK(t->net.get(K).volume == 20);
}

UI_TEST(ring_group_from_the_label) {
  CHECK(home());
  CHECK(color_of("Kitchen + 1") == WHITE);
  t->tap(120, 30);
  CHECK(see("All 2 rooms"));
  CHECK(t->shown("Kitchen + 1") == 0);
  // The group's volume is the mean of 20 and 40.
  CHECK(see("30"));
  CHECK(ring(30, MINT));
  CHECK(color_of("30") == MINT);
  t->turn(1);
  t->turn(1);
  CHECK(t->until([] { return t->shown("34") == 2; }));
  CHECK(both(68));
  // The balance of the rooms is taken once, before the first change.
  CHECK(sent("SnapshotGroupVolume") == 1 && sent("SetGroupVolume") >= 1 && sent("SetVolume") == 0);
  // Once the ring's number is gone, the speakers' own shows: they round each
  // room down, so it is one less. The picture is the same every time then.
  t->advance(3000);
  CHECK(t->until([] { return t->shown("33") == 1 && t->shown("34") == 0; }));
  // run.py compares it with dial/group_volume.png.
  t->picture("group_volume");
  // The tap again, and the ring is for the room.
  t->tap(120, 30);
  CHECK(see("Kitchen + 1"));
  const int room = t->net.get(K).volume;
  CHECK(see(std::to_string(room)));
  CHECK(ring(room, YELLOW));
  t->turn(1);
  CHECK(t->until([&] { return t->net.get(K).volume == room + 2; }));
}

// The volume that the ring asked for is the room's: the group starts from its own.
UI_TEST(ring_label_tap_drops_the_asked_volume) {
  CHECK(home());
  CHECK(t->quiet());
  // The speaker reports nothing new, so only the ring's own number can change.
  t->net.with(K, [](fake::Speaker &s) {
    s.fault = fake::Fault::HANG;
    s.fault_action = "SetVolume";
  });
  t->turn(1);
  CHECK(t->until([] { return t->shown("22") == 2; }));
  t->tap(120, 30);
  CHECK(see("All 2 rooms"));
  CHECK(arc().value == 30 && arc().color == MINT);
  t->turn(1);
  CHECK(ring(32, MINT));
}

UI_TEST(ring_group_setting) {
  CHECK(home());
  change([](auto &v) {
    v.ring_group = true;
    v.max_volume = 34;
  });
  CHECK(see("All 2 rooms"));
  CHECK(ring(30, MINT));
  t->turn(5);
  CHECK(t->until([] { return t->shown("34") == 2; }));
  CHECK(both(68));
  t->turn(1);
  CHECK(see("Maximum volume"));
  // The label gives the room, and after 8 s the setting counts again.
  t->tap(120, 30);
  CHECK(see("Kitchen only"));
  CHECK(arc().color == YELLOW);
  t->advance(6000);
  settle();
  CHECK(t->shown("Kitchen only") == 1);
  t->advance(2100);
  CHECK(see("All 2 rooms"));
}

}  // namespace
