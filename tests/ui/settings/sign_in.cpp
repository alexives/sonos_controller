// The sign-in of the settings page.
#include "device.h"

using namespace settings;

namespace {

UI_TEST(settings_sign_in) {
  Device d;
  d.start();
  CHECK(d.settings.password().size() == 12);
  CHECK(d.web.request({.url = "/api/state"}).status == 401);
  CHECK(d.web.request({.url = "/api/state", .headers = {{"Cookie", "sonos_panel=wrong"}}}).status == 401);
  auto r = d.web.request({.method = "POST", .url = "/login", .body = "password=wrong"});
  CHECK(r.status == 401 && r.header("Set-Cookie").empty());
  r = d.web.request({.method = "POST", .url = "/login", .body = "password=" + d.settings.password(), .parts = {3}});
  CHECK(r.status == 200 && r.header("Set-Cookie").find(d.cookie() + ";") == 0);
  chip::ip = chip::EXAMPLE_IP;
  chip::pass(3000);  // the page's data is made again every 2 s
  d.loop();
  r = d.web.request({.url = "/api/state", .headers = {{"Cookie", d.cookie()}}});
  CHECK(r.status == 200 && r.type == "application/json" && r.body.find("\"ip\":\"192.0.2.10\"") != std::string::npos);

  Device again(KEEP);
  again.start();
  CHECK(again.settings.password() == d.settings.password());
}

// The first request on a Dial waits for the main loop, which makes the reply.
UI_TEST(settings_dial_first_state) {
  Device d;
  d.settings.set_dial(true);
  d.start();
  auto r = d.request({.url = "/api/state", .headers = {{"Cookie", d.cookie()}}});
  CHECK(r.status == 200 && !r.body.empty() && r.body.front() == '{' && r.body.back() == '}');
}

}  // namespace
