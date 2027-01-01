// A download ends in a known time, and what waits for it can go on at once.
#include "art.h"

#include <mutex>
#include <thread>

#include "esphome/components/logger/logger.h"
#include "esphome/core/hal.h"

using namespace art;

namespace {

// real time: not looked at yet
using Clock = std::chrono::steady_clock;

const std::string PLAIN = "http://10.0.0.1/a.png", SECURE = "https://pictures.example/a.png";
constexpr uint32_t MINUTE = 60 * 1000;

// The Sonos task, as set_hold() has it: when it was stopped and when it could
// go on.
struct Hold {
  explicit Hold(Device &d) {
    d.on_main([&] {
      d.art.set_hold([this](bool yes) {
        if (yes) {
          this->ons++;
          this->on = !this->busy;
          return !this->busy;
        }
        this->ended = Clock::now();
        this->on = false;
        this->offs++;
        return true;
      });
    });
  }
  std::atomic<bool> on{false}, busy{false};
  std::atomic<int> ons{0}, offs{0};
  Clock::time_point ended;
};

// One byte every 20 ms, without an end.
chip::WebReply drops(const std::string &start) {
  return {.part = 1, .part_delay_ms = 20, .raw = start + std::string(100000, 'x')};
}
const std::string OK = "HTTP/1.1 200 OK\r\n";
// The headers, the body, and a line with the size of a chunk, which gives no
// data while it comes.
std::vector<chip::WebReply> slow_ones() {
  return {drops(OK + "X-Long: "), drops(OK + "Content-Length: 90000\r\n\r\n\x89PNG\r\n\x1a\n"),
          drops(OK + "Transfer-Encoding: chunked\r\n\r\n1;")};
}

// The download of `url` runs and holds the Sonos task; then somebody uses the
// Dial. How long the Sonos task still waits, in ms.
int after_a_press(Device &d, Hold &hold, const std::function<bool()> &started) {
  CHECK(d.until([&] { return hold.on && started(); }));
  // real time: not looked at yet
  std::this_thread::sleep_for(std::chrono::milliseconds(300));
  CHECK(hold.on);
  const auto from = Clock::now();
  d.in_use(true);
  CHECK(d.until([&] { return !hold.on; }));
  return std::chrono::duration_cast<std::chrono::milliseconds>(hold.ended - from).count();
}

UI_TEST(art_slow_server_has_a_limit) {
  for (const std::string &url : {PLAIN, SECURE}) {
    for (const chip::WebReply &reply : slow_ones()) {
      chip::WebServer web;
      web.on("a.png", reply);
      Device d;
      Hold hold(d);
      d.favorites({url});
      CHECK(d.until([&] { return hold.on && web.count("a.png") == 1; }));
      const uint32_t from = esphome::millis();
      CHECK(d.soon([&] { return !hold.on && !Peek::running(d.art); }));
      const uint32_t ms = esphome::millis() - from;
      CHECK(ms > 55000 && ms < 65000);
      CHECK(!d.has(url) && chip::http_clients == 0 && chip::connections == 0);
      // As with any picture that does not load.
      d.later(2 * MINUTE);
      CHECK(web.count("a.png") == 1);
    }
  }
}

// The limit is for all of it: a redirect does not start it again.
UI_TEST(art_slow_redirect_has_the_same_limit) {
  const std::string first = "http://10.0.0.1/first", second = "http://10.0.0.1/second";
  chip::WebServer web;
  web.on("/first", {.part = 1, .part_delay_ms = 20,
                    .raw = "HTTP/1.1 302 Found\r\nLocation: " + second + "\r\nContent-Length: 0\r\nX-Long: " +
                           std::string(300, 'x') + "\r\n\r\n"});
  web.on("/second", slow_ones()[1]);
  Device d;
  Hold hold(d);
  d.favorites({first});
  CHECK(d.until([&] { return hold.on && web.count("/first") == 1; }));
  const uint32_t from = esphome::millis();
  CHECK(d.soon([&] { return esphome::millis() - from > 40000; }));
  CHECK(web.count("/second") == 0);
  CHECK(d.until([&] { return hold.on && web.count("/second") == 1; }));
  CHECK(d.soon([&] { return !hold.on && !Peek::running(d.art); }));
  const uint32_t ms = esphome::millis() - from;
  CHECK(ms > 55000 && ms < 65000);
  CHECK(!d.has(first) && chip::http_clients == 0 && chip::connections == 0);
}

UI_TEST(art_press_ends_a_slow_download) {
  for (const std::string &url : {PLAIN, SECURE}) {
    std::vector<chip::WebReply> replies = slow_ones();
    replies.push_back({.body = picture(0x00FF00).body, .stop_after = 20000, .hang = true});  // it says no more
    for (const chip::WebReply &reply : replies) {
      chip::WebServer web;
      web.on("a.png", reply);
      Device d;
      Hold hold(d);
      d.favorites({url});
      CHECK(after_a_press(d, hold, [&] { return web.count("a.png") == 1; }) < 500);
      CHECK(d.until([&] { return !Peek::running(d.art); }));
      CHECK(chip::http_clients == 0 && chip::connections == 0);
      CHECK(hold.ons == 1 && hold.offs == 1);
    }
  }
}

// The same while the two agree on the keys, before any HTTP.
UI_TEST(art_press_ends_a_tls_start) {
  chip::WebServer web;
  web.on("a.png", picture(0x00FF00));
  chip::tls_waits = true;
  Device d;
  Hold hold(d);
  d.favorites({SECURE});
  CHECK(after_a_press(d, hold, [] { return chip::connections == 2; }) < 500);
  CHECK(d.until([&] { return !Peek::running(d.art); }));
  CHECK(chip::http_clients == 0 && chip::connections == 0);
  chip::tls_waits = false;
  d.in_use(false);
  CHECK(d.soon([&] { return d.art.favorite(SECURE) != nullptr; }));
  CHECK(web.count("a.png") == 1);
}

// The lookup of a name cannot be stopped, so nothing waits for it.
UI_TEST(art_lookup_holds_nothing) {
  chip::WebServer web;
  web.on("a.png", picture(0x00FF00));
  Device d;
  Hold hold(d);
  std::atomic<int> lookups{0}, held{0};
  std::atomic<bool> go{false};
  chip::on_lookup = [&] {
    held += hold.on;
    lookups++;
    while (!go)
      // real time: a lookup that hangs until the test ends it
      std::this_thread::sleep_for(std::chrono::milliseconds(5));
  };
  d.favorites({SECURE});
  CHECK(d.until([&] { return lookups == 1; }));
  d.in_use(true);
  go = true;
  CHECK(d.until([&] { return !Peek::running(d.art); }));
  CHECK(hold.ons == 0 && web.requests().empty());
  d.in_use(false);
  CHECK(d.soon([&] { return d.art.favorite(SECURE) != nullptr; }));
  CHECK(lookups == 2 && held == 0 && hold.ons == 1 && hold.offs == 1);
}

// Each erase of the flash takes a while: a press waits for one of them.
UI_TEST(art_press_ends_a_save) {
  chip::WebServer web;
  web.on("a.png", picture(0x00FF00));
  Device d;
  std::atomic<int> erases{0};
  chip::flash.on_erase = [&] {
    if (++erases == 2)
      d.in_use(true);
  };
  d.favorites({PLAIN});
  CHECK(d.done(web, PLAIN));
  CHECK(erases == 2 && !d.has(PLAIN) && d.changes == 0);
  d.in_use(false);
  CHECK(d.soon([&] { return d.art.favorite(PLAIN) != nullptr; }));
  CHECK(erases == 7 && pixel(d.art.favorite(PLAIN), 48, 48) == GREEN);
}

// The Sonos task has much to do: the picture is not a bad one, and gets its
// next try after a minute.
UI_TEST(art_busy_is_no_bad_picture) {
  chip::WebServer web;
  web.on("a.png", picture(0x00FF00));
  Device d;
  Hold hold(d);
  hold.busy = true;
  d.favorites({PLAIN, SECURE});
  CHECK(d.soon([&] { return hold.ons == 1 && !Peek::running(d.art); }));
  d.later(MINUTE - 10000);
  CHECK(hold.ons == 1);  // also not for the other one
  d.later(10000);
  CHECK(d.until([&] { return hold.ons == 2 && !Peek::running(d.art); }));
  CHECK(web.requests().empty() && hold.offs == 0);
  hold.busy = false;
  d.later(MINUTE);
  CHECK(d.soon([&] { return d.art.favorite(PLAIN) != nullptr && d.art.favorite(SECURE) != nullptr; }));
}

// The home art has three more tries, each after a longer wait.
UI_TEST(art_home_again) {
  chip::WebServer web;
  web.on("a.png", {.status = 503});
  web.on("b.png", {.status = 503});
  Device d;
  d.home(PLAIN);
  CHECK(d.until([&] { return web.count("a.png") == 1 && !Peek::running(d.art); }));
  int n = 1;
  for (const uint32_t wait : {MINUTE / 2, 2 * MINUTE, 10 * MINUTE}) {
    d.later(wait - 5000);
    CHECK(web.count("a.png") == n);
    chip::pass(5000);
    n++;
    CHECK(d.until([&] { return web.count("a.png") == n && !Peek::running(d.art); }));
  }
  d.later(60 * MINUTE);
  CHECK(web.count("a.png") == 4 && d.art.home() == nullptr && d.changes == 0);
  // Another song has its own tries, and the first one again too.
  const std::string other = "http://10.0.0.1/b.png";
  d.home(other);
  CHECK(d.until([&] { return web.count("b.png") == 1 && !Peek::running(d.art); }));
  web.on("b.png", picture(0x00FF00));
  d.later(MINUTE / 2);
  CHECK(d.until([&] { return d.art.home() != nullptr; }));
  CHECK(pixel(d.art.home(), 48, 48) == GREEN && web.count("b.png") == 2);
  d.later(60 * MINUTE);
  CHECK(web.count("b.png") == 2);
}

// Nothing plays any more: no more tries.
UI_TEST(art_home_again_not_without_a_song) {
  chip::WebServer web;
  web.on("a.png", {.status = 503});
  Device d;
  d.home(PLAIN);
  CHECK(d.until([&] { return web.count("a.png") == 1 && !Peek::running(d.art); }));
  d.home("");
  d.later(60 * MINUTE);
  CHECK(web.requests().size() == 1);
}

// While the home art waits for its next try, the favorites load.
UI_TEST(art_home_again_does_not_stop_favorites) {
  chip::WebServer web;
  web.on("a.png", {.status = 503});
  web.on("b.png", picture(0x00FF00));
  Device d;
  d.home(PLAIN);
  CHECK(d.until([&] { return web.count("a.png") == 1 && !Peek::running(d.art); }));
  d.favorites({"http://10.0.0.1/b.png"});
  CHECK(d.until([&] { return d.art.favorite("http://10.0.0.1/b.png") != nullptr; }));
  CHECK(web.count("a.png") == 1);
}

// TLS and a decoder do not fit in RAM together, also when only the redirect
// leads to HTTPS: the file goes to flash, and the connection ends first.
UI_TEST(art_redirect_to_https) {
  chip::WebServer web;
  web.on(PLAIN, {.status = 302, .headers = {{"Location", SECURE}}});
  web.on(SECURE, picture(0x00FF00));
  std::atomic<int> reads{0}, open{0};
  chip::flash.on_read = [&] {
    reads++;
    open += chip::http_clients + chip::connections;
  };
  Device d;
  Hold hold(d);
  d.favorites({PLAIN});
  CHECK(d.done(web, SECURE));
  CHECK(pixel(d.art.favorite(PLAIN), 48, 48) == GREEN && reads > 0 && open == 0);
  // The second server is looked up without the hold.
  CHECK(hold.ons == 2 && hold.offs == 2 && !hold.on);
  // The home art goes the same way.
  reads = 0;
  d.home(PLAIN);
  CHECK(d.soon([&] { return d.art.home() != nullptr; }));
  CHECK(reads > 0 && open == 0 && hold.ons == 2);
}

// Each step of a connection can fail. It ends at once, gives everything back,
// and the picture loads the next time.
UI_TEST(art_connection_fails) {
  const std::vector<std::pair<std::string, std::function<void(bool)>>> faults = {
      {PLAIN, [](bool on) { chip::connections_left = on ? 0 : -1; }},
      {SECURE, [](bool on) { chip::connections_left = on ? 1 : -1; }},
      {PLAIN, [](bool on) { chip::no_http_client = on; }},
      {PLAIN, [](bool on) { chip::refused = on; }},
      {SECURE, [](bool on) { chip::tls_fault = on ? chip::TLS_HANDSHAKE : chip::TLS_NO_FAULT; }},
      {SECURE, [](bool on) { chip::tls_fault = on ? chip::TLS_WRITE : chip::TLS_NO_FAULT; }},
      {SECURE, [](bool on) { chip::tls_fault = on ? chip::TLS_READ : chip::TLS_NO_FAULT; }},
  };
  for (const auto &[url, fault] : faults) {
    chip::flash.bytes.assign(chip::flash.bytes.size(), 0xFF);
    chip::WebServer web;
    web.on("a.png", picture(0x00FF00));
    Device d;
    Hold hold(d);
    fault(true);
    const auto from = Clock::now();
    d.favorites({url});
    CHECK(d.until([&] { return hold.offs == 1 && !Peek::running(d.art); }));
    CHECK(Clock::now() - from < std::chrono::seconds(2));
    CHECK(!d.has(url) && chip::http_clients == 0 && chip::connections == 0);
    fault(false);
    d.later(60 * MINUTE);
    CHECK(d.soon([&] { return d.art.favorite(url) != nullptr; }));
  }
}

UI_TEST(art_redirect_from_https) {
  chip::WebServer web;
  web.on("/path", {.status = 302, .headers = {{"Location", "/a.png?x=1"}}});
  web.on("/plain", {.status = 302, .headers = {{"Location", PLAIN}}});
  web.on("/port", {.status = 302, .headers = {{"location", "https://pictures.example:8443/a.png"}}});
  web.on("/a.png", picture(0x00FF00));
  Device d;
  const std::string base = "https://pictures.example";
  d.favorites({base + "/path", base + "/port", base + "/plain"});
  CHECK(d.done(web, "/plain"));
  CHECK(d.has(base + "/path") && d.has(base + "/port"));
  CHECK(web.count(base + "/a.png?x=1") == 1 && web.count(base + ":8443/a.png") == 1);
  // Not without TLS after a start with it.
  d.later(2 * MINUTE);
  CHECK(!d.has(base + "/plain") && web.count(PLAIN) == 0);
}

UI_TEST(art_address) {
  using esphome::dial_art::Address;
  using esphome::dial_art::parse_address;
  const std::vector<std::pair<std::string, std::string>> good = {
      {"http://10.0.0.1:1400/getaa?s=1&u=x%20y", "http://10.0.0.1:1400/getaa?s=1&u=x%20y"},
      {"HTTPS://Pictures.example", "https://Pictures.example/"},
      {"https://pictures.example:443/a", "https://pictures.example/a"},
      {"http://a-b.example:65535?x=1", "http://a-b.example:65535/?x=1"},
      {"http://user:secret@host/a@b:c", "http://host/a@b:c"},
      {"http://host/a?b#part?c", "http://host/a?b"},
      {"http://host#part/x", "http://host/"},
  };
  for (const auto &[in, out] : good) {
    Address a;
    CHECK(parse_address(in, a) && a.url() == out);
  }
  for (const std::string bad :
       {"", "http:/", "http://", "https://", "http:///a", "http://:80/", "http://host:/", "http://host:0/",
        "http://host:65536/", "http://host:123456/", "http://host:8x/", "http://host:80:80/", "http://ho st/",
        "http://host/a b", "http://host/a\n", "http://host/\xC3\xA9", "http://ho%73t/", "http://[::1]/", "ftp://host/a",
        "x-sonos-art:7", "/getaa", "//host/a",
        // ESP-IDF takes no host name with this either.
        "http://a_b.example/"}) {
    Address a;
    CHECK(!parse_address(bad, a));
  }
}

// The log says which server and why, and nothing more of an address: it can
// have a password or a token.
UI_TEST(art_log_has_no_address) {
  static std::mutex lock;
  static std::string log;
  t->on_main([] {
    esphome::logger::global_logger->add_log_callback(nullptr, [](void *, uint8_t, const char *, const char *text, size_t n) {
      std::lock_guard<std::mutex> guard(lock);
      log.append(text, n).append("\n");
    });
  });
  const auto has = [&](const std::string &text) {
    std::lock_guard<std::mutex> guard(lock);
    return log.find(text) != std::string::npos;
  };
  chip::WebServer web;
  web.on("/secret1", {.status = 404});
  web.on("/secret2", {.status = 302, .headers = {{"Location", "http://other.example/secret3"}}});
  Device d;
  d.favorites({"http://secret4:secret5@one.example:81/secret1?secret6", "https://two.example/secret2",
               "http://three.example/secret7 secret8", "secret9"});
  CHECK(d.soon([&] { return has("(two.example)") && has("(no server)"); }));
  d.later(MINUTE);
  CHECK(has("failed after") && has("HTTP 404 (one.example)") && has("a redirect that it does not follow (two.example)"));
  CHECK(!has("secret") && !has("other.example"));
}

}  // namespace
