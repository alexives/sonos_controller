// The check of the Dial for a new version.
#include "update.h"

using namespace updates;

namespace {

UI_TEST(update_check_finds_a_version) {
  chip::WebServer web;
  web.on("manifest.json", {.body = manifest("1.1.0")});
  Device d;
  // The speakers and the pictures come first.
  CHECK(!d.runs_after(0) && !d.runs_after(119 * SECOND));
  CHECK(d.state() == UPDATE_STATE_UNKNOWN);
  CHECK(d.runs_after(2 * SECOND) && d.percent() == -1);
  CHECK(d.done() && clean() && !d.held);
  CHECK(d.holds == 1);
  CHECK(d.state() == UPDATE_STATE_AVAILABLE && d.update.published == 1);
  const UpdateInfo info = d.update.update_info;
  CHECK(info.latest_version == "1.1.0" && info.current_version == "1.0.0" && info.md5 == MD5);
  CHECK(info.firmware_url == FILE_URL && info.release_url == "https://example.com/notes");
  CHECK(web.requests().size() == 1 && web.requests()[0].url == SOURCE);

  // Every 6 h, and what is known stays when a later check fails.
  web.on("manifest.json", {.status = 500});
  CHECK(!d.runs_after(6 * HOUR - MINUTE));
  CHECK(d.runs_after(MINUTE) && d.done());
  CHECK(d.state() == UPDATE_STATE_AVAILABLE && d.update.update_info.latest_version == "1.1.0");
  // Then it is this version again.
  web.on("manifest.json", {.body = manifest("1.0.0")});
  CHECK(!d.runs_after(29 * MINUTE));
  CHECK(d.runs_after(MINUTE) && d.done());
  CHECK(d.state() == UPDATE_STATE_NO_UPDATE);
  CHECK(!d.runs_after(HOUR));
}

// millis() is negative as a signed number after 25 days, and starts again after 49.
UI_TEST(update_check_of_a_dial_that_stays_on) {
  chip::WebServer web;
  web.on("manifest.json", {.body = manifest("1.0.0")});
  Device d;
  CHECK(d.runs_after(2 * MINUTE) && d.done());
  for (int check = 1; check <= 60 * 4; check++) {
    if (!d.runs_after(6 * HOUR) || !d.done()) {
      printf("    no check after %d hours\n", check * 6);
      CHECK(false);
      break;
    }
  }
  // The same with no network for 30 days.
  chip::online = false;
  CHECK(!d.runs_after(15 * 24 * HOUR) && !d.runs_after(15 * 24 * HOUR));
  chip::online = true;
  CHECK(d.runs_after(0) && d.done());
  CHECK(web.count("manifest.json") == 1 + 60 * 4 + 1);
}

// No version, and another try after 30 minutes.
void fails(const chip::WebReply &reply) {
  chip::WebServer web;
  web.on("manifest.json", reply);
  Device d;
  CHECK(d.checked());
  CHECK(d.state() == UPDATE_STATE_UNKNOWN && d.update.update_info.latest_version.empty());
  CHECK(clean() && !d.held && web.count("manifest.json") == 1);
  web.on("manifest.json", {.body = manifest("1.1.0")});
  CHECK(!d.runs_after(29 * MINUTE));
  CHECK(d.runs_after(MINUTE) && d.done());
  CHECK(d.state() == UPDATE_STATE_AVAILABLE);
}

UI_TEST(update_check_refuses_a_wrong_manifest) {
  const std::string good = manifest("1.1.0");
  for (const std::string &body :
       {std::string(), std::string("<html>Sign in</html>"), std::string("[]"), std::string("7"),
        good.substr(0, good.size() / 2), std::string(R"({"version":"1.1.0"})"), std::string(R"({"version":3,"builds":[]})"),
        manifest(""), manifest("1.1.0", R"({"chipFamily":"ESP32-S2"})"), manifest("1.1.0", R"({"chipFamily":"ESP32-S3"})"),
        manifest("1.1.0", build("")), manifest("1.1.0", build("a.bin", "")), manifest("1.1.0", build("a.bin", MD5 + "0")),
        manifest("1.1.0", build("a.bin", "g123456789abcdef0123456789abcdef")),
        // From HTTPS to HTTP, and what is no HTTP address.
        manifest("1.1.0", build("http://updates.example/a.bin")), manifest("1.1.0", build("ftp://updates.example/a.bin")),
        // One byte more than fits.
        good + std::string(4097 - good.size(), ' ')})
    fails({.body = body});
}

UI_TEST(update_check_takes_a_full_manifest) {
  const std::string good = manifest("1.1.0");
  chip::WebServer web;
  web.on("manifest.json", {.body = good + std::string(4096 - good.size(), ' ')});
  Device d;
  CHECK(d.checked() && d.state() == UPDATE_STATE_AVAILABLE);
}

UI_TEST(update_check_refuses_a_cut_manifest) {
  // Good JSON, but the server said that more comes.
  const std::string good = manifest("1.1.0");
  fails({.body = good, .length = good.size() + 10, .stop_after = good.size()});
  fails({.status = 404, .body = good});
}

UI_TEST(update_check_needs_tls) {
  for (const auto fault : {chip::TLS_HANDSHAKE, chip::TLS_READ}) {
    chip::WebServer web;
    web.on("manifest.json", {.body = manifest("1.1.0")});
    chip::tls_fault = fault;
    Device d;
    CHECK(d.checked());
    CHECK(d.state() == UPDATE_STATE_UNKNOWN && clean() && !d.held);
    chip::tls_fault = chip::TLS_NO_FAULT;
  }
}

UI_TEST(update_check_file_addresses) {
  const std::vector<std::vector<std::string>> cases = {
      // the manifest, the path in it, the file
      {SOURCE, "a.bin", "https://updates.example/repo/a.bin"},
      {SOURCE, "/a.bin", "https://updates.example/a.bin"},
      {SOURCE, "https://files.example/x/a.bin", "https://files.example/x/a.bin"},
      {SOURCE, "http-server.bin", "https://updates.example/repo/http-server.bin"},
      {SOURCE + "?from=a/b", "a.bin", "https://updates.example/repo/a.bin"},
      {"http://10.0.0.9:8000/manifest.json", "a.bin", "http://10.0.0.9:8000/a.bin"},
  };
  for (const auto &c : cases) {
    chip::WebServer web;
    web.on("manifest.json", {.body = manifest("1.1.0", build(c[1]))});
    Device d(c[0]);
    CHECK(d.checked());
    CHECK(d.update.update_info.firmware_url == c[2]);
  }
}

UI_TEST(update_check_redirects) {
  auto to = [](const std::string &where) {
    return chip::WebReply{.status = 301, .headers = {{"Location", where}}};
  };
  chip::WebServer web;
  web.on("moved.example", {.body = manifest("1.1.0")});
  web.on("updates.example", to("https://moved.example/manifest.json"));
  Device d;
  CHECK(d.checked() && d.state() == UPDATE_STATE_AVAILABLE && clean() && !d.held);
  // The file is where the address of the manifest says, not where it moved.
  CHECK(d.update.update_info.firmware_url == FILE_URL);

  for (const auto &bad : {to("http://moved.example/manifest.json"), to(SOURCE), chip::WebReply{.status = 302}}) {
    web.on("updates.example", bad);
    Device other;
    CHECK(other.checked() && other.state() == UPDATE_STATE_UNKNOWN && clean() && !other.held);
  }
  // It gives up a circle after five.
  CHECK(web.count("updates.example") == 1 + 1 + 5 + 1 && web.count("moved.example") == 1);

  // The second server does not say where to go: not back to the address of the first.
  web.on("updates.example", to("https://lost.example/manifest.json"));
  web.on("lost.example", chip::WebReply{.status = 302});
  Device last;
  CHECK(last.checked() && last.state() == UPDATE_STATE_UNKNOWN && clean());
  CHECK(web.count("updates.example") == 1 + 1 + 5 + 1 + 1 && web.count("lost.example") == 1);
}

UI_TEST(update_check_stops_for_a_press) {
  chip::WebServer web;
  web.on("manifest.json", {.body = manifest("1.1.0"), .stop_after = 10, .hang = true});
  Device d;
  t->on_main([&] { d.update.check(); });
  CHECK(d.runs_after(0));
  CHECK(d.until([&] { return web.count("manifest.json") == 1; }));
  CHECK(d.held);
  d.in_use(true);
  CHECK(d.done() && !d.held && clean());
  CHECK(!d.runs_after(HOUR));
  // It is still due.
  web.on("manifest.json", {.body = manifest("1.1.0")});
  d.in_use(false);
  CHECK(d.runs_after(0) && d.done());
  CHECK(d.state() == UPDATE_STATE_AVAILABLE);
}

// Nothing stops the lookup itself, but no request follows it.
UI_TEST(update_check_stops_after_the_lookup) {
  chip::WebServer web;
  web.on("manifest.json", {.body = manifest("1.1.0")});
  Device d;
  static std::atomic<bool> looks, go;
  looks = go = false;
  chip::on_lookup = [] {
    looks = true;
    go.wait(false);
  };
  t->on_main([&] { d.update.check(); });
  CHECK(d.runs_after(0));
  CHECK(d.until([] { return looks.load(); }));
  d.in_use(true);
  CHECK(d.runs_after(0) && !d.held);
  go = true;
  go.notify_all();
  CHECK(d.done());
  chip::on_lookup = nullptr;
  CHECK(web.count("") == 0 && d.holds == 0 && d.state() == UPDATE_STATE_UNKNOWN);
}

UI_TEST(update_check_without_an_address) {
  Device d("updates.example/manifest.json");
  CHECK(d.checked() && d.state() == UPDATE_STATE_UNKNOWN && d.holds == 0);
  CHECK(!d.runs_after(29 * MINUTE) && d.runs_after(MINUTE));
  CHECK(d.done());
}

UI_TEST(update_check_of_a_slow_server_ends) {
  chip::WebServer web;
  // Enough bytes that it would take much longer.
  web.on("manifest.json", {.part = 1, .part_delay_ms = 20, .raw = "HTTP/1.1 200 OK\r\nX-Long: " + std::string(100000, 'x')});
  Device d;
  t->on_main([&] { d.update.check(); });
  CHECK(d.runs_after(0));
  CHECK(d.until([&] { return web.count("manifest.json") == 1; }));
  CHECK(d.held);
  chip::pass(MINUTE);
  CHECK(d.done() && !d.held && clean() && d.state() == UPDATE_STATE_UNKNOWN);
}

UI_TEST(update_check_waits_for_ram) {
  chip::WebServer web;
  web.on("manifest.json", {.body = manifest("1.1.0")});
  Device d;
  const auto lack = {&chip::free_heap, &chip::largest_block};
  const auto need = {size_t(70 * 1024), size_t(20 * 1024)};
  for (int i = 0; i < 2; i++) {
    std::atomic<size_t> &what = *lack.begin()[i];
    const size_t before = what;
    what = need.begin()[i] - 1;
    t->on_main([&] { d.update.check(); });
    CHECK(!d.runs_after(0));
    what = need.begin()[i];
    CHECK(!d.runs_after(59 * SECOND));
    CHECK(d.runs_after(SECOND) && d.done());
    what = before;
    CHECK(web.count("manifest.json") == i + 1);
  }
  chip::no_task = true;
  t->on_main([&] { d.update.check(); });
  CHECK(!d.runs_after(0));
  chip::no_task = false;
  CHECK(!d.runs_after(59 * SECOND));
  CHECK(d.runs_after(SECOND) && d.done());
}

UI_TEST(update_check_waits_for_the_network_and_the_sonos_task) {
  chip::WebServer web;
  web.on("manifest.json", {.body = manifest("1.1.0")});
  Device d;
  chip::online = false;
  CHECK(!d.runs_after(HOUR));
  chip::online = true;
  d.sonos_busy = true;
  CHECK(d.runs_after(0) && d.done());
  CHECK(web.count("") == 0 && d.state() == UPDATE_STATE_UNKNOWN);
  d.sonos_busy = false;
  CHECK(!d.runs_after(59 * SECOND));
  CHECK(d.runs_after(SECOND) && d.done());
  CHECK(d.state() == UPDATE_STATE_AVAILABLE);
}

// TLS for a picture and for the manifest do not fit in the RAM together.
UI_TEST(update_check_and_pictures_take_turns) {
  chip::WebServer web;
  web.on("manifest.json", {.body = manifest("1.1.0"), .stop_after = 10, .hang = true});
  web.on("art", {.body = "GIF89a", .stop_after = 3, .hang = true});
  Device d;
  t->on_main([&] {
    d.art.setup();
    d.art.set_home("http://10.0.0.1/art1");
    d.art.loop();
    d.update.check();
  });
  CHECK(!d.runs_after(0));
  // Another picture stops the first one, and is not asked for before the check.
  CHECK(t->until([&] {
    bool idle = false;
    t->on_main([&] {
      d.art.set_home("");
      d.art.loop();
      idle = !d.art.running();
    });
    return idle;
  }));
  CHECK(d.runs_after(0));
  bool loads = true;
  auto next = [&] {
    d.art.set_home("http://10.0.0.1/art2");
    d.art.loop();
    loads = d.art.running();
  };
  t->on_main(next);
  CHECK(!loads);
  d.in_use(true);
  CHECK(d.done());
  t->on_main(next);
  CHECK(loads);
}

// As in a build: the hold and the alarm are those of the Sonos component.
UI_TEST(update_with_the_real_sonos_task) {
  chip::WebServer web;
  web.on("manifest.json", {.body = manifest("1.1.0")});
  web.on("ota.bin", {.status = 404});
  Device d;
  t->on_main([&] { d.update.set_sonos(t->sonos()); });
  CHECK(d.checked() && d.state() == UPDATE_STATE_AVAILABLE);
  CHECK(d.holds == 0);
  auto rings = [] {
    bool yes = false;
    t->sonos()->controller().read([&](const sonos_core::State &s) {
      for (const auto &g : s.groups)
        yes = yes || g.alarm_running;
    });
    return yes;
  };
  CHECK(t->until([] { return t->sonos()->controller().snapshot().rooms.size() == 2; }));
  t->net.start_alarm("RINCON_B", "1");
  CHECK(t->until(rings));
  d.install();
  CHECK(!d.runs_after(0));
  t->net.end_alarm("RINCON_B");
  CHECK(t->until([&] { return !rings(); }));
  CHECK(d.runs_after(SECOND) && d.done());
  CHECK(web.count("ota.bin") == 1);
}

}  // namespace
