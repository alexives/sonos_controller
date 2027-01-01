// Group layout from ZoneGroupTopology GetZoneGroupState.
#pragma once

#include <functional>
#include <memory>
#include <string>
#include <vector>

#include "http.h"

namespace sonos_core {

struct Room {
  std::string uuid;  // RINCON_...
  std::string name;
  std::string ip;
  std::string group_id;
  std::string coordinator;               // uuid of the group coordinator
  std::string boot_seq;                  // changes when the speaker restarts
  std::vector<std::string> satellites;   // uuids of bonded surrounds and Subs
  bool is_coordinator() const { return this->uuid == this->coordinator; }
};

struct Group {
  std::string id;
  std::string coordinator;
  std::vector<std::string> members;  // visible room uuids, coordinator first
  int more = 0;  // RoomListReader: visible rooms of the group that are not in `members`
};

struct Topology {
  std::vector<Room> rooms;  // visible rooms only
  std::vector<Group> groups;
  std::vector<std::string> hidden;  // uuids hidden by the SoCo rules
  int type = 0;                     // 1 or 2 for S1 and S2; 0: the list does not say it

  const Room *room(const std::string &uuid) const;
  const Group *group_of(const std::string &uuid) const;
};

// Parses the ZoneGroupState value (decoded XML, either with or without the
// <ZoneGroupState> wrapper). Rules (as SoCo): <Satellite> elements are
// bonded surrounds and Subs and are hidden; members with Invisible="1"
// (the second speaker of a stereo pair) or IsZoneBridge="1" are hidden.
bool parse_zone_group_state(const std::string &xml, Topology &out);

// For the body of a GetZoneGroupState reply or a ZoneGroupTopology event,
// where the ZoneGroupState value is escaped (&lt;ZoneGroup ...). Drops the
// attributes that parse_zone_group_state() does not read: most of the list,
// which is too large for the RAM of the Dial with 32 speakers. Text that does
// not look like such an attribute passes unchanged.
BodyFilter zone_group_filter();

// The same for another list: keeps only the attributes in `kept`, which ends
// with nullptr.
BodyFilter attr_filter(const char *const *kept);

// Reads the room list while it arrives and keeps only the group of one room, so
// that it takes the same RAM in a home of any size. For the same bodies as
// zone_group_filter().
class RoomListReader {
 public:
  struct Options {
    std::string room;  // uuid; empty: no group is kept
    // Keep only the room and the coordinator of its group; Group::more counts
    // the others. For a chip that is short of RAM.
    bool few = false;
    std::function<bool(const std::string &uuid)> hidden;  // not counted in Group::more
    // Gets every player of the list. `visible`: it is a room.
    std::function<void(const Room &, bool visible)> each;
  };

  explicit RoomListReader(Options options);
  // The filter that reads a body. Of the body, only what comes before
  // the list is left after it: all of an error, for the SOAP parser.
  static BodyFilter filter(std::shared_ptr<RoomListReader> reader);

  bool complete() const { return this->complete_; }  // the end of the list arrived
  Topology list;     // the group of the room, or nothing
  // The room itself, or the visible room that it is bonded to (the other half
  // of a stereo pair, the main speaker of a home theater set). Empty: it is not
  // in the list, or the list does not say clearly to which it belongs.
  std::string host;
  int visible_rooms = 0;

 private:
  void add_(const std::string &piece);
  void tag_(std::string tag);
  void end_member_();
  void end_group_();

  Options options_;
  bool in_list_ = false, complete_ = false;
  std::string text_;  // not read yet
  Group group_;
  std::vector<Room> rooms_;  // of this group
  std::string host_, map_;
  Room room_;  // the member that is read
  bool visible_ = false, has_room_ = false;
  std::string map_of_room_;
};

}  // namespace sonos_core
