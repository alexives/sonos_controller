// Lets a test build command only the speakers on a list. Plain C++, tested by
// tests/programs/speaker_guard.
#pragma once

#include <cstdint>
#include <functional>
#include <set>
#include <string>
#include <vector>

#include "esphome/components/sonos/controller.h"

namespace sonos_core {

class SpeakerGuard {
 public:
  // speakers: "RINCON_...@192.0.2.10,RINCON_...@192.0.2.11".
  // keep_queue: the IDs of those whose queue and source must stay, with a comma
  // between them, or "none". A fault in one of the two: no speaker is permitted.
  SpeakerGuard(const std::string &speakers, const std::string &keep_queue);

  size_t permitted() const { return this->speakers_.size(); }
  // The fault in the lists; empty if there is none.
  const std::string &error() const { return this->error_; }

  // Why this request must not go out, or an empty string. Reads are permitted
  // for every speaker. For a command that the lists permit, it first asks the
  // speaker who it is and who is in its group: an address can move to another
  // speaker, and a command to a group changes all of its rooms.
  std::string check(const std::string &host, uint16_t port, const std::string &method, const std::string &path,
                    const Headers &headers, const std::string &body) const;

  // Before the controller starts. `refused` gets a line for each refusal, on
  // the thread that made the request.
  void install(Controller &controller, std::function<void(const std::string &)> refused) const;

 private:
  struct Listed {
    std::string uuid, ip;
  };
  bool parse_(const std::string &speakers, const std::string &keep_queue);
  bool listed_(const std::string &uuid) const;
  std::string check_command_(const std::string &host, uint16_t port, const std::string &path, const Headers &headers,
                             const std::string &body) const;
  // Whether every room in the group of `uuid` is on the list.
  bool group_listed_(const Topology &t, const std::string &uuid) const;

  std::vector<Listed> speakers_;
  std::set<std::string> keep_queue_;
  std::string error_;
};

}  // namespace sonos_core
