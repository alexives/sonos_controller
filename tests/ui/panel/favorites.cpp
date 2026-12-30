// The Favorites page.
#include "speakers.h"

using namespace panel;

namespace {

UI_TEST(favorites_list) {
  CHECK(home() && tap("Favorites"));
  CHECK(see("Plays on Kitchen + Bath"));
  CHECK(see("Jazz radio") && see("Morning mix") && see("News radio"));
  CHECK(t->shown("Radio") == 2 && t->shown("Playlist") == 1);
  t->picture("favorites");
  CHECK(tap("Home"));
  CHECK(see("Groups") && gone("Jazz radio"));
}

UI_TEST(favorites_play_stream) {
  CHECK(home() && tap("Favorites") && tap("News radio"));
  CHECK(see("Playing News radio"));
  CHECK(t->until([] { return t->net.get(K).uri == "x-sonosapi-stream:s3" && t->net.get(K).state == "PLAYING"; }));
  // Home again, with the stream on it.
  CHECK(see("Groups") && gone("Second") && see(PAUSE));
  CHECK(t->net.get(D).uri == "x-sonosapi-stream:s1" && t->net.get(O).uri.empty());
}

UI_TEST(favorites_play_playlist) {
  CHECK(home() && tap("Favorites") && tap("Morning mix"));
  CHECK(see("Song One") && see("Band"));
  CHECK(t->net.get(K).enqueued_uri == "x-rincon-cpcontainer:mix" && t->net.get(K).state == "PLAYING");
}

// The favorites of a row play in that row's room.
UI_TEST(favorites_of_a_row) {
  CHECK(rows() && tap("Office") && see("Group all") && tap("Favorites"));
  CHECK(see("Plays on Office"));
  CHECK(tap("Jazz radio"));
  CHECK(t->until([] { return t->net.get(O).uri == "x-sonosapi-stream:s1" && t->net.get(O).state == "PLAYING"; }));
  CHECK(see("Office") && t->net.get(K).state == "PLAYING" && t->net.get(K).track == 1);
}

UI_TEST(favorites_marks_what_plays) {
  CHECK(select("Den") && tap("Favorites"));
  CHECK(see("Plays on Den"));
  // In place of its "Radio".
  CHECK(see("Playing") && t->shown("Radio") == 1 && t->shown(PLAY) == 1);
}

UI_TEST(favorites_follow_the_house) {
  CHECK(home() && tap("Favorites") && see("Jazz radio"));
  // Den plays the first one: without it Den would change too, and hide a missed event.
  t->net.set_favorites(HOUSE, {{"FV:2/1", "Jazz radio", "x-sonosapi-stream:s1", "instantPlay", "", "Radio", ""},
                               {"FV:2/9", "New one", "x-sonosapi-stream:n", "instantPlay", "", "Radio", ""}});
  CHECK(see("New one") && gone("News radio") && t->shown("Jazz radio") == 1);
}

// The pictures cannot load: the container has no network.
UI_TEST_QUARANTINED(favorites_art_fails, "a favorite picture that fails is asked for again without end, and the panel "
                                         "restarts (load_next_fav_art_)") {
  t->net.set_favorites(HOUSE, {{"FV:2/1", "Bad art", "x-sonosapi-stream:s1", "instantPlay", "", "Radio", "http://10.0.0.1/a"}});
  CHECK(home() && tap("Favorites") && see("Bad art"));
  CHECK(tap("Home") && see("Groups"));
}

}  // namespace
