// The real UI and the real Controller against fake speakers
// (../../../fake_sonos.h). The route refuses every address that is not a fake
// speaker, and run.py's container has no network. What the UI loads from the
// web comes from the server of a test (chip/test_web.h), or fails.
#include "ui_test.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <thread>

#include <unistd.h>

#include "esphome/components/lvgl/lvgl_esphome.h"
#include "esphome/components/sonos/http.h"

#include "check.h"
#include "chip.h"

extern "C" void __gcov_dump();

// Replaces the one of the C library, so that a picture with a clock is always
// the same: Thursday 2026-01-15, 09:41 UTC.
static std::atomic<time_t> wall_time{1768470060};
extern "C" time_t time(time_t *out) noexcept {
  const time_t now = wall_time;
  if (out != nullptr)
    *out = now;
  return now;
}

namespace esphome::ui_test {

namespace {

int count_labels(lv_obj_t *o, const std::string &text, bool part = false) {
  if (lv_obj_is_hidden(o))
    return 0;
  int n = 0;
  if (lv_obj_check_type(o, &lv_label_class))
    n = part ? strstr(lv_label_get_text(o), text.c_str()) != nullptr : text == lv_label_get_text(o);
  for (uint32_t i = 0; i < lv_obj_get_child_count(o); i++)
    n += count_labels(lv_obj_get_child(o, i), text, part);
  return n;
}

// The centers of the labels with this text that a finger can reach.
void find_labels(lv_obj_t *o, const std::string &text, std::vector<Point> &out) {
  if (!lv_obj_is_visible(o))
    return;
  if (lv_obj_check_type(o, &lv_label_class) && text == lv_label_get_text(o)) {
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    out.push_back({(a.x1 + a.x2) / 2, (a.y1 + a.y2) / 2});
  }
  for (uint32_t i = 0; i < lv_obj_get_child_count(o); i++)
    find_labels(lv_obj_get_child(o, i), text, out);
}

struct FileTest : Test {
  const char *file;
  void (*before)();
  std::string id() const { return std::string(this->file) + ":" + this->name; }
};

std::vector<FileTest> &all_tests() {
  static std::vector<FileTest> tests;
  return tests;
}

}  // namespace

UiTest *t;

AddTest::AddTest(const char *file, const Test &test, void (*before)()) {
  all_tests().push_back({test, file, before});
}

void UiTest::setup() {
  t = this;
  auto &tests = all_tests();
  // The order of the files, and in each file from top to bottom.
  std::stable_sort(tests.begin(), tests.end(),
                   [](const FileTest &a, const FileTest &b) { return strcmp(a.file, b.file) < 0; });
  // run.py asks for the names, then runs the program again for each test, so
  // that no test sees what another one left.
  const char *one = getenv("UI_TEST");
  if (one == nullptr) {
    for (const auto &test : tests)
      printf("test %s\n", test.id().c_str());
    fflush(nullptr);
    _exit(0);
  }
  tests.erase(std::remove_if(tests.begin(), tests.end(), [&](const FileTest &f) { return f.id() != one; }),
              tests.end());
  add_speakers(this->net);
  for (const auto &test : tests)
    if (test.before != nullptr)
      test.before();
  this->net.start();
  sonos_core::set_http_route_for_test([this](std::string &host, uint16_t &port) {
    port = this->net.port_of(host);
    host = "127.0.0.1";
    return port != 0;
  });
  // Any free port: run.py runs several tests at the same time.
  this->sonos_->set_event_port(0);
  auto &ctl = this->sonos_->controller();
  ctl.set_callback_host("127.0.0.1");
  ctl.set_discover_for_test([this] {
    std::vector<sonos_core::DiscoveredPlayer> out;
    for (const auto &p : this->net.alive())
      out.push_back({p.second, p.first, ""});
    return out;
  });
  std::thread([] {
    t->on_main([] {});  // until every component is set up
    const int code = run_tests(all_tests(), getenv("TEST"));
    fflush(nullptr);
    __gcov_dump();  // _exit() does not write the line counts
    _exit(code);  // the main loop and the Sonos worker still run
  }).detach();
}

void UiTest::loop() {
  this->passes_++;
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
  this->on_main([&] { n = count_labels(lv_screen_active(), text) + count_labels(lv_layer_top(), text); });
  return n;
}

int UiTest::shown_part(const std::string &text) {
  int n = 0;
  this->on_main([&] { n = count_labels(lv_screen_active(), text, true) + count_labels(lv_layer_top(), text, true); });
  return n;
}

// real time: the long limit of a wait for an event
bool UiTest::until(const std::function<bool()> &ok) {
  if (g_fail != 0)
    return ok();
  const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(10);
  while (std::chrono::steady_clock::now() < end) {
    if (ok())
      return true;
    std::this_thread::sleep_for(std::chrono::milliseconds(10));
  }
  return false;
}

bool UiTest::quiet() {
  size_t subscriptions = 0;
  int still = 0;
  return this->until([&] {
    // real time: not looked at yet
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    const size_t now = this->net.subscriptions();
    still = now != 0 && now == subscriptions && this->net.idle() ? still + 1 : 0;
    subscriptions = now;
    return still == 15;
  });
}

void UiTest::hold(int x, int y, int ms) {
  this->on_main([&] { this->touch_->finger(true, x, y); });
  // real time: how long the finger stays down
  std::this_thread::sleep_for(std::chrono::milliseconds(ms));
  this->on_main([&] { this->touch_->finger(false, x, y); });
}

std::vector<Point> UiTest::find(const std::string &text) {
  std::vector<Point> out;
  this->on_main([&] {
    lv_obj_update_layout(lv_screen_active());
    find_labels(lv_layer_top(), text, out);
    find_labels(lv_screen_active(), text, out);
  });
  return out;
}

bool UiTest::tap(const std::string &text) {
  auto at = this->find(text);
  const bool still = this->until([&] {
    const auto before = at;
    // real time: looks again until the label stands still
    std::this_thread::sleep_for(std::chrono::milliseconds(50));
    at = this->find(text);
    return at.empty() || (!before.empty() && at[0].x == before[0].x && at[0].y == before[0].y);
  });
  if (at.empty() || !still)
    return false;
  this->tap(at[0].x, at[0].y);
  return true;
}

void UiTest::drag(int x0, int y0, int x1, int y1) {
  const int steps = 10;
  for (int i = 0; i <= steps; i++) {
    this->on_main([&] { this->touch_->finger(true, x0 + (x1 - x0) * i / steps, y0 + (y1 - y0) * i / steps); });
    // real time: a finger that moves
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
  }
  this->on_main([&] { this->touch_->finger(false, x1, y1); });
}

void UiTest::set_time(time_t now) { wall_time = now; }

void UiTest::advance(uint32_t ms) { chip::pass(ms); }

void UiTest::turn(int steps) {
  this->ring_at_ += steps;
  this->on_main([&] { this->ring_->publish_state(this->ring_at_); });
}

void UiTest::press() {
  this->on_main([&] {
    // As at boot: the first state of a sensor tells nobody.
    this->press_->publish_state(false);
    this->press_->publish_state(true);
    this->press_->publish_state(false);
  });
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
