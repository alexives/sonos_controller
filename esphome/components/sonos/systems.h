// The Sonos systems (households) that the controller knows: two at most.
#pragma once

#include <array>
#include <cstdint>
#include <string>
#include <vector>

namespace sonos_core {

// One of the two places for a system. The first system of each type (S1, S2)
// takes one and keeps it, also while it is not there. Another one of the same
// type is ignored.
struct SonosSystem {
  // The settings page saves these.
  std::string household;  // empty: the place is free
  int type = 0;           // 1 or 2 for S1 and S2; 0: not known yet
  bool on = true;
  std::vector<std::string> speakers;  // some uuids: a factory reset gives the same speakers a new household
  uint32_t forgotten = 0;             // system_hash() of the one that the user took out of this place; 0: none
  int rooms = 0;                      // the last count
  std::vector<std::string> names;     // of the first two rooms

  // Not saved.
  bool here = false;        // it answered in the last search
  bool other_seen = false;  // another system of this type is there, and is ignored
  bool too_many = false;    // off, and on it would be over ControllerConfig::max_rooms

  // Whether the saved part differs in more than the count and the names, which
  // change when a speaker loses its power.
  bool must_save(const SonosSystem &o) const {
    return this->household != o.household || this->type != o.type || this->on != o.on ||
           this->speakers != o.speakers || this->forgotten != o.forgotten;
  }
};
constexpr size_t SYSTEM_SPEAKERS = 4;
using SonosSystems = std::array<SonosSystem, 2>;

uint32_t system_hash(const std::string &household);  // never 0

// A room for the choice on the settings page.
struct RoomChoice {
  std::string uuid;
  std::string label;
};
struct RoomChoices {
  std::vector<RoomChoice> rooms;  // by label
  int more = 0;                   // these did not fit in the RAM
  bool known = false;             // false: the list is not read yet
};

// What a device with little RAM gives up, in this order. The room that it
// follows, and its group, are not in it.
enum class GiveUp : uint8_t {
  NOTHING,
  ALBUM_ART,
  FAVORITE_ART,
  FAVORITES,     // the list has what fits
  OTHER_SYSTEM,  // the names of its rooms
  ROOM_CHOICE,
  GROUP_ROOMS,  // the rooms of the group, but not their number
};

// All limits for that in one place. Free RAM below `free`, or no block of
// `block`, before a full read: one step is given up.
struct RamLimits {
  static constexpr size_t BLOCK = 8 * 1024;   // and 1 KB: memory_free()
  static constexpr size_t FREE = 16 * 1024;   // and 8 KB
  static constexpr int RETRY_MS = 1000;       // after a step, the read is tried again
  static constexpr int PICTURE_MS = 40000;    // a picture that loads is waited for, but not longer
  static constexpr int BACK_MS = 60000;       // after this time a step comes back
  static constexpr int BACK_MAX_MS = 600000;  // twice as long each time that it did not last
};

}  // namespace sonos_core
