// The Dial installs a version that the check found.
#include "update.h"

using namespace updates;

namespace {

const std::string IMAGE = [] {
  std::string s = "\xE9";
  for (int i = 0; i < 50000; i++)
    s += static_cast<char>(i * 7 + i / 256);
  return s;
}();

// A Dial that knows version 1.1.0.
struct Ready : Device {
  chip::WebServer web;
  Ready() {
    this->web.on("manifest.json", {.body = manifest("1.1.0")});
    this->web.on("ota.bin", {.type = "application/octet-stream", .body = IMAGE});
    CHECK(this->checked() && this->state() == UPDATE_STATE_AVAILABLE);
    this->holds = 0;
  }
  // The whole install, from the button on.
  bool installed() {
    this->install();
    return this->runs_after(0) && this->done();
  }
  int asked() { return this->web.count("ota.bin"); }
};

UI_TEST(update_installs_and_restarts) {
  Ready d;
  d.install();
  CHECK(d.state() == UPDATE_STATE_INSTALLING && d.percent() == -1);
  CHECK(d.runs_after(0));
  d.install();  // no second one
  CHECK(d.done() && clean() && !d.held && d.holds == 1);
  CHECK(test_ota.image == IMAGE && test_ota.size == IMAGE.size() && test_ota.md5 == MD5);
  CHECK(test_ota.done == 1 && test_ota.aborts == 0);
  CHECK(chip::restarts == 1 && d.percent() == 100 && d.state() == UPDATE_STATE_INSTALLING);
  // The program of the test goes on: nothing more starts.
  CHECK(!d.runs_after(12 * HOUR));
  CHECK(chip::restarts == 1 && d.asked() == 1);
}

UI_TEST(update_shows_how_far_it_is) {
  Ready d;
  d.web.on("ota.bin", {.body = IMAGE, .stop_after = IMAGE.size() / 2, .hang = true});
  d.install();
  CHECK(d.runs_after(0));
  CHECK(d.until([&] { return d.update.installing() >= 48; }));
  CHECK(d.percent() <= 50 && d.held);
  // Nobody can stop it, also not a press.
  d.in_use(true);
  CHECK(d.runs_after(0) && d.held);
  // The server says nothing more. The limit is 5 minutes for all of it.
  chip::pass(5 * MINUTE);
  CHECK(d.done() && d.percent() == -1 && !d.held && clean());
  CHECK(chip::restarts == 0 && test_ota.done == 0 && test_ota.aborts == 1);
  CHECK(d.state() == UPDATE_STATE_AVAILABLE);
}

// The old version stays, and the next install works.
void fails(const chip::WebReply &reply, TestOta::Fail step, int ends, int aborts) {
  Ready d;
  d.web.on("ota.bin", reply);
  test_ota.fail = step;
  test_ota.done = test_ota.aborts = 0;
  const int restarts = chip::restarts;
  CHECK(d.installed());
  test_ota.fail = TestOta::NOTHING;
  CHECK(chip::restarts == restarts && test_ota.done == ends && test_ota.aborts == aborts);
  CHECK(d.state() == UPDATE_STATE_AVAILABLE && d.percent() == -1 && !d.held && clean());
  // It does not try again by itself, but it looks for a newer manifest.
  CHECK(!d.runs_after(9 * MINUTE));
  const int checks = d.web.count("manifest.json");
  CHECK(d.runs_after(MINUTE) && d.done());
  CHECK(d.web.count("manifest.json") == checks + 1 && d.asked() == 1);
  d.web.on("ota.bin", {.body = IMAGE});
  CHECK(d.installed() && chip::restarts == restarts + 1 && test_ota.image == IMAGE);
}

UI_TEST(update_with_a_wrong_file_keeps_the_old_version) {
  const chip::WebReply good{.body = IMAGE};
  fails(good, TestOta::END, 1, 1);  // the MD5, or the image is for another chip
  fails(good, TestOta::BEGIN, 0, 0);
  fails(good, TestOta::WRITE, 0, 1);
  fails({.status = 404, .body = IMAGE}, TestOta::NOTHING, 0, 0);
}

UI_TEST(update_with_a_cut_file_keeps_the_old_version) {
  fails({.body = IMAGE, .stop_after = IMAGE.size() - 1}, TestOta::NOTHING, 0, 1);
  fails({.body = IMAGE, .framing = chip::WebReply::CHUNKED, .stop_after = 9000}, TestOta::NOTHING, 0, 1);
}

UI_TEST(update_without_a_size) {
  Ready d;
  d.web.on("ota.bin", {.body = IMAGE, .framing = chip::WebReply::CHUNKED});
  CHECK(d.installed());
  CHECK(test_ota.size == 0 && test_ota.image == IMAGE && chip::restarts == 1);
}

UI_TEST(update_waits_for_a_good_moment) {
  Ready d;
  d.in_use(true);
  d.install();
  CHECK(!d.runs_after(0) && !d.runs_after(MINUTE));
  d.in_use(false);
  d.alarm = true;
  CHECK(!d.runs_after(MINUTE) && !d.runs_after(MINUTE));
  d.alarm = false;
  chip::free_heap = 60 * 1024;
  CHECK(!d.runs_after(SECOND));
  CHECK(d.state() == UPDATE_STATE_INSTALLING && d.percent() == -1);
  chip::free_heap = 1 << 20;
  d.sonos_busy = true;
  CHECK(d.runs_after(MINUTE) && d.done());
  CHECK(d.asked() == 0 && d.state() == UPDATE_STATE_INSTALLING);
  d.sonos_busy = false;
  CHECK(!d.runs_after(59 * SECOND));
  CHECK(d.runs_after(SECOND) && d.done() && chip::restarts == 1);
}

UI_TEST(update_without_a_good_moment_is_given_up) {
  Ready d;
  d.in_use(true);
  d.install();
  CHECK(!d.runs_after(10 * MINUTE - SECOND) && d.state() == UPDATE_STATE_INSTALLING);
  CHECK(!d.runs_after(SECOND) && d.state() == UPDATE_STATE_AVAILABLE);
  d.in_use(false);
  CHECK(!d.runs_after(MINUTE) && d.asked() == 0);
  CHECK(d.installed() && chip::restarts == 1);
}

UI_TEST(update_installs_only_what_a_check_found) {
  chip::WebServer web;
  web.on("manifest.json", {.body = manifest("1.0.0")});
  Device d;
  d.install();
  t->on_main([&] { d.update.perform(true); });
  CHECK(!d.runs_after(0) && d.state() == UPDATE_STATE_UNKNOWN);
  CHECK(d.checked() && d.state() == UPDATE_STATE_NO_UPDATE);
  d.install();
  CHECK(!d.runs_after(0) && d.state() == UPDATE_STATE_NO_UPDATE);
}

// The button while a check runs.
UI_TEST(update_asked_for_during_a_check) {
  for (const bool gone : {false, true}) {
    Ready d;
    const int before = chip::restarts;
    std::atomic<bool> go{false};
    d.web.on("manifest.json", [&](const chip::WebRequest &) {
      go.wait(false);
      return chip::WebReply{.body = manifest(gone ? "1.0.0" : "1.2.0")};
    });
    t->on_main([&] { d.update.check(); });
    CHECK(d.runs_after(0));
    d.install();
    go = true;
    go.notify_all();
    CHECK(d.done());
    if (gone) {
      CHECK(d.state() == UPDATE_STATE_NO_UPDATE && !d.runs_after(0) && chip::restarts == before);
      continue;
    }
    CHECK(d.state() == UPDATE_STATE_INSTALLING && d.update.update_info.latest_version == "1.2.0");
    CHECK(d.runs_after(0) && d.done() && chip::restarts == before + 1);
  }
}

}  // namespace
