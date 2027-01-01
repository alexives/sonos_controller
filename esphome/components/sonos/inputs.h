// Which inputs a speaker has, from its device description.
#pragma once

#include <cstdint>
#include <string>

#include "http.h"

namespace sonos_core {

// For the two questions about inputs. They go to speakers that nobody controls
// now, and a command waits as long as they do.
constexpr int INPUT_TIMEOUT_MS = 2000;

struct InputsFound {
  std::string uuid;  // of the speaker that answered
  std::string room;
  bool line_in = false;  // the service AudioIn; it does not say that something is connected
  bool tv = false;       // the service HTControl
};

// Reads a device description (10 KB) while it arrives and keeps none of it.
class InputsReader {
 public:
  void add(const std::string &piece);
  bool complete() const { return this->complete_; }  // the end arrived: a service that is not in it is not there

  InputsFound found;

 private:
  void end_tag_();

  bool in_tag_ = false, in_list_ = false, complete_ = false;
  std::string tag_;   // the one that is read
  std::string text_;  // since the last one
};

bool read_inputs(const std::string &ip, InputsFound &out, std::string *error = nullptr);

// What the controller keeps for each speaker that it asks: small, because a
// device with one room on its screen asks the others too.
struct InputCheck {
  uint32_t uuid = 0;  // hashes
  uint32_t household = 0;
  uint32_t boot = 0;
  uint32_t ip = 0;  // as in_addr
  int64_t due = 0;  // the next question
  uint8_t tries = 0;         // with no answer
  bool listed = true;        // it is a room in the last room list
  bool silent = false;       // it said goodbye, or did not answer the last question
  bool has_input = false;    // it has an entry in State::inputs, or had no room there
  bool left_out = false;     // no room: not enough RAM
  bool refused = false;      // it takes no subscription for the events of the line-in
};

// A player in a room list, for InputCheck.
struct ListedPlayer {
  uint32_t uuid, boot, ip;
  bool visible;
};

}  // namespace sonos_core
