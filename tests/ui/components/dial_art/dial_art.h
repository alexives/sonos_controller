// Test version: the public calls of dial_art that sonos_dial_ui.cpp uses, and
// pictures that a test gives (SIZE x SIZE, RGB565) on the main loop:
//   dial_art::global_dial_art->set_picture(url, pixels);
#pragma once

#include <atomic>
#include <cstdint>
#include <functional>
#include <map>
#include <string>
#include <vector>

#include "esphome/components/lvgl/lvgl_esphome.h"
#include "esphome/core/component.h"

namespace esphome::dial_art {

class DialArt;
inline DialArt *global_dial_art = nullptr;

class DialArt : public Component {
 public:
  static constexpr int SIZE = 96;

  DialArt() { global_dial_art = this; }

  // ---- For a test ----
  // What the UI asked for last.
  std::string home_url;
  std::vector<std::string> favorite_urls;
  bool in_use{false}, home_off{false};
  std::atomic<bool> loads{false};  // as if a download runs
  std::function<bool(bool)> hold;

  // The picture of a url. A favorite can have one at once; the home art gets
  // it when it is asked for, or now.
  void set_picture(const std::string &url, std::vector<uint16_t> pixels) {
    Picture &p = this->pictures_[url];
    p.pixels = std::move(pixels);
    p.pixels.resize(SIZE * SIZE);
    p.dsc = {};
    p.dsc.header.magic = LV_IMAGE_HEADER_MAGIC;
    p.dsc.header.cf = LV_COLOR_FORMAT_RGB565;
    p.dsc.header.w = p.dsc.header.h = SIZE;
    p.dsc.header.stride = SIZE * sizeof(uint16_t);
    p.dsc.data_size = p.pixels.size() * sizeof(uint16_t);
    p.dsc.data = reinterpret_cast<const uint8_t *>(p.pixels.data());
    for (auto &cb : this->callbacks_)
      cb();
  }

  // ---- For the UI ----
  void set_home(const std::string &url) { this->home_url = url; }
  const lv_image_dsc_t *home() const { return this->home_off ? nullptr : this->favorite(this->home_url); }
  void set_home_off(bool off) { this->home_off = off; }
  bool loading() const { return this->loads; }
  void set_favorites(std::vector<std::string> urls) { this->favorite_urls = std::move(urls); }
  const lv_image_dsc_t *favorite(const std::string &url) const {
    auto it = this->pictures_.find(url);
    return url.empty() || it == this->pictures_.end() ? nullptr : &it->second.dsc;
  }
  void set_in_use(bool on) { this->in_use = on; }
  void set_hold(std::function<bool(bool)> hold) { this->hold = std::move(hold); }
  void add_on_change_callback(std::function<void()> cb) { this->callbacks_.push_back(std::move(cb)); }

 protected:
  struct Picture {
    std::vector<uint16_t> pixels;
    lv_image_dsc_t dsc;
  };
  std::map<std::string, Picture> pictures_;
  std::vector<std::function<void()>> callbacks_;
};

}  // namespace esphome::dial_art
