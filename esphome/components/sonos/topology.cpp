#include "topology.h"

#include "http.h"
#include "xml.h"

namespace sonos_core {

const Room *Topology::room(const std::string &uuid) const {
  for (const auto &r : this->rooms)
    if (r.uuid == uuid)
      return &r;
  return nullptr;
}

const Group *Topology::group_of(const std::string &uuid) const {
  for (const auto &g : this->groups)
    for (const auto &m : g.members)
      if (m == uuid)
        return &g;
  return nullptr;
}

bool parse_zone_group_state(const std::string &xml, Topology &out) {
  out = Topology{};
  XmlElement groups_el;
  if (!xml_first(xml, "ZoneGroups", groups_el))
    return false;
  for (const auto &zg : xml_children(groups_el.inner)) {
    if (zg.name != "ZoneGroup")
      continue;
    Group group;
    group.id = zg.attr("ID");
    group.coordinator = zg.attr("Coordinator");
    for (const auto &m : xml_children(zg.inner)) {
      if (m.name != "ZoneGroupMember")
        continue;
      Room room;
      room.uuid = m.attr("UUID");
      room.name = m.attr("ZoneName");
      room.group_id = group.id;
      room.coordinator = group.coordinator;
      room.boot_seq = m.attr("BootSeq");
      std::string host, path;
      uint16_t port;
      if (parse_url(m.attr("Location"), host, port, path))
        room.ip = host;
      for (const auto &sat : xml_children(m.inner)) {
        if (sat.name == "Satellite") {
          room.satellites.push_back(sat.attr("UUID"));
          out.hidden.push_back(sat.attr("UUID"));
        }
      }
      if (m.attr("Invisible") == "1" || m.attr("IsZoneBridge") == "1") {
        out.hidden.push_back(room.uuid);
        continue;
      }
      if (room.uuid == group.coordinator)
        group.members.insert(group.members.begin(), room.uuid);
      else
        group.members.push_back(room.uuid);
      out.rooms.push_back(std::move(room));
    }
    if (!group.members.empty())
      out.groups.push_back(std::move(group));
  }
  return true;
}

}  // namespace sonos_core
