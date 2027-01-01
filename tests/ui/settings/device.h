// The real panel_settings on a device of its own, for the tests here.
//
//   Device d;                             // a first boot
//   d.settings.set_dial(true);            // before start(), as in the YAML
//   d.start();
//   auto r = d.web.request({.url = "/"});  // see web_server_base.h
//   d.loop();                             // applies what the request asked for
//   r = d.request({.url = "/api/state"});  // the same, with the main loop running
//
// d.web.request() does not run the main loop. On a Dial, the first /api/state
// waits for that loop, and its reply is empty after 4 s: use d.request().
//
// A restart is a second Device(KEEP) with what the first one saved. The rest
// of a release build is in test versions too: ota::test_ota for an upload,
// update::UpdateEntity and ESPHomeOTAComponent for set_update() and set_ota().
#pragma once

#include <chrono>
#include <future>
#include <string>

#include "esphome/components/panel_settings/panel_settings.h"
#include "esphome/components/ui_test/ui_test.h"
#include "esphome/components/wifi/wifi_component.h"

#include "chip.h"

namespace settings {

using esphome::ui_test::t;

enum Memory { EMPTY, KEEP };

struct Device {
  explicit Device(Memory memory = EMPTY) : no_systems(memory == EMPTY) {
    std::lock_guard<std::mutex> guard(chip::nvs.lock);
    if (memory == EMPTY)
      chip::nvs.blobs.clear();
  }

  void start() {
    this->settings.set_sonos(t->sonos());
    this->settings.set_base(&this->web);
    t->on_main([this] {
      // The panel_settings of the build can have saved the systems since then.
      if (this->no_systems) {
        std::lock_guard<std::mutex> guard(chip::nvs.lock);
        chip::nvs.blobs.erase(esphome::fnv1_hash("panel_settings_systems"));
      }
      this->settings.setup();
    });
    this->loop();
  }
  void loop() {
    t->on_main([this] { this->settings.loop(); });
  }
  // As on the device: the main loop runs while the request is open.
  esphome::web_server_base::TestReply request(const esphome::web_server_base::TestRequest &rq) {
    auto reply = std::async(std::launch::async, [&] { return this->web.request(rq); });
    do {
      this->loop();
    } while (reply.wait_for(std::chrono::milliseconds(10)) != std::future_status::ready);
    return reply.get();
  }
  // The cookie of a browser that signed in.
  std::string cookie() { return "sonos_panel=" + this->settings.token(); }

  using Reply = esphome::web_server_base::TestReply;
  Reply get(const std::string &url) {
    return this->web.request({.url = url, .headers = {{"Cookie", this->cookie()}}});
  }
  Reply post(const std::string &url, const std::string &body) {
    return this->web.request({.method = "POST", .url = url, .headers = {{"Cookie", this->cookie()}}, .body = body});
  }
  // As the page does it: one change, which the main loop then applies.
  int set(const std::string &key, const std::string &value) {
    const int status = this->post("/api/set", "k=" + encode(key) + "&v=" + encode(value)).status;
    this->loop();
    return status;
  }
  // The data the page shows now (Panel; a Dial needs request()).
  std::string state() {
    esphome::ui_test::t->advance(3000);  // it is made again every 2 s
    this->loop();
    return this->get("/api/state").body;
  }

  static std::string encode(const std::string &text) {
    std::string out;
    for (unsigned char c : text) {
      char buf[4];
      snprintf(buf, sizeof buf, "%%%02X", c);
      out += buf;
    }
    return out;
  }

  // Not on the stack: the logger keeps a pointer to it.
  esphome::panel_settings::PanelSettings &settings = *new esphome::panel_settings::PanelSettings;
  esphome::web_server_base::WebServerBase web;
  bool no_systems;  // none are saved when it starts
};

inline bool has(const std::string &text, const std::string &part) { return text.find(part) != std::string::npos; }

}  // namespace settings
