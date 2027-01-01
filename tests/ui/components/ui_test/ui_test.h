#pragma once

#include <atomic>
#include <ctime>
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

#include "check.h"
#include "fake_sonos.h"

namespace esphome::ui_test {

struct Point {
  int x, y;
};

// The checks run on their own thread, so that they can wait while the main
// loop runs the UI. What touches the UI goes through on_main().
class UiTest : public Component {
 public:
  void setup() override;
  void loop() override;
  // Before the Sonos component starts its worker, and before a component that
  // asks for the controller: that makes it, with the event port of then.
  float get_setup_priority() const override { return setup_priority::HARDWARE + 1; }

  void set_sonos(sonos::SonosComponent *s) { this->sonos_ = s; }
  void set_display(snapshot::Snapshot *d) { this->display_ = d; }
  void set_touch(test_touch::TestTouch *t) { this->touch_ = t; }
  void set_ring(sensor::Sensor *r) { this->ring_ = r; }
  void set_press(binary_sensor::BinarySensor *b) { this->press_ = b; }

  // ---- Test thread ----
  // Runs `fn` on the main loop and waits for it.
  void on_main(const std::function<void()> &fn);
  // The real Sonos component, for a component that the test makes.
  sonos::SonosComponent *sonos() { return this->sonos_; }
  // How many labels with this text show now.
  int shown(const std::string &text);
  // The same for labels with this text in them.
  int shown_part(const std::string &text);
  // Waits until `ok` is true; false after 10 s. After a failed CHECK it looks
  // only once: a broken home screen fails every test, and all their waits
  // together would pass the time limit of CI.
  bool until(const std::function<bool()> &ok);
  // Waits until the first events of the speakers are over: each one redraws
  // the screen, and would hide that a later one does not.
  bool quiet();
  void tap(int x, int y) { this->hold(x, y, 150); }
  void hold(int x, int y, int ms);
  // Where the labels with this text are, of those on the screen now. Unlike
  // shown(), not the ones that a scroll would bring in.
  std::vector<Point> find(const std::string &text);
  // Taps the first of them once it stands still (a list can still scroll);
  // false when there is none.
  bool tap(const std::string &text);
  void drag(int x0, int y0, int x1, int y1);
  // The clock on the wall. It stands still, also for the UI.
  void set_time(time_t now);
  // Moves millis() forward, also for LVGL: with no touch in that time, the UI
  // does what it does when it is left alone. The same as chip::pass().
  void advance(uint32_t ms);
  void turn(int steps);
  // A push of the ring.
  void press();
  void picture(const char *name);
  // How often the main loop ran.
  uint32_t passes() const { return this->passes_; }

  fake::Network net;

 protected:
  sonos::SonosComponent *sonos_{nullptr};
  snapshot::Snapshot *display_{nullptr};
  test_touch::TestTouch *touch_{nullptr};
  sensor::Sensor *ring_{nullptr};
  binary_sensor::BinarySensor *press_{nullptr};
  int ring_at_{0};
  std::atomic<uint32_t> passes_{0};

  std::mutex lock_;
  std::vector<std::packaged_task<void()>> queue_;
};

// The component, for the tests.
extern UiTest *t;

// Each device has its own: the speakers at the start.
void add_speakers(fake::Network &net);

struct AddTest {
  // `before` runs before the components set up, but for the first ones: for
  // what a component reads only then.
  AddTest(const char *file, const Test &test, void (*before)() = nullptr);
};

// A test in a folder of one of the builds (../../*-test.yaml): UI_TEST(name) { ... }. No list to add it to.
#define UI_TEST(name) UI_TEST_QUARANTINED(name, "")
// The same, with a function that prepares the start of the device.
#define UI_TEST_WITH_START(name, before) \
  void test_##name(); \
  const esphome::ui_test::AddTest add_##name{__FILE__, {#name, test_##name, ""}, before}; \
  void test_##name()
// It fails because of a fault that is not fixed yet: only TEST=<name> runs it.
#define UI_TEST_QUARANTINED(name, fault) \
  void test_##name(); \
  const esphome::ui_test::AddTest add_##name{__FILE__, {#name, test_##name, fault}}; \
  void test_##name()

}  // namespace esphome::ui_test
