// What the Panel writes to its log.
#pragma once

#include <mutex>
#include <string>

#include "esphome/components/logger/logger.h"

#include "speakers.h"

namespace panel {

// Everything from its start on. Never delete one: the logger has no way to
// take it back.
class Log {
 public:
  Log() {
    t->on_main([this] {
      esphome::logger::global_logger->add_log_callback(
          this, [](void *self, uint8_t level, const char *tag, const char *message, size_t len) {
            auto *log = static_cast<Log *>(self);
            std::lock_guard<std::mutex> guard(log->lock_);
            log->text_.append(message, len).append("\n");
          });
    });
  }
  int count(const std::string &part) {
    std::lock_guard<std::mutex> guard(this->lock_);
    int n = 0;
    for (size_t at = 0; (at = this->text_.find(part, at)) != std::string::npos; at += part.size())
      n++;
    return n;
  }

 private:
  std::mutex lock_;
  std::string text_;
};

}  // namespace panel
