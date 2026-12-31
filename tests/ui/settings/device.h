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

#include "esphome/components/panel_settings/panel_settings.h"
#include "esphome/components/ui_test/ui_test.h"

#include "chip.h"

namespace settings {

using esphome::ui_test::t;

enum Memory { EMPTY, KEEP };

struct Device {
  explicit Device(Memory memory = EMPTY) {
    std::lock_guard<std::mutex> guard(chip::nvs.lock);
    if (memory == EMPTY)
      chip::nvs.blobs.clear();
  }

  void start() {
    this->settings.set_sonos(t->sonos());
    this->settings.set_base(&this->web);
    t->on_main([this] { this->settings.setup(); });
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

  // Not on the stack: the logger keeps a pointer to it.
  esphome::panel_settings::PanelSettings &settings = *new esphome::panel_settings::PanelSettings;
  esphome::web_server_base::WebServerBase web;
};

}  // namespace settings
