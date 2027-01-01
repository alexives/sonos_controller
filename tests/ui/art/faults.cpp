// Servers and a chip that do not do what they should.
#include "art.h"

#include <cstring>
#include <thread>

using namespace art;

namespace {

constexpr uint32_t HOUR = 60 * 60 * 1000;

const std::string PLAIN = "http://10.0.0.1/a.png", SECURE = "https://pictures.example/a.png";

// The favorite does not load with `bad`: no picture, and the next try after an
// hour, which then works.
void fails(const std::string &url, const chip::WebReply &bad) {
  chip::flash.bytes.assign(chip::flash.bytes.size(), 0xFF);
  chip::WebServer web;
  web.on(url, bad);
  const int blocks = heap_blocks();
  Device d;
  d.favorites({url});
  CHECK(d.done(web, url));
  CHECK(!d.has(url) && d.changes == 0);
  // Only the buffer of the home art stays.
  CHECK(chip::http_clients == 0 && chip::heap_blocks == blocks + 1);
  web.on(url, picture(0x00FF00));
  d.later(HOUR - 120000);
  CHECK(web.count(url) == 1);
  CHECK(d.soon([&] {
    chip::pass(5000);
    return d.art.favorite(url) != nullptr;
  }));
  CHECK(web.count(url) == 2);
}

void fails_both(const chip::WebReply &bad) {
  fails(PLAIN, bad);
  fails(SECURE, bad);
}

// It loads with `good`.
void loads(const std::string &url, const chip::WebReply &good) {
  chip::flash.bytes.assign(chip::flash.bytes.size(), 0xFF);
  chip::WebServer web;
  web.on(url, good);
  const int blocks = heap_blocks();
  Device d;
  d.favorites({url});
  CHECK(d.done(web, url));
  CHECK(pixel(d.art.favorite(url), 48, 48) == GREEN);
  CHECK(chip::http_clients == 0 && chip::heap_blocks == blocks + 1);
}

UI_TEST(art_fails_status) {
  chip::WebReply bad = picture(0x00FF00);
  bad.status = 404;
  fails_both(bad);
  bad.status = 500;
  fails(PLAIN, bad);
}

UI_TEST(art_fails_not_a_picture) {
  fails_both({.type = "image/png", .body = "<html>Sign in first</html>"});
  fails_both({.type = "image/png", .body = ""});
}

UI_TEST(art_fails_stops) {
  chip::WebReply bad = picture(0x00FF00);
  bad.stop_after = 20000;
  fails_both(bad);
  bad.framing = chip::WebReply::CHUNKED;
  bad.part = 3000;
  fails_both(bad);
}

// The connection stays open and nothing comes.
UI_TEST(art_fails_hangs) {
  chip::http_timeout_ms = 200;
  chip::WebReply bad = picture(0x00FF00);
  bad.stop_after = 20000;
  bad.hang = true;
  fails_both(bad);
  bad.stop_after = 0;
  fails(SECURE, bad);
}

// No answer at all, and a URL that is none.
UI_TEST(art_fails_no_reply) {
  chip::http_timeout_ms = 200;
  chip::WebServer web;
  web.on("a.png", [](const chip::WebRequest &) {
    // real time: a server that does not answer in time
    std::this_thread::sleep_for(std::chrono::milliseconds(600));
    return picture(0x00FF00);
  });
  Device d;
  d.favorites({PLAIN, "x-sonos-art:7"});
  CHECK(d.done(web, PLAIN));
  d.later(120000);
  CHECK(!d.has(PLAIN) && !d.has("x-sonos-art:7") && d.changes == 0 && !Peek::running(d.art));
  CHECK(web.requests().size() == 1);
}

// A file that is complete but for its end is not taken for a whole one.
UI_TEST(art_fails_stops_after_the_picture) {
  chip::WebReply bad = picture(0x00FF00);
  bad.length = bad.body.size() + 1000;
  fails(SECURE, bad);
}

UI_TEST(art_length) {
  chip::WebReply reply = picture(0x00FF00);
  for (auto framing : {chip::WebReply::UNTIL_CLOSE, chip::WebReply::CHUNKED}) {
    reply.framing = framing;
    reply.part = 3000;
    loads(PLAIN, reply);
    loads(SECURE, reply);
  }
}

// An HTTPS file goes to flash first, and 704 KB fit there.
UI_TEST(art_size_limit) {
  chip::WebReply reply = picture(0x00FF00);
  reply.body.resize(SCRATCH, 0);
  loads(SECURE, reply);
  reply.body.resize(SCRATCH + 1, 0);
  fails(SECURE, reply);
  // Also when what does not fit is the picture once more: written over the
  // start of the area, it would still decode.
  reply.body.resize(SCRATCH);
  reply.body += picture(0x00FF00).body;
  fails(SECURE, reply);
  reply.body.resize(SCRATCH + 100000, 0);
  reply.framing = chip::WebReply::UNTIL_CLOSE;
  fails(SECURE, reply);
}

// TLS and a decoder do not fit in RAM together: the connection is gone before
// the file in flash decodes.
UI_TEST(art_https_closes_first) {
  chip::WebServer web;
  web.on("a.png", picture(0x00FF00));
  std::atomic<int> reads{0}, clients{0};
  chip::flash.on_read = [&] {
    reads++;
    clients += chip::http_clients;
  };
  Device d;
  d.favorites({SECURE});
  CHECK(d.done(web, SECURE));
  CHECK(d.has(SECURE) && reads > 0 && clients == 0);
}

// Only the HTTPS file goes through the flash. It starts where the one before
// ended, and goes on at the start of its area when it reaches the end.
UI_TEST(art_scratch) {
  chip::WebServer web;
  const chip::WebReply reply = picture(0x00FF00);
  const std::string &file = reply.body;
  web.on("a.png", reply);
  web.on("b.png", reply);
  web.on("c.png", reply);
  Device d;
  const auto at = [&](uint32_t pos, size_t from, size_t n) {
    return std::string(reinterpret_cast<const char *>(chip::flash.bytes.data()) + pos, n) == file.substr(from, n);
  };
  d.favorites({PLAIN});
  CHECK(d.done(web, PLAIN));
  CHECK(chip::flash.erases == 5 && chip::flash.writes == 2);
  CHECK(Peek::scratch_at(d.art) < SCRATCH && Peek::scratch_at(d.art) % 4096 == 0);

  Peek::scratch_at(d.art) = SCRATCH - 2 * 4096;
  const std::string second = "https://pictures.example/b.png";
  // What was there before does not matter.
  std::fill_n(chip::flash.bytes.begin(), SCRATCH, 0);
  d.favorites({PLAIN, second});
  CHECK(d.done(web, second));
  // The same file as the first favorite, and the same picture to the last pixel.
  const lv_image_dsc_t *one = d.art.favorite(PLAIN), *two = d.art.favorite(second);
  CHECK(one != nullptr && two != nullptr && memcmp(one->data, two->data, two->data_size) == 0);
  CHECK(at(SCRATCH - 2 * 4096, 0, 8192) && at(0, 8192, file.size() - 8192));
  CHECK(pixel(d.art.favorite(PLAIN), 48, 48) == GREEN);
  const uint32_t next = (file.size() - 8192 + 4095) / 4096 * 4096;
  CHECK(Peek::scratch_at(d.art) == next);

  std::fill_n(chip::flash.bytes.begin(), SCRATCH, 0);
  d.favorites({PLAIN, second, "https://pictures.example/c.png"});
  CHECK(d.done(web, "c.png"));
  CHECK(at(next, 0, file.size()));
}

UI_TEST(art_redirect) {
  chip::WebServer web;
  web.on("/end.png", picture(0x00FF00));
  for (const std::string url : {PLAIN, SECURE}) {
    const std::string base = url.substr(0, url.rfind('/'));
    // ESP-IDF follows a path alone only from an HTTP address.
    const std::string host = url == SECURE ? base : "";
    // Four of them, then the picture.
    web.on(base + "/a.png", {.status = 302, .headers = {{"Location", host + "/hop1"}}});
    web.on(base + "/hop1", {.status = 303, .headers = {{"Location", host + "/hop2"}}});
    web.on(base + "/hop2", {.status = 307, .headers = {{"Location", host + "/hop3"}}});
    web.on(base + "/hop3", {.status = 308, .headers = {{"Location", base + "/end.png"}}});
    web.on(base + "/once.png", {.status = 301, .headers = {{"Location", host + "/end.png"}}});
    Device d;
    d.favorites({url, base + "/once.png"});
    CHECK(d.soon([&] { return d.art.favorite(base + "/once.png") != nullptr; }));
    CHECK(pixel(d.art.favorite(url), 48, 48) == GREEN);
    chip::flash.bytes.assign(chip::flash.bytes.size(), 0xFF);
  }
}

UI_TEST(art_redirect_fails) {
  // One more than it follows.
  chip::WebServer web;
  for (int i = 0; i < 5; i++)
    web.on("/hop" + std::to_string(i), {.status = 302, .headers = {{"Location", "/hop" + std::to_string(i + 1)}}});
  web.on("/hop5", picture(0x00FF00));
  web.on("/nowhere", {.status = 302});
  Device d;
  d.favorites({"http://10.0.0.1/hop0", "http://10.0.0.1/nowhere"});
  CHECK(d.done(web, "/nowhere"));
  d.later(120000);
  CHECK(!d.has("http://10.0.0.1/hop0") && !d.has("http://10.0.0.1/nowhere"));
  CHECK(web.count("/hop4") == 1 && web.count("/hop5") == 0 && web.count("/nowhere") == 1);
}

UI_TEST(art_no_server) {
  Device d;
  d.favorites({PLAIN});
  d.home(SECURE);
  d.later(1000);
  d.later(1000);
  CHECK(d.art.home() == nullptr && !d.has(PLAIN) && d.changes == 0 && !Peek::running(d.art));
  chip::WebServer web;
  web.on("a.png", picture(0x00FF00));
  d.later(HOUR - 120000);
  CHECK(web.count(PLAIN) == 0);
  CHECK(d.soon([&] {
    chip::pass(5000);
    return d.art.favorite(PLAIN) != nullptr;
  }));
}

// The URL of a picture can be long.
UI_TEST(art_long_url) {
  loads(PLAIN + "?x=" + std::string(700, 'x'), picture(0x00FF00));
}

// Sonos's image service is asked for a small picture; other URLs stay.
UI_TEST(art_image_service) {
  const std::vector<std::pair<std::string, std::string>> cases = {
      {"https://sali.sonos.radio/image?w=1242&id=7", "https://sali.sonos.radio/image?w=192&id=7"},
      {"https://sali.sonos.superplay.info/image?id=7&w=60", "https://sali.sonos.superplay.info/image?id=7&w=192"},
      {"https://sali.sonos.radio/image?id=7&w=640&x=1", "https://sali.sonos.radio/image?id=7&w=192&x=1"},
      {"https://sali.sonos.radio/image?id=7", "https://sali.sonos.radio/image?id=7"},
      {"https://pictures.example/image?w=1242", "https://pictures.example/image?w=1242"},
      {"http://sali.sonos.radio/image?w=1242", "http://sali.sonos.radio/image?w=1242"},
  };
  chip::WebServer web;
  web.on("image", picture(0x00FF00));
  Device d;
  for (size_t i = 0; i < cases.size(); i++) {
    d.home(cases[i].first);
    CHECK(d.soon([&] { return d.art.home() != nullptr; }));
    CHECK(web.requests().size() == i + 1 && web.requests().back().url == cases[i].second);
  }
  // A favorite keeps its own URL as its name.
  d.favorites({cases[0].first});
  CHECK(d.done(web, "w=192&id=7", 2));
  CHECK(d.has(cases[0].first));
}

// A file that decodes while it arrives, or from the flash, and a read of the
// flash that fails.
UI_TEST(art_fails_flash) {
  for (auto *fail : {&chip::flash.fail_erase, &chip::flash.fail_write, &chip::flash.fail_read}) {
    chip::WebServer web;
    web.on("a.png", picture(0x00FF00));
    chip::flash.bytes.assign(chip::flash.bytes.size(), 0xFF);
    *fail = true;
    Device d;
    d.favorites({SECURE});
    CHECK(d.done(web, SECURE));
    CHECK(!d.has(SECURE) && d.changes == 0);
    d.home(SECURE);
    CHECK(d.done(web, SECURE, 2));
    CHECK(d.art.home() == nullptr);
    *fail = false;
    d.later(HOUR);
    CHECK(d.soon([&] { return d.art.favorite(SECURE) != nullptr; }));
  }
}

// A read that fails on the way is a failed download, also when the buffer of
// the decoder still has data that looks right: all zeros in a black picture.
UI_TEST(art_fails_flash_on_the_way) {
  chip::WebServer web;
  web.on("a.png", picture(0x000000));
  int reads = 0;
  chip::flash.on_read = [&] { chip::flash.fail_read = ++reads == 8; };
  Device d;
  d.favorites({SECURE});
  CHECK(d.done(web, SECURE));
  CHECK(reads >= 8 && !d.has(SECURE) && d.changes == 0);
}

// No RAM for the picture of a favorite.
UI_TEST(art_no_memory) {
  chip::WebServer web;
  web.on("a.png", picture(0x00FF00));
  Device d;
  chip::no_memory = true;
  d.favorites({PLAIN});
  CHECK(d.done(web, PLAIN));
  CHECK(!d.has(PLAIN));
  // None at the start: the home art comes when there is some, a minute later.
  Device without;
  chip::no_memory = false;
  without.home(PLAIN);
  without.later(30000);
  CHECK(without.art.home() == nullptr && web.count(PLAIN) == 1);
  CHECK(without.soon([&] { return without.art.home() != nullptr; }));
}

// Favorites wait for free RAM; the home art does not.
UI_TEST(art_little_ram) {
  chip::WebServer web;
  web.on("a.png", picture(0x00FF00));
  web.on("home.png", picture(0xFF0000));
  chip::free_heap = 75 * 1024 - 1;
  Device d;
  d.favorites({PLAIN});
  d.later(120000);
  CHECK(web.count(PLAIN) == 0);
  d.home("http://10.0.0.1/home.png");
  CHECK(d.soon([&] { return d.art.home() != nullptr; }));
  chip::free_heap = 75 * 1024;
  CHECK(d.soon([&] {
    chip::pass(5000);
    return d.art.favorite(PLAIN) != nullptr;
  }));
}

// No memory for the task: it tries again, soon for the home art.
UI_TEST(art_no_task) {
  chip::WebServer web;
  web.on("a.png", picture(0x00FF00));
  web.on("home.png", picture(0xFF0000));
  chip::no_task = true;
  Device d;
  d.favorites({PLAIN});
  d.later(1000);
  d.home("http://10.0.0.1/home.png");
  d.later(1000);
  chip::no_task = false;
  CHECK(web.requests().empty() && !Peek::running(d.art));
  d.later(5000);
  CHECK(d.soon([&] { return web.count("home.png") == 1 && d.art.home() != nullptr; }));
  d.later(20000);
  CHECK(web.count(PLAIN) == 0);
  d.later(60000);
  CHECK(d.done(web, PLAIN));
  CHECK(d.has(PLAIN));
}

}  // namespace
