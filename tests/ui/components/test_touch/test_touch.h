#pragma once

#include "esphome/components/touchscreen/touchscreen.h"

namespace esphome::test_touch {

class TestTouch : public touchscreen::Touchscreen {
 public:
  void setup() override {
    this->x_raw_max_ = this->display_->get_native_width();
    this->y_raw_max_ = this->display_->get_native_height();
  }
  void finger(bool down, int x, int y) {
    this->down_ = down;
    this->x_ = x;
    this->y_ = y;
  }

 protected:
  void update_touches() override {
    if (this->down_)
      this->add_raw_touch_position_(0, this->x_, this->y_);
  }
  bool down_{false};
  int x_{0}, y_{0};
};

}  // namespace esphome::test_touch
