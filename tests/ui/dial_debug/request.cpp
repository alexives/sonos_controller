// GET /ui of a development build.
#include "speakers.h"

#include "esphome/components/web_server_base/web_server_base.h"

using namespace dial;

namespace {

UI_TEST(ui_request) {
  CHECK(t->until([] { return t->shown("Kitchen + 1") == 1 && t->shown("20") == 1; }));
  auto &web = *esphome::web_server_base::global_web_server_base;
  const auto r = web.request({.url = "/ui?turn=1"});
  CHECK(r.status == 200 && r.body == "ok\n");
  CHECK(t->until([] { return t->net.get(K).volume == 22; }));
  // 240 x 16 pixels from the top, 2 bytes each.
  const auto shot = web.request({.url = "/ui?shot=0"});
  CHECK(shot.status == 200 && shot.body.size() == 240 * 16 * 2);
  CHECK(web.request({.url = "/ui?shot=999"}).status == 500);
}

}  // namespace
