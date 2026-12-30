// The volume of a group and of one room.
#include <cstdlib>

#include "speakers.h"

using namespace panel;

namespace {

// Drags the slider on the row of the label `row` from its knob, at `percent`
// of a track from x0 to x1, to `to` percent.
void drag_slider(Point row, int x0, int x1, int percent, int to) {
  t->drag(x0 + (x1 - x0) * percent / 100, row.y, x0 + (x1 - x0) * to / 100, row.y);
}

int volume(const std::string &uuid) { return t->net.get(uuid).volume; }

bool near(int a, int b) { return abs(a - b) <= 2; }

// Both rooms of the group follow, in proportion (20 and 40 at the start), and
// the number on the screen is the one that the speakers have.
void check_group_at_60() {
  CHECK(t->until([] { return near(volume(K), 40) && near(volume(B), 80); }));
  CHECK(t->until([] { return t->shown(std::to_string((volume(K) + volume(B)) / 2)) >= 1; }));
  // One snapshot for each drag keeps the proportion of the rooms.
  CHECK(t->net.get(K).count("SnapshotGroupVolume") == 1 && t->net.get(K).count("SetGroupVolume") >= 1);
  CHECK(t->net.get(K).count("SetVolume") == 0 && t->net.get(B).count("SetVolume") == 0);
  CHECK(volume(D) == 15 && volume(O) == 10);
}

UI_TEST(volume_of_group_on_home) {
  CHECK(home());
  const auto number = t->find("30");
  CHECK(number.size() == 1);
  if (number.size() != 1)
    return;
  drag_slider(number[0], 60, 410, 30, 60);
  check_group_at_60();
}

UI_TEST(volume_of_group_on_groups) {
  CHECK(home() && tap("Groups") && see("Group volume"));
  const auto row = t->find("Group volume");
  CHECK(row.size() == 1);
  if (row.size() != 1)
    return;
  drag_slider(row[0], 163, 388, 30, 60);
  check_group_at_60();
}

UI_TEST(volume_of_one_room) {
  CHECK(home() && tap("Groups") && see("Remove"));
  const auto number = t->find("40");  // Bath
  CHECK(number.size() == 1);
  if (number.size() != 1)
    return;
  drag_slider(number[0], 48, 388, 40, 70);
  CHECK(t->until([] { return near(volume(B), 70); }));
  CHECK(volume(K) == 20 && t->net.get(K).count("SetGroupVolume") == 0);
  // The group volume is the average, and shows it.
  CHECK(see(std::to_string(volume(B))) && see(std::to_string((20 + volume(B)) / 2)));
}

UI_TEST(volume_follows_the_speakers) {
  CHECK(home());
  // As the buttons on the speaker: an event tells the panel.
  t->net.set_volume(K, 50);
  CHECK(see("45") && gone("30"));
}

}  // namespace
