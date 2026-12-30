// The real Dial UI and the real Controller against fake speakers
// (../../../fake_sonos.h). No request leaves this process: the route refuses
// every address that is not a fake speaker.
#include "ui_test.h"

#include <cstdio>
#include <cstdlib>
#include <thread>

#include <unistd.h>

#include "esphome/components/lvgl/lvgl_esphome.h"
#include "esphome/components/sonos/http.h"

#include "check.h"

extern "C" void __gcov_dump();

namespace esphome::ui_test {

namespace {

// The Dial's room (default_room in dial-ui-test.yaml) and another in its group.
const std::string K = "RINCON_K", B = "RINCON_B";
const char *const PAUSE_ICON = "\U000F03E4";

UiTest *t;

int count_labels(lv_obj_t *o, const std::string &text) {
  if (lv_obj_is_hidden(o))
    return 0;
  int n = lv_obj_check_type(o, &lv_label_class) && text == lv_label_get_text(o);
  for (uint32_t i = 0; i < lv_obj_get_child_count(o); i++)
    n += count_labels(lv_obj_get_child(o, i), text);
  return n;
}

// Home with everything that the speakers report at the start.
bool home() {
  return t->until([] { return t->shown("Kitchen + 1") == 1 && t->shown("First") == 1 && t->shown("Ann") == 1; });
}

// ---- Checks ----

void test_home() {
  CHECK(home());
  CHECK(t->until([] { return t->shown("20") == 1; }));
  CHECK(t->shown(PAUSE_ICON) == 0);
  // run.py compares it with home.png.
  t->picture("home");
}

void test_tap_pauses() {
  CHECK(home());
  CHECK(t->shown(PAUSE_ICON) == 0);
  t->tap(120, 100);
  CHECK(t->until([] { return t->shown(PAUSE_ICON) == 1; }));
  CHECK(t->net.get(K).count("Pause") == 1 && t->net.get(K).state == "PAUSED_PLAYBACK");
}

void test_ring_sets_volume() {
  CHECK(home());
  CHECK(t->until([] { return t->shown("20") == 1; }));
  t->turn(1);
  // The big number over the art, and the small one at the bottom.
  CHECK(t->until([] { return t->shown("22") == 2; }));
  CHECK(t->until([] { return t->net.get(K).volume == 22; }));
  CHECK(t->net.get(K).count("SetVolume") == 1 && t->net.get(B).volume == 40);
}

const Test TESTS[] = {
    {"home", test_home},
    {"tap_pauses", test_tap_pauses},
    {"ring_sets_volume", test_ring_sets_volume},
};

}  // namespace

void UiTest::setup() {
  t = this;
  const std::string house = "Sonos_H1";
  this->net.add(K, "10.0.0.1", "Kitchen", house).volume = 20;
  this->net.add(B, "10.0.0.2", "Bath", house).coordinator = K;
  this->net.with(B, [](fake::Speaker &s) { s.volume = 40; });
  this->net.with(K, [](fake::Speaker &s) {
    s.uri = "x-rincon-queue:" + K + "#0";
    s.queue = {{"First", "Ann", "LP", "x-sonos-http:1"}};
    s.state = "PLAYING";
  });
  this->net.start();
  sonos_core::set_http_route_for_test([this](std::string &host, uint16_t &port) {
    port = this->net.port_of(host);
    host = "127.0.0.1";
    return port != 0;
  });
  auto &ctl = this->sonos_->controller();
  ctl.set_callback_host("127.0.0.1");
  ctl.set_discover_for_test([this] {
    std::vector<sonos_core::DiscoveredPlayer> out;
    for (const auto &p : this->net.alive())
      out.push_back({p.second, p.first, ""});
    return out;
  });
  std::thread([] {
    const int code = run_tests(TESTS, getenv("TEST"));
    fflush(nullptr);
    __gcov_dump();  // _exit() does not write the line counts
    _exit(code);  // the main loop and the Sonos worker still run
  }).detach();
}

void UiTest::loop() {
  std::vector<std::packaged_task<void()>> queue;
  {
    std::lock_guard<std::mutex> guard(this->lock_);
    queue.swap(this->queue_);
  }
  for (auto &task : queue)
    task();
}

void UiTest::on_main(const std::function<void()> &fn) {
  std::packaged_task<void()> task(fn);
  auto done = task.get_future();
  {
    std::lock_guard<std::mutex> guard(this->lock_);
    this->queue_.push_back(std::move(task));
  }
  done.get();
}

int UiTest::shown(const std::string &text) {
  int n = 0;
  this->on_main([&] { n = count_labels(lv_screen_active(), text); });
  return n;
}

bool UiTest::until(const std::function<bool()> &ok) {
  const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (std::chrono::steady_clock::now() < end) {
    if (ok())
      return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return false;
}

void UiTest::tap(int x, int y) {
  this->on_main([&] { this->touch_->finger(true, x, y); });
  std::this_thread::sleep_for(std::chrono::milliseconds(150));
  this->on_main([&] { this->touch_->finger(false, x, y); });
}

void UiTest::turn(int steps) {
  this->ring_at_ += steps;
  this->on_main([&] { this->ring_->publish_state(this->ring_at_); });
}

void UiTest::picture(const char *name) {
  bool ok = false;
  this->on_main([&] {
    lv_refr_now(nullptr);
    ok = this->display_->take_snapshot(name);
  });
  CHECK(ok);
}

}  // namespace esphome::ui_test
