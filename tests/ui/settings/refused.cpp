// Who gets what: each address, with and without a sign-in.
#include "device.h"

#include "esphome/components/ota/ota_backend_factory.h"

using namespace settings;
using esphome::ota::test_ota;

namespace {

// Cookies that are no sign-in, for a device with this token.
std::vector<std::string> bad_cookies(const std::string &token) {
  std::string other = token;
  other.back() = other.back() == 'a' ? 'b' : 'a';
  return {"",
          "sonos_panel=",
          "sonos_panel=" + other,
          "sonos_panel=" + token.substr(0, token.size() - 1),
          "sonos_panel=" + token + "a",
          "xsonos_panel=" + token,
          "other=" + token,
          token};
}

bool is_sign_in_page(const Device::Reply &r) {
  return has(r.body, "action=\"/login\"") && !has(r.body, "/api/state");
}

UI_TEST(settings_refused_without_sign_in) {
  Device d;
  d.start();
  const std::string password = d.settings.password(), token = d.settings.token();
  chip::ip = chip::EXAMPLE_IP;
  d.state();
  for (const auto &cookie : bad_cookies(token)) {
    auto ask = [&](const std::string &method, const std::string &url, const std::string &body = "") {
      return d.web.request({.method = method, .url = url, .headers = {{"Cookie", cookie}}, .body = body});
    };
    auto r = ask("GET", "/");
    CHECK(r.status == 200 && is_sign_in_page(r) && r.header("Set-Cookie").empty());
    for (const char *url : {"/api/state", "/api/log"}) {
      r = ask("GET", url);
      CHECK(r.status == 401 && r.body == "Sign in first.");
    }
    r = ask("POST", "/api/set", "k=return_timeout&v=999");
    CHECK(r.status == 401 && r.body == "Sign in first.");
    r = ask("POST", "/api/password", "current=" + password + "&next=madeup-pass-1");
    CHECK(r.status == 401 && r.body == "Sign in first.");
    CHECK(ask("POST", "/api/firmware", "k=1").status == 0);  // not taken at all
    d.loop();
    CHECK(d.settings.return_timeout_s() == 60);
    CHECK(d.settings.password() == password && d.settings.token() == token);
  }
}

UI_TEST(settings_signed_in_addresses) {
  Device d;
  d.start();
  chip::ip = chip::EXAMPLE_IP;
  d.state();
  auto r = d.get("/");
  CHECK(r.status == 200 && r.type == "text/html; charset=utf-8" && r.header("Cache-Control") == "no-store");
  CHECK(has(r.body, "/api/state") && !has(r.body, "action=\"/login\""));
  r = d.get("/api/state");
  CHECK(r.status == 200 && r.header("Cache-Control") == "no-store" && has(r.body, "\"rooms\":["));
  r = d.get("/api/log");
  CHECK(r.status == 200 && r.type == "text/plain; charset=utf-8");

  // Other cookies around the right one, also an old one of the same name.
  for (const std::string &cookie : {"a=1; " + d.cookie(), d.cookie() + "; b=2", "sonos_panel=old; " + d.cookie(),
                                    "a=1;" + d.cookie()}) {
    r = d.web.request({.url = "/api/log", .headers = {{"Cookie", cookie}}});
    CHECK(r.status == 200);
  }

  // Sign out: the browser forgets the cookie. It needs no sign-in.
  r = d.web.request({.url = "/logout"});
  CHECK(r.status == 200 && r.header("Set-Cookie") == "sonos_panel=; Path=/; Max-Age=0");
  CHECK(has(r.body, "url=/"));

  // Nothing else is taken.
  for (const char *url : {"/api", "/api/state/", "/api/set", "/api/password", "/api/firmware", "/login", "/ui",
                          "/index.html"})
    CHECK(d.get(url).status == 0);
  for (const char *url : {"/", "/api/state", "/api/log", "/logout", "/api", "/ui"})
    CHECK(d.post(url, "a=1").status == 0);
  CHECK(d.web.request({.method = "OPTIONS", .url = "/api/set", .headers = {{"Cookie", d.cookie()}}}).status == 0);

  // A page of another site cannot act for the browser.
  r = d.web.request({.method = "POST",
                     .url = "/api/set",
                     .headers = {{"Cookie", d.cookie()}, {"Host", "192.0.2.10"}, {"Origin", "http://example.com"}},
                     .body = "k=return_timeout&v=999"});
  d.loop();
  CHECK(r.status == 403 && d.settings.return_timeout_s() == 60);
}

UI_TEST(settings_password_and_code) {
  Device d;
  d.start();
  const std::string password = d.settings.password();
  // A password that is almost right, and none.
  for (const std::string &body : {std::string(), std::string("password="), "password=" + password + "a",
                                  "password=" + password.substr(1), "other=" + password}) {
    const uint32_t before = chip::slept_ms;
    auto r = d.web.request({.method = "POST", .url = "/login", .body = body});
    CHECK(r.status == 401 && r.header("Set-Cookie").empty() && is_sign_in_page(r));
    CHECK(has(r.body, "That password is wrong.") && !has(r.body, "%ERROR%") && has(r.body, "Sonos panel"));
    CHECK(chip::slept_ms - before >= 1000);  // slows guessing
  }
  auto r = d.web.request({.method = "POST", .url = "/login", .body = "password=" + password});
  CHECK(r.status == 200 && r.header("Set-Cookie") ==
                              d.cookie() + "; Path=/; Max-Age=31536000; HttpOnly; SameSite=Strict");

  // The code of the QR picture.
  r = d.web.request({.url = "/?token=" + d.settings.token()});
  CHECK(r.status == 200 && r.header("Set-Cookie").find(d.cookie() + ";") == 0);
  for (const std::string &code : {std::string(), std::string("old"), d.settings.token() + "a", password}) {
    r = d.web.request({.url = "/?token=" + code});
    CHECK(r.status == 401 && r.header("Set-Cookie").empty() && has(r.body, "out of date"));
  }
  // The code signs in on "/" only.
  CHECK(d.web.request({.url = "/api/state?token=" + d.settings.token()}).status == 401);

  r = d.web.request({.url = "/"});
  CHECK(r.status == 200 && !has(r.body, "wrong") && has(r.body, "<h1>Sonos panel"));
}

UI_TEST(settings_dial_sign_in_page) {
  Device d;
  d.settings.set_dial(true);
  d.start();
  auto r = d.web.request({.url = "/"});
  CHECK(has(r.body, "<h1>Sonos Dial") && has(r.body, "Sonos Dial: sign in") && has(r.body, "swipe up"));
  CHECK(!has(r.body, "Sonos panel") && !has(r.body, "Tap the gear"));
}

// The setup WiFi with no home WiFi: the setup page has the address.
UI_TEST(settings_setup_wifi) {
  Device d;
  d.start();
  auto wifi = [](bool ap, bool connected) {
    t->on_main([=] {
      esphome::wifi::global_wifi_component->ap_active = ap;
      esphome::wifi::global_wifi_component->connected = connected;
    });
  };
  wifi(true, false);
  for (const char *url : {"/", "/api/state", "/api/log", "/logout"})
    CHECK(d.get(url).status == 0);
  for (const char *url : {"/login", "/api/set", "/api/password", "/api/firmware"})
    CHECK(d.post(url, "a=1").status == 0);
  for (auto state : {std::pair{true, true}, std::pair{false, false}, std::pair{false, true}}) {
    wifi(state.first, state.second);
    CHECK(d.get("/").status == 200);
  }
}

// The server takes requests from the first run of the main loop on.
UI_TEST(settings_handler_after_setup) {
  Device d;
  d.settings.set_base(&d.web);
  t->on_main([&d] { d.settings.setup(); });
  CHECK(d.web.request({.url = "/"}).status == 0);
  d.loop();
  CHECK(d.web.request({.url = "/"}).status == 200);
}

// A body that is no form, to an address that is not the upload: the flash
// stays as it was, signed in or not.
UI_TEST(settings_only_the_upload_writes) {
  Device d;
  d.start();
  for (const char *url : {"/login", "/api/set", "/api/password"})
    for (const std::string &cookie : {std::string(), d.cookie()}) {
      auto r = d.web.request({.method = "POST",
                              .url = url,
                              .headers = {{"Cookie", cookie}},
                              .type = "application/octet-stream",
                              .body = std::string(3000, 'x')});
      CHECK(r.status != 0);
      CHECK(test_ota.image.empty() && test_ota.size == 0 && test_ota.done == 0);
    }
  auto r = d.web.request(
      {.method = "POST", .url = "/api/firmware", .type = "application/octet-stream", .body = std::string(3000, 'x')});
  CHECK(r.status == 0 && test_ota.image.empty() && test_ota.done == 0);
}

}  // namespace
