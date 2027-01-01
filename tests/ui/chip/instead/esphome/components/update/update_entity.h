// The check for a new release: a test sets what it found. Also the base of
// dial_update, which has its own.
#pragma once
#include <string>

namespace esphome::update {

enum UpdateState { UPDATE_STATE_UNKNOWN, UPDATE_STATE_NO_UPDATE, UPDATE_STATE_AVAILABLE, UPDATE_STATE_INSTALLING };

struct UpdateInfo {
  std::string latest_version, current_version, release_url, firmware_url, md5;
};

class UpdateEntity {
 public:
  virtual ~UpdateEntity() = default;
  void perform() { this->perform(false); }
  virtual void perform(bool force) { this->performed++; }
  virtual void check() {}
  void publish_state() { this->published++; }
  UpdateState &state = state_;
  UpdateInfo &update_info = update_info_;
  int performed{0}, published{0};

 protected:
  UpdateState state_{UPDATE_STATE_UNKNOWN};
  UpdateInfo update_info_;
};

}  // namespace esphome::update
