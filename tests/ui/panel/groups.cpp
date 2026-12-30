// The Groups page: the list of rooms, and which of them play together.
#include "speakers.h"

using namespace panel;

namespace {

std::string leader(const std::string &uuid) { return t->net.get(uuid).coordinator; }

UI_TEST(groups_list) {
  CHECK(rows());
  // By name, with what each one does.
  const char *names[] = {"Den", "Kitchen + Bath", "Office", "Shop"};
  int y = 0;
  for (const char *name : names) {
    const auto at = t->find(name);
    CHECK(at.size() == 1 && at[0].y > y);
    y = at.empty() ? y : at[0].y;
  }
  CHECK(t->shown("Playing \u00B7 Second") == 1 && t->shown("Idle") == 2);
  t->picture("groups_list");
}

UI_TEST(groups_open_row) {
  CHECK(home() && tap("Groups"));
  CHECK(see("Kitchen") && see("Bath") && see("Group volume"));
  // The first room leads the group and has no Remove.
  CHECK(t->shown("Remove") == 1);
  t->picture("groups_open");
  CHECK(tap("Home"));
  CHECK(see("Favorites") && see("Groups") && gone("Group all"));
}

UI_TEST(groups_select_room) {
  CHECK(select("Office"));
  CHECK(see("Nothing playing") && gone("Second"));
}

UI_TEST(groups_play_and_pause) {
  CHECK(home() && tap("Groups") && see("Group all"));
  CHECK(tap(PAUSE));
  CHECK(see(PLAY) && see("Paused") && see("Paused \u00B7 Second"));
  CHECK(t->net.get(K).state == "PAUSED_PLAYBACK");
  CHECK(tap(PLAY));
  CHECK(see(PAUSE) && t->net.get(K).state == "PLAYING");
}

UI_TEST(groups_next_and_previous) {
  CHECK(home() && tap("Groups") && see("Group all"));
  CHECK(tap(NEXT));
  CHECK(see("Third") && t->net.get(K).track == 2);
  CHECK(tap(PREV));
  CHECK(see("Second") && t->net.get(K).track == 1);
}

UI_TEST(groups_remove_room) {
  CHECK(home() && tap("Groups") && see("Remove"));
  CHECK(tap("Remove"));
  CHECK(gone("Remove") && see("Bath") && gone("Kitchen + Bath"));
  CHECK(leader(B) == B && leader(K) == K);
  CHECK(t->net.get(K).state == "PLAYING");
}

UI_TEST(groups_add_room) {
  CHECK(rows() && tap("Office") && tap("Add speakers"));
  CHECK(see("Add to Office") && see("Done"));
  // Den, Kitchen and Bath can join. Shop is another household.
  CHECK(t->shown("+ Add") == 3 && t->shown("Cannot group with Office") == 1);
  CHECK(t->shown("In Kitchen + Bath") == 2);
  // The list is longer than the screen.
  t->drag(240, 700, 240, 200);
  CHECK(t->until([] { return !t->find("Cannot group with Office").empty(); }));
  // Bath is the first in the list.
  CHECK(tap("+ Add"));
  CHECK(see("Office + Bath"));
  CHECK(leader(B) == O && leader(K) == K && leader(D) == D);
}

UI_TEST(groups_group_all) {
  CHECK(home() && tap("Groups"));
  CHECK(tap("Group all"));
  CHECK(see("Every room joined Kitchen"));
  CHECK(see("Kitchen + 3"));
  CHECK(leader(B) == K && leader(D) == K && leader(O) == K && leader(S) == S);
}

UI_TEST(groups_follow_the_speakers) {
  CHECK(rows());
  t->net.leave(B);
  CHECK(see("Bath") && see("Kitchen") && gone("Kitchen + Bath"));
}

}  // namespace
