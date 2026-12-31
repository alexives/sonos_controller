// GET /ui of a development build.
#include "speakers.h"

#include "esphome/components/web_server_base/web_server_base.h"

using namespace panel;

namespace {

UI_TEST(ui_request) {
  CHECK(panel::home());
  auto &web = *esphome::web_server_base::global_web_server_base;
  // Page 1 is Groups. A row opens with a tap on it.
  const auto r = web.request({.url = "/ui?page=1"});
  CHECK(r.status == 200 && r.body == "ok\n");
  CHECK(see("Office") && t->shown("Group all") == 0);
  web.request({.url = "/ui?row=0"});
  CHECK(see("Group all"));
  CHECK(web.request({.method = "POST", .url = "/ui"}).status == 0);
}

}  // namespace
