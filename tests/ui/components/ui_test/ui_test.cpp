// The real UI and the real Controller against fake speakers
// (../../../fake_sonos.h). The route refuses every address that is not a fake
// speaker, and run.py's container has no network for the rest (album art).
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

int count_labels(lv_obj_t *o, const std::string &text) {
  if (lv_obj_is_hidden(o))
    return 0;
  int n = lv_obj_check_type(o, &lv_label_class) && text == lv_label_get_text(o);
  for (uint32_t i = 0; i < lv_obj_get_child_count(o); i++)
    n += count_labels(lv_obj_get_child(o, i), text);
  return n;
}

// The center of the first label with this text that shows.
bool find_label(lv_obj_t *o, const std::string &text, lv_point_t &at) {
  if (lv_obj_is_hidden(o))
    return false;
  if (lv_obj_check_type(o, &lv_label_class) && text == lv_label_get_text(o)) {
    lv_area_t a;
    lv_obj_get_coords(o, &a);
    at = {(a.x1 + a.x2) / 2, (a.y1 + a.y2) / 2};
    return true;
  }
  for (uint32_t i = 0; i < lv_obj_get_child_count(o); i++)
    if (find_label(lv_obj_get_child(o, i), text, at))
      return true;
  return false;
}

struct FileTest : Test {
  const char *file;
};

std::vector<FileTest> &all_tests() {
  static std::vector<FileTest> tests;
  return tests;
}

}  // namespace

UiTest *t;

AddTest::AddTest(const char *file, const Test &test) { all_tests().push_back({test, file}); }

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
      printf("test %s\n", test.name);
    fflush(nullptr);
    _exit(0);
  }
  tests.erase(std::remove_if(tests.begin(), tests.end(), [&](const FileTest &f) { return strcmp(f.name, one) != 0; }),
              tests.end());
  add_speakers(this->net);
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
    const int code = run_tests(all_tests(), getenv("TEST"));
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
  this->on_main([&] { n = count_labels(lv_screen_active(), text) + count_labels(lv_layer_top(), text); });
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

bool UiTest::tap(const std::string &text) {
  lv_point_t at;
  bool found = false;
  this->on_main([&] {
    lv_obj_update_layout(lv_screen_active());
    found = find_label(lv_layer_top(), text, at) || find_label(lv_screen_active(), text, at);
  });
  if (found)
    this->tap(at.x, at.y);
  return found;
}

void UiTest::drag(int x0, int y0, int x1, int y1) {
  const int steps = 10;
  for (int i = 0; i <= steps; i++) {
    this->on_main([&] { this->touch_->finger(true, x0 + (x1 - x0) * i / steps, y0 + (y1 - y0) * i / steps); });
    std::this_thread::sleep_for(std::chrono::milliseconds(40));
  }
  this->on_main([&] { this->touch_->finger(false, x1, y1); });
}

void UiTest::set_time(time_t now) { wall_time = now; }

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
