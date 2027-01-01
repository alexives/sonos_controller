// /api/log, and what must not be in it.
#include "device.h"

#include "esphome/core/log.h"

using namespace settings;

namespace {

// The entries of the log. One can have more than one line.
std::vector<std::string> lines(const std::string &text) {
  std::vector<std::string> out;
  for (size_t at = 0, end; (end = text.find('\n', at)) != std::string::npos; at = end + 1)
    if (text[at] == '[' || text[at] == '-')
      out.push_back(text.substr(at, end - at));
  return out;
}

void say(const std::string &text) {
  t->on_main([&text] { ESP_LOGI("test", "%s", text.c_str()); });
}

// millis() of the host counts from the start of the computer: make the device
// one that just started.
void just_booted() { chip::pass(0u - esphome::millis()); }

// The lines of one part of the reply.
size_t count(const std::vector<std::string> &all, size_t from, size_t to, const std::string &part) {
  size_t n = 0;
  for (size_t i = from; i < to && i < all.size(); i++)
    n += has(all[i], part);
  return n;
}

void limits(bool dial, size_t latest, size_t boot, size_t length) {
  just_booted();
  Device d;
  d.settings.set_dial(dial);
  d.start();
  for (int i = 0; i < 200; i++)
    say("line " + std::to_string(1000 + i) + " " + std::string(300, 'x'));
  const std::vector<std::string> all = lines(d.get("/api/log").body);
  const size_t mark = std::find(all.begin(), all.end(), "--- latest ---") - all.begin();
  CHECK(!all.empty() && all[0] == "--- first 90 s after boot ---");
  CHECK(mark == 1 + boot);
  CHECK(all.size() == mark + 1 + latest);
  if (all.size() != mark + 1 + latest || mark != 1 + boot)
    return;
  CHECK(has(all.back(), "line 1199"));
  CHECK(has(all[mark + 1], "line " + std::to_string(1200 - latest)));
  // Each is the time and then the text, cut to the limit.
  const size_t stamp = all.back().find(']') + 1;
  CHECK(all.back().substr(0, stamp) == "[09:41:00]" && all.back().size() == stamp + length);
  CHECK(!has(d.get("/api/log").body, "\x1b"));

  // After 90 s the first part does not grow.
  chip::pass(90000);
  say("late line");
  const std::string later = d.get("/api/log").body;
  CHECK(count(lines(later), 0, 1 + boot, "late line") == 0 && has(later, "late line"));
}

UI_TEST(settings_log_panel) { limits(false, 80, 150, 240); }
UI_TEST(settings_log_dial) { limits(true, 25, 30, 130); }

UI_TEST(settings_log_no_boot_lines_later) {
  just_booted();
  chip::pass(90001);
  Device d;
  d.start();
  t->set_time(1000);  // no clock yet: seconds since the start
  say("hello");
  const std::string log = d.get("/api/log").body;
  CHECK(!has(log, "--- ") && has(log, "hello"));
  const std::vector<std::string> all = lines(log);
  unsigned s = 0, tenth = 0;
  CHECK(!all.empty() && sscanf(all.back().c_str(), "[+%u.%us]", &s, &tenth) == 2 && s >= 90 && s < 100 && tenth < 10);
}

UI_TEST(settings_log_no_secrets) {
  just_booted();
  Device d;
  d.settings.set_dial(false);
  d.start();
  const std::string first = d.settings.password(), first_token = d.settings.token(), next = "MadeUp-Pass-42";
  d.web.request({.method = "POST", .url = "/login", .body = "password=" + first});
  d.web.request({.method = "POST", .url = "/login", .body = "password=NotThePassword"});
  d.web.request({.url = "/?token=" + first_token});
  d.post("/api/password", "current=" + first + "&next=" + next);
  d.loop();
  d.set("album", "https://photos.example.com/album/#MadeUpAlbum123");
  d.set("return_timeout", "30");
  d.set("album", "");
  t->on_main([&d] { d.settings.dump_config(); });
  const std::string log = d.get("/api/log").body;
  // The log does have the changes.
  CHECK(has(log, "Web change: album link set") && has(log, "Web change: album link removed"));
  CHECK(has(log, "Web change: return_timeout = 30"));
  CHECK(has(log, "Panel settings:"));
  for (const std::string &secret : {first, first_token, next, d.settings.token(), std::string("NotThePassword"),
                                    std::string("MadeUpAlbum123"), std::string("photos.example.com"),
                                    d.settings.password_grouped()})
    CHECK(!has(log, secret));
}

// What the speakers part reports comes to this log too. Here: a second one of
// it, whose event port another program has.
UI_TEST(settings_log_speakers_error) {
  uint16_t port = 0;
  CHECK(fake::listen_on("0.0.0.0", port) >= 0);
  Device d;
  d.start();
  auto &second = *new esphome::sonos::SonosComponent;  // its worker does not end
  second.set_event_port(port);
  t->on_main([&second] { second.setup(); });
  const std::string error = "[E][sonos:";
  CHECK(t->until([&] { return has(d.get("/api/log").body, "Could not open the event server on port"); }));
  CHECK(has(d.get("/api/log").body, error));
}

// Its worker waits for the network, and gives the speakers the address of the
// device to send events to.
// real time: not looked at yet
UI_TEST(settings_log_speakers_address) {
  Device d;
  d.start();
  chip::online = false;
  auto &second = *new esphome::sonos::SonosComponent;
  second.set_event_port(0);
  t->on_main([&second] { second.setup(); });
  const std::string line = "Event callback address 192.0.2.10";
  std::this_thread::sleep_for(std::chrono::milliseconds(700));
  CHECK(!has(d.get("/api/log").body, line));
  chip::ip = chip::EXAMPLE_IP;
  chip::online = true;
  CHECK(t->until([&] { return has(d.get("/api/log").body, line); }));
  // And it goes on with no network.
  chip::online = false;
  std::this_thread::sleep_for(std::chrono::milliseconds(1200));
}

}  // namespace
