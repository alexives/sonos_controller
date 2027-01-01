// The real dial_update, for the tests here. A chip::WebServer (test_web.h) has
// the manifest and the firmware, and ota::test_ota takes the image.
#pragma once

#include "esphome/components/dial_art/dial_art.h"
#include "esphome/components/dial_update/dial_update.h"
#include "esphome/components/ota/ota_backend_factory.h"
#include "esphome/components/ui_test/ui_test.h"

#include "chip.h"
#include "test_web.h"

namespace updates {

using esphome::dial_update::DialUpdate;
using esphome::ota::test_ota;
using esphome::ota::TestOta;
using esphome::ui_test::t;
using namespace esphome::update;

inline const std::string SOURCE = "https://updates.example/repo/manifest.json",
                         FILE_URL = "https://updates.example/repo/sonos-dial.ota.bin",
                         MD5 = "0123456789abcdef0123456789ABCDEF";
constexpr uint32_t SECOND = 1000, MINUTE = 60 * SECOND, HOUR = 60 * MINUTE;

// The Dial's part of a manifest, and a whole one.
inline std::string build(const std::string &path, const std::string &md5 = MD5) {
  return R"({"chipFamily":"ESP32-S3","ota":{"path":")" + path + R"(","md5":")" + md5 +
         R"(","release_url":"https://example.com/notes"}})";
}
inline std::string manifest(const std::string &version, const std::string &dial = build("sonos-dial.ota.bin")) {
  return R"({"name":"Sonos Controller","version":")" + version +
         R"(","builds":[{"chipFamily":"ESP32-P4","ota":{"path":"sonos-panel.ota.bin","md5":"x"}},)" + dial + "]}";
}

struct Peek : DialUpdate {
  static bool running(const DialUpdate &u) { return u.*&Peek::running_; }
};

// A Dial with version 1.0.0 that starts now.
struct Device {
  explicit Device(const std::string &source = SOURCE) {
    t->on_main([&] {
      this->update.set_art(&this->art);
      this->update.set_source(source);
      this->update.set_version("1.0.0");
      this->update.set_hold([this](bool on) {
        if (on)
          this->holds++;
        this->held = on && !this->sonos_busy;
        return !on || !this->sonos_busy;
      });
      this->update.set_alarm([this] { return this->alarm; });
      this->update.setup();
      this->update.dump_config();
    });
  }
  // One pass of the main loop, after `ms`. A run starts in it, or it does not.
  bool runs_after(uint32_t ms) {
    chip::pass(ms);
    bool yes = false;
    t->on_main([&] {
      this->update.loop();
      yes = Peek::running(this->update);
    });
    return yes;
  }
  bool until(const std::function<bool()> &ok) {
    return t->until([&] {
      bool yes = false;
      t->on_main([&] {
        this->update.loop();
        yes = ok();
      });
      return yes;
    });
  }
  // Until what runs is over.
  bool done() {
    return this->until([&] { return !Peek::running(this->update); });
  }
  // A check that somebody asked for, to its end.
  bool checked() {
    t->on_main([&] { this->update.check(); });
    return this->runs_after(0) && this->done();
  }
  void install() {
    t->on_main([&] { static_cast<UpdateEntity &>(this->update).perform(); });
  }
  void in_use(bool on) {
    t->on_main([&] { this->art.set_in_use(on); });
  }
  UpdateState state() {
    UpdateState now{};
    t->on_main([&] { now = this->update.state; });
    return now;
  }
  int percent() {
    int now = 0;
    t->on_main([&] { now = this->update.installing(); });
    return now;
  }

  // Not on the stack: a task can still run at the end of a test.
  DialUpdate &update = *new DialUpdate;
  esphome::dial_art::DialArt &art = *new esphome::dial_art::DialArt;
  std::atomic<bool> held{false}, sonos_busy{false};
  std::atomic<int> holds{0};
  bool alarm{false};
};

// Nothing of the connection is left.
inline bool clean() { return chip::http_clients == 0 && chip::connections == 0; }

}  // namespace updates
