// The Dial's home screen.
#include "speakers.h"

using namespace dial;

namespace {

// ---- Checks ----

UI_TEST(home) {
  CHECK(home());
  CHECK(t->until([] { return t->shown("20") == 1; }));
  CHECK(t->shown(PAUSE_ICON) == 0);
  // run.py compares it with dial/home.png.
  t->picture("home");
}

UI_TEST(tap_pauses) {
  CHECK(home());
  CHECK(t->shown(PAUSE_ICON) == 0);
  t->tap(120, 100);
  CHECK(t->until([] { return t->shown(PAUSE_ICON) == 1; }));
  CHECK(t->net.get(K).count("Pause") == 1 && t->net.get(K).state == "PAUSED_PLAYBACK");
}

UI_TEST(ring_sets_volume) {
  CHECK(home());
  t->turn(1);
  // The big number over the art, and the small one at the bottom.
  CHECK(t->until([] { return t->shown("22") == 2; }));
  CHECK(t->until([] { return t->net.get(K).volume == 22; }));
  CHECK(t->net.get(K).count("SetVolume") == 1 && t->net.get(B).volume == 40);
}

UI_TEST(press_pauses_and_plays) {
  CHECK(home());
  t->press();
  CHECK(see(PAUSE_ICON));
  CHECK(t->until([] { return t->net.get(K).state == "PAUSED_PLAYBACK"; }));
  t->press();
  CHECK(gone(PAUSE_ICON));
  CHECK(t->until([] { return t->net.get(K).state == "PLAYING"; }));
  CHECK(t->net.get(K).count("Pause") == 1 && t->net.get(K).count("Play") == 1);
}

// Outside the art and its margin a tap does nothing.
UI_TEST(tap_beside_the_art) {
  CHECK(home());
  t->tap(40, 100);
  t->tap(200, 100);
  t->tap(120, 200);
  settle();
  CHECK(t->net.get(K).count("Pause") == 0 && t->shown(PAUSE_ICON) == 0);
  // In the margin, and a finger that moves a little is still a tap.
  t->drag(70, 150, 80, 140);
  CHECK(t->until([] { return t->net.get(K).count("Pause") == 1; }));
}

UI_TEST(command_fails) {
  CHECK(home());
  CHECK(t->quiet());
  t->net.with(K, [](fake::Speaker &s) {
    s.fault = fake::Fault::UPNP;
    s.fault_action = "Pause";
  });
  t->press();
  CHECK(see("That did not work"));
  CHECK(t->shown(PAUSE_ICON) == 0 && t->net.get(K).state == "PLAYING");
  t->advance(4000);
  CHECK(see("Ann"));
}

UI_TEST(swipe_skips) {
  CHECK(home());
  // One song in the queue.
  swipe_left();
  CHECK(see("Cannot skip here"));
  t->advance(4000);
  CHECK(see("Ann"));
  swipe_right();
  CHECK(see("Cannot skip here"));
  CHECK(t->net.get(K).count("Next") == 0 && t->net.get(K).count("Previous") == 0);
  playing([](fake::Speaker &s) { s.queue.push_back({"Second", "Bob", "LP", "x-sonos-http:2"}); });
  t->advance(4000);
  CHECK(see("Ann"));
  CHECK(t->quiet());
  swipe_left();
  CHECK(see("Second"));
  CHECK(see("Bob") && t->net.get(K).track == 1);
  swipe_right();
  CHECK(see("First"));
  CHECK(t->net.get(K).track == 0);
  CHECK(t->net.get(K).count("Next") == 1 && t->net.get(K).count("Previous") == 1);
}

UI_TEST(swipe_down_at_home) {
  CHECK(home());
  swipe_down();
  settle();
  CHECK(t->shown("Kitchen + 1") == 1 && t->shown("First") == 1 && t->shown("Favorites") == 0);
  CHECK(t->net.get(K).count("Pause") == 0);
}

UI_TEST(home_art) {
  CHECK(home());
  CHECK(t->shown(MUSIC_ICON) == 1 && images().empty());
  std::string url;
  t->on_main([&] { url = esphome::dial_art::global_dial_art->home_url; });
  CHECK(url.find("http://10.0.0.1:1400/") == 0);
  give_picture(url, 0x001F);
  CHECK(t->until([] { return images().size() == 1; }));
  CHECK(images()[0].second == picture_of(url));
  CHECK(t->shown(MUSIC_ICON) == 0);
  // The next picture can come to the same place.
  give_picture(url, 0x07E0);
  settle();
  CHECK(images().size() == 1 && images()[0].second == picture_of(url));
  // It is back after a source with no picture.
  playing([](fake::Speaker &s) { s.uri = "x-sonos-htastream:" + K + ":spdif"; });
  CHECK(see("TV"));
  CHECK(images().empty());
  playing([](fake::Speaker &s) { s.uri = "x-rincon-queue:" + K + "#0"; });
  CHECK(see("First"));
  CHECK(t->until([] { return images().size() == 1; }));
  CHECK(images()[0].second == picture_of(url) && t->shown(TV_ICON) == 0);
}

UI_TEST(radio) {
  CHECK(home());
  playing([](fake::Speaker &s) {
    s.uri = "x-sonosapi-stream:s1?sid=254";
    s.meta = "<DIDL-Lite xmlns:dc=\"http://purl.org/dc/elements/1.1/\" "
             "xmlns=\"urn:schemas-upnp-org:metadata-1-0/DIDL-Lite/\"><item id=\"1\"><dc:title>Jazz Radio"
             "</dc:title></item></DIDL-Lite>";
    s.queue.clear();
  });
  CHECK(see("Jazz Radio"));
  // A stream cannot pause, so it stops.
  t->press();
  CHECK(t->until([] { return t->net.get(K).state == "STOPPED"; }));
  CHECK(see(PAUSE_ICON));
  CHECK(t->net.get(K).count("Stop") == 1 && t->net.get(K).count("Pause") == 0);
}

UI_TEST(tv) {
  CHECK(home());
  playing([](fake::Speaker &s) { s.uri = "x-sonos-htastream:" + K + ":spdif"; });
  CHECK(see("TV"));
  CHECK(see("Kitchen") && t->shown(TV_ICON) == 1);
  CHECK(t->shown("Ann") == 0);
}

UI_TEST(line_in) {
  CHECK(home());
  playing([](fake::Speaker &s) { s.uri = "x-rincon-stream:" + B; });
  CHECK(see("Line-in"));
  CHECK(see("Kitchen") && t->shown(LINE_IN_ICON) == 1);
  playing([](fake::Speaker &s) {
    s.meta = "<DIDL-Lite xmlns:dc=\"http://purl.org/dc/elements/1.1/\" "
             "xmlns=\"urn:schemas-upnp-org:metadata-1-0/DIDL-Lite/\"><item id=\"1\"><dc:title>Turntable "
             "\U0001F3B6</dc:title></item></DIDL-Lite>";
  });
  CHECK(see("Turntable"));
  CHECK(see("Line-in") && t->shown("Kitchen") == 0);
}

UI_TEST(nothing_to_play) {
  CHECK(home());
  play_nothing();
  CHECK(see("Nothing playing"));
  CHECK(see("Swipe up to pick") && t->shown(MUSIC_OFF_ICON) == 1 && t->shown(PAUSE_ICON) == 0);
  // A press opens the favorites.
  t->press();
  CHECK(see("Favorites"));
  CHECK(see("Settings"));
  swipe_down();
  CHECK(see("Nothing playing"));
  t->tap(120, 100);
  CHECK(see("Favorites"));
  CHECK(t->net.get(K).count("Play") == 0);
}

}  // namespace
