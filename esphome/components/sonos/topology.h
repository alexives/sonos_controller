// Group layout from ZoneGroupTopology GetZoneGroupState.
#pragma once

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
};

struct Topology {
  std::vector<Room> rooms;  // visible rooms only
  std::vector<Group> groups;
  std::vector<std::string> hidden;  // uuids hidden by the SoCo rules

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

}  // namespace sonos_core
