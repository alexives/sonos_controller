// The check for a new release: a test sets what it found.
#pragma once
#include <string>

namespace esphome::update {

enum UpdateState { UPDATE_STATE_UNKNOWN, UPDATE_STATE_NO_UPDATE, UPDATE_STATE_AVAILABLE, UPDATE_STATE_INSTALLING };

struct UpdateInfo {
  std::string latest_version, release_url;
};

class UpdateEntity {
 public:
  void perform() { this->performed++; }
  UpdateState state{UPDATE_STATE_UNKNOWN};
  UpdateInfo update_info;
  int performed{0};
};

}  // namespace esphome::update
