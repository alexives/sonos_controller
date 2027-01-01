// What happens while a download runs.
#include "art.h"

#include <thread>

using namespace art;

namespace {

const std::string SLOW = "https://pictures.example/slow.png", ONE = "http://10.0.0.1/one.png",
                  TWO = "http://10.0.0.1/two.png";

// The first request for the slow picture is slow, the others are not.
void slow_once(chip::WebServer &web) {
  web.on("slow.png", [&web](const chip::WebRequest &) {
    return web.count("slow.png") == 1 ? slow(0x0000FF) : picture(0x0000FF);
  });
  web.on("one.png", picture(0xFF0000));
  web.on("two.png", picture(0x00FF00));
}

UI_TEST(art_song_changes) {
  chip::WebServer web;
  slow_once(web);
  Device d;
  d.home(SLOW);
  CHECK(d.until([&] { return web.count("slow.png") == 1; }));
  d.home(TWO);
  CHECK(d.art.home() == nullptr);
  CHECK(d.soon([&] { return d.art.home() != nullptr; }));
  CHECK(pixel(d.art.home(), 48, 48) == GREEN && d.changes == 1);
  // The same again changes nothing.
  d.home(TWO);
  CHECK(d.art.home() != nullptr);
  d.later(1000);
  CHECK(web.requests().size() == 2);
  // Nothing plays.
  d.home("");
  CHECK(d.art.home() == nullptr);
  d.later(1000);
  CHECK(web.requests().size() == 2);
}

// The download is over, but the loop did not see it yet: its picture is not
// shown as that of the new song.
UI_TEST(art_song_changes_at_the_end) {
  chip::WebServer web;
  slow_once(web);
  Device d;
  d.home(ONE);
  d.on_main([&] { d.art.loop(); });
  CHECK(t->until([&] { return web.count("one.png") == 1 && web.idle(); }));
  // real time: not looked at yet
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  d.on_main([&] {
    d.art.set_home(TWO);
    d.art.loop();
  });
  CHECK(!Peek::running(d.art) && d.art.home() == nullptr);
  CHECK(d.soon([&] { return d.art.home() != nullptr; }));
  CHECK(pixel(d.art.home(), 48, 48) == GREEN);
}

// The home art goes first: a favorite stops for it, and gets its turn again.
UI_TEST(art_home_goes_first) {
  chip::WebServer web;
  slow_once(web);
  Device d;
  d.favorites({SLOW});
  CHECK(d.until([&] { return web.count("slow.png") == 1; }));
  d.home(ONE);
  CHECK(d.soon([&] { return d.art.favorite(SLOW) != nullptr; }));
  CHECK(pixel(d.art.home(), 48, 48) == RED && pixel(d.art.favorite(SLOW), 48, 48) == BLUE);
  const auto r = web.requests();
  CHECK(r.size() == 3 && r[1].url == ONE && r[2].url == SLOW);
}

// While somebody uses the Dial, no favorite loads, and one that runs stops.
UI_TEST(art_in_use) {
  chip::WebServer web;
  slow_once(web);
  const int blocks = heap_blocks();
  Device d;
  d.favorites({SLOW});
  CHECK(d.until([&] { return web.count("slow.png") == 1; }));
  d.in_use(true);
  CHECK(d.done(web, "slow.png"));
  // It stopped on the way: the file is 11 sectors.
  CHECK(chip::flash.writes < 8);
  CHECK(chip::http_clients == 0 && chip::heap_blocks == blocks + 1);
  d.later(120000);
  CHECK(!d.has(SLOW) && web.count("slow.png") == 1);
  d.in_use(false);
  CHECK(d.soon([&] { return d.art.favorite(SLOW) != nullptr; }));
  CHECK(web.count("slow.png") == 2);
}

UI_TEST(art_in_use_home) {
  chip::WebServer web;
  slow_once(web);
  Device d;
  d.in_use(true);
  d.home(SLOW);
  CHECK(d.until([&] { return web.count("slow.png") == 1; }));
  d.in_use(true);
  CHECK(d.soon([&] { return d.art.home() != nullptr; }));
  CHECK(web.count("slow.png") == 1);
}

// The same while the file that is in flash decodes.
UI_TEST(art_in_use_while_it_decodes) {
  chip::WebServer web;
  web.on("a.png", picture(0x00FF00));
  const std::string url = "https://pictures.example/a.png";
  Device d;
  std::atomic<bool> used{false};
  chip::flash.on_read = [&] {
    if (!used.exchange(true))
      d.in_use(true);
  };
  d.favorites({url});
  CHECK(d.done(web, url));
  CHECK(used && !d.has(url) && d.changes == 0);
  d.in_use(false);
  CHECK(d.soon([&] { return d.art.favorite(url) != nullptr; }));
  CHECK(web.count(url) == 2);
}

UI_TEST(art_no_network) {
  chip::WebServer web;
  slow_once(web);
  chip::online = false;
  Device d;
  d.favorites({TWO});
  d.home(ONE);
  d.later(120000);
  CHECK(web.requests().empty());
  chip::online = true;
  CHECK(d.soon([&] { return d.art.favorite(TWO) != nullptr && d.art.home() != nullptr; }));
  CHECK(web.requests().front().url == ONE);
}

// The hold is on while a favorite loads, and off after it, also when it
// fails. The home art does not ask for it.
UI_TEST(art_hold) {
  chip::WebServer web;
  std::atomic<int> on{0}, off{0};
  std::atomic<bool> held{false}, busy{false};
  std::vector<bool> held_at;  // for each request, on the thread of the server
  std::mutex lock;
  for (const auto &[part, reply] : {std::pair<std::string, chip::WebReply>{"one.png", picture(0xFF0000)},
                                    {"two.png", {.status = 404}},
                                    {"slow.png", picture(0x0000FF)}})
    web.on(part, [&, reply = reply](const chip::WebRequest &) {
      std::lock_guard<std::mutex> guard(lock);
      held_at.push_back(held);
      return reply;
    });
  Device d;
  d.on_main([&] {
    d.art.set_hold([&](bool yes) {
      if (yes && busy) {
        on++;
        return false;
      }
      (yes ? on : off)++;
      held = yes;
      return true;
    });
  });
  d.home(SLOW);
  CHECK(d.soon([&] { return d.art.home() != nullptr; }));
  CHECK(on == 0 && off == 0);
  d.favorites({ONE, TWO});
  CHECK(d.done(web, "two.png"));
  CHECK(on == 2 && off == 2 && !held);
  CHECK((held_at == std::vector<bool>{false, true, true}));

  // Not now: no download, and the next try after a minute.
  busy = true;
  d.favorites({SLOW});
  CHECK(d.soon([&] { return on == 3 && !Peek::running(d.art); }));
  busy = false;
  d.later(50000);
  CHECK(on == 3 && off == 2 && web.requests().size() == 3 && !d.has(SLOW));
  d.later(10000);
  CHECK(d.soon([&] { return d.art.favorite(SLOW) != nullptr; }));
  CHECK(on == 4 && off == 3);
}

}  // namespace
