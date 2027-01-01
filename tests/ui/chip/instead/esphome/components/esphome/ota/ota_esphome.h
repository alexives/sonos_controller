// Network flash: only the password that it gets.
#pragma once
#include <string>

namespace esphome {

class ESPHomeOTAComponent {
 public:
  void set_auth_password(const std::string &password) { this->password = password; }
  std::string password;
};

}  // namespace esphome
