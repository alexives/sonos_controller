// The firmware upload.
#include "device.h"

#include "esphome/components/ota/ota_backend_factory.h"

using namespace settings;
using esphome::ota::test_ota;
using esphome::ota::TestOta;

namespace {

std::string image(size_t size) {
  std::string out;
  for (size_t i = 0; i < size; i++)
    out += static_cast<char>(i * 7);
  return out;
}

Device::Reply upload(Device &d, const std::string &body, std::vector<size_t> parts = {},
                     size_t stop_after = SIZE_MAX) {
  return d.web.request({.method = "POST",
                        .url = "/api/firmware",
                        .headers = {{"Cookie", d.cookie()}},
                        .type = "application/octet-stream",
                        .body = body,
                        .parts = std::move(parts),
                        .stop_after = stop_after});
}

// Lets the main loop apply what the request left, and the restart come.
void settle(Device &d) {
  d.loop();
  chip::pass(600);
  t->on_main([] {});
  t->on_main([] {});
}

UI_TEST(settings_upload) {
  Device d;
  d.start();
  const std::string file = image(5000);
  auto r = upload(d, file, {1, 100, 7});
  CHECK(r.status == 200 && r.body == "ok");
  CHECK(test_ota.image == file && test_ota.size == file.size() && test_ota.done == 1 && test_ota.aborts == 0);
  d.loop();
  CHECK(chip::restarts == 0);  // the reply goes out first
  settle(d);
  CHECK(t->until([] { return chip::restarts == 1; }));

  // A second request with no file does not count the first one again.
  r = upload(d, "");
  CHECK(r.status == 400 && has(r.body, "did not take that file"));
}

UI_TEST(settings_upload_fails) {
  Device d;
  d.start();
  const std::string file = image(5000);
  const struct {
    TestOta::Fail step;
    int done, aborts;
  } cases[] = {{TestOta::BEGIN, 0, 0}, {TestOta::WRITE, 0, 1}, {TestOta::END, 1, 1}};
  for (const auto &c : cases) {
    test_ota.fail = c.step;
    test_ota.done = test_ota.aborts = 0;
    auto r = upload(d, file, {100});
    CHECK(r.status == 400 && has(r.body, "did not take that file"));
    CHECK(test_ota.done == c.done && test_ota.aborts == c.aborts);
    if (c.step == TestOta::WRITE)
      CHECK(test_ota.image == file.substr(0, 100));  // nothing after the failure
    if (c.step == TestOta::BEGIN)
      CHECK(test_ota.image.empty());
    settle(d);
    CHECK(chip::restarts == 0);
  }
  // The next one works.
  test_ota.fail = TestOta::NOTHING;
  CHECK(upload(d, file).status == 200 && test_ota.image == file);
}

UI_TEST(settings_upload_cut_off) {
  Device d;
  d.start();
  const std::string file = image(5000);
  auto r = upload(d, file, {1000, 1000}, 2000);
  CHECK(r.status == 400);
  CHECK(test_ota.image == file.substr(0, 2000) && test_ota.done == 0 && test_ota.aborts == 0);
  settle(d);
  CHECK(chip::restarts == 0);
  // The half file does not count as an upload.
  r = upload(d, "");
  CHECK(r.status == 400 && test_ota.aborts == 1 && test_ota.done == 0);
  settle(d);
  CHECK(chip::restarts == 0);

  // The next upload ends the one that was cut off.
  upload(d, file, {}, 100);
  test_ota.aborts = 0;
  CHECK(upload(d, file).status == 200);
  CHECK(test_ota.aborts == 1 && test_ota.image == file && test_ota.done == 1);
}

// A form is no firmware file, and neither is nothing.
UI_TEST(settings_upload_no_file) {
  Device d;
  d.start();
  auto r = d.post("/api/firmware", "a=1");
  CHECK(r.status == 400 && test_ota.size == 0 && test_ota.image.empty());
  CHECK(upload(d, "").status == 400);
  CHECK(d.post("/api/set", "k=a&v=" + std::string(2000, 'x')).status == 400);  // a form over 1 KB
  settle(d);
  CHECK(chip::restarts == 0);
}

}  // namespace
