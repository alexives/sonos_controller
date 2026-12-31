// GET /ui of a development build: one photo in place of the album.
#include "speakers.h"

#include "esphome/components/web_server_base/web_server_base.h"

#include "chip.h"
#include "pictures.h"
#include "test_web.h"

using namespace panel;

namespace {

std::string ui(const std::string &query) {
  return esphome::web_server_base::global_web_server_base->request({.url = "/ui?" + query}).body;
}

UI_TEST(ui_photo) {
  chip::WebServer web;
  web.on("photo.example.com/1.jpg", {.type = "image/jpeg", .body = pictures::jpeg(48, 80, 0x2040C0)});
  CHECK(panel::home());
  // No photo yet: nothing to open.
  ui("saver=1");
  CHECK(t->quiet() && t->shown("AM") == 0);
  ui("photo=http://photo.example.com/1.jpg");
  CHECK(t->until([&] {
    ui("saver=1");
    return t->shown("AM") == 1;
  }));
  CHECK(see("9:41") && web.count("photo.example.com/1.jpg") == 1);
  ui("saver=0");
  CHECK(gone("AM") && see("Groups"));
  ui("saver=1");
  CHECK(see("AM"));
  // An empty one ends it, and there is no photo any more.
  ui("photo=");
  CHECK(gone("AM"));
  ui("saver=1");
  CHECK(t->quiet() && t->shown("AM") == 0);
}

}  // namespace
