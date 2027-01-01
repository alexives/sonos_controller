// The test versions themselves: a test that uses them must be able to trust
// what they do.
#include "esphome/components/ui_test/ui_test.h"
#include "esphome/core/application.h"
#include "esphome/core/hal.h"
#include "esphome/core/preferences.h"

#include <esp_http_client.h>
#include <esp_partition.h>

#include "chip.h"
#include "test_web.h"

using chip::WebReply;
using esphome::ui_test::t;

namespace {

struct Got {
  int opened, status = 0, last = 0;
  bool complete = false;
  std::string body;
};

// Reads all of it in pieces of 7 bytes.
Got get(const std::string &url) {
  esp_http_client_config_t cfg{};
  cfg.url = url.c_str();
  auto *client = esp_http_client_init(&cfg);
  Got got{esp_http_client_open(client, 0)};
  if (got.opened == ESP_OK) {
    esp_http_client_fetch_headers(client);
    got.status = esp_http_client_get_status_code(client);
    char buf[7];
    while ((got.last = esp_http_client_read(client, buf, sizeof buf)) > 0)
      got.body.append(buf, got.last);
    got.complete = esp_http_client_is_complete_data_received(client);
  }
  esp_http_client_cleanup(client);
  return got;
}

UI_TEST(chip_clock) {
  const uint32_t before = esphome::millis();
  const uint64_t before_64 = esphome::millis_64();
  bool rang = false;
  t->on_main([&] { esphome::App.scheduler.set_timeout(t, "chip_clock", 3600 * 1000, [&] { rang = true; }); });
  CHECK(!rang);
  chip::pass(3600 * 1000);
  CHECK(esphome::millis() - before >= 3600 * 1000 && esphome::millis_64() - before_64 >= 3600 * 1000);
  CHECK(t->until([&] { return rang; }));
}

// Without the wrap, this ends the program.
UI_TEST(chip_restart) {
  t->on_main([] { esphome::App.safe_reboot(); });
  CHECK(chip::restarts == 1);
}

UI_TEST(chip_preferences) {
  struct Large {
    char text[1000];
  } in{"kept"}, out{};
  auto pref = esphome::global_preferences->make_preference<Large>(1, true);
  CHECK(!pref.load(&out));
  CHECK(pref.save(&in) && pref.load(&out) && std::string(out.text) == "kept");
  chip::nvs.full = true;
  CHECK(!pref.save(&in));
}

UI_TEST(chip_flash) {
  const auto *part = esp_partition_find_first(ESP_PARTITION_TYPE_DATA, ESP_PARTITION_SUBTYPE_ANY, "dial_art");
  CHECK(part != nullptr && part->size == 2104 * 1024);
  uint8_t value = 0x0F;
  CHECK(esp_partition_write(part, 4096, &value, 1) == ESP_OK);
  value = 0xF1;
  // Only an erase sets a bit again.
  CHECK(esp_partition_write(part, 4096, &value, 1) == ESP_OK && chip::flash.bytes[4096] == 0x01);
  CHECK(esp_partition_erase_range(part, 4096, 4096) == ESP_OK && chip::flash.bytes[4096] == 0xFF);
  CHECK(esp_partition_erase_range(part, 100, 4096) != ESP_OK);
  CHECK(esp_partition_write(part, part->size - 1, "ab", 2) != ESP_OK);
}

UI_TEST(chip_http_client) {
  CHECK(get("https://photos.example/a").opened == ESP_ERR_HTTP_CONNECT);  // no server
  chip::WebServer web;
  web.on("/", {.body = "all of the text"});
  web.on("/chunks", {.body = "all of the text", .framing = WebReply::CHUNKED, .part = 4, .part_delay_ms = 1});
  web.on("/close", {.body = "all of the text", .framing = WebReply::UNTIL_CLOSE});
  web.on("/none", {.status = 404});
  for (const char *path : {"a", "chunks", "close"}) {
    const Got got = get(std::string("https://photos.example/") + path);
    CHECK(got.status == 200 && got.body == "all of the text" && got.complete && got.last == 0);
  }
  CHECK(get("http://photos.example/none").status == 404);
  const auto asked = web.requests();
  CHECK(asked.size() == 4 && asked[0].url == "https://photos.example/a" && asked[0].method == "GET");
  CHECK(asked[3].url == "http://photos.example/none");
}

UI_TEST(chip_http_client_cut) {
  chip::WebServer web;
  web.on("/length", {.body = "all of the text", .stop_after = 6});
  web.on("/chunks", {.body = "all of the text", .framing = WebReply::CHUNKED, .stop_after = 6});
  for (const char *path : {"length", "chunks"}) {
    const Got got = get(std::string("http://photos.example/") + path);
    CHECK(got.body == "all of" && !got.complete && got.last == ESP_FAIL);
  }
  chip::http_timeout_ms = 50;
  web.on("/hang", {.body = "all of the text", .stop_after = 6, .hang = true});
  const Got got = get("http://photos.example/hang");
  CHECK(got.body == "all of" && !got.complete && got.last == -ESP_ERR_HTTP_EAGAIN);
}

}  // namespace
