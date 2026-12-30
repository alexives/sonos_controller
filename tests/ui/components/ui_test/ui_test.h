#pragma once

#include <functional>
#include <future>
#include <mutex>
#include <string>
#include <vector>

#include "esphome/components/binary_sensor/binary_sensor.h"
#include "esphome/components/sensor/sensor.h"
#include "esphome/components/snapshot/snapshot.h"
#include "esphome/components/sonos/sonos_component.h"
#include "esphome/components/test_touch/test_touch.h"
#include "esphome/core/component.h"

#include "fake_sonos.h"

namespace esphome::ui_test {

// The checks run on their own thread, so that they can wait while the main
// loop runs the UI. What touches the UI goes through on_main().
class UiTest : public Component {
 public:
  void setup() override;
  void loop() override;
  // Before the Sonos component starts its worker.
  float get_setup_priority() const override { return setup_priority::HARDWARE; }

  void set_sonos(sonos::SonosComponent *s) { this->sonos_ = s; }
  void set_display(snapshot::Snapshot *d) { this->display_ = d; }
  void set_touch(test_touch::TestTouch *t) { this->touch_ = t; }
  void set_ring(sensor::Sensor *r) { this->ring_ = r; }
  void set_press(binary_sensor::BinarySensor *b) { this->press_ = b; }

  // ---- Test thread ----
  // Runs `fn` on the main loop and waits for it.
  void on_main(const std::function<void()> &fn);
  // How many labels with this text show now.
  int shown(const std::string &text);
  // Waits until `ok` is true; false after 10 s.
  bool until(const std::function<bool()> &ok);
  void tap(int x, int y);
  void turn(int steps);
  void picture(const char *name);

  fake::Network net;

 protected:
  sonos::SonosComponent *sonos_{nullptr};
  snapshot::Snapshot *display_{nullptr};
  test_touch::TestTouch *touch_{nullptr};
  sensor::Sensor *ring_{nullptr};
  binary_sensor::BinarySensor *press_{nullptr};
  int ring_at_{0};

  std::mutex lock_;
  std::vector<std::packaged_task<void()>> queue_;
};

}  // namespace esphome::ui_test
