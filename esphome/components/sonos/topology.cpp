#include "topology.h"

#include <algorithm>
#include <iterator>
#include <utility>

#include "http.h"
#include "xml.h"

namespace sonos_core {

namespace {

// Every attribute that parse_zone_group_state() reads must be here.
const char *const KEPT_ATTRS[] = {"ID",       "Coordinator", "UUID",         "ZoneName",
                                  "Location", "Invisible",   "IsZoneBridge", "BootSeq"};

class ZoneGroupFilter {
 public:
  void operator()(std::string &piece) {
    this->out_.clear();
    for (char c : piece)
      this->add_(c);
    piece.swap(this->out_);
  }

 private:
  enum class State { TEXT, TAG, NAME, QUOTE, VALUE };

  // Collects an entity (&lt;), which can be split between two pieces.
  void add_(char c) {
    if ((c == '&' || c == '<') && !this->entity_.empty())
      this->flush_entity_();
    if (c == '&' || !this->entity_.empty()) {
      this->entity_ += c;
      if (c == ';' || this->entity_.size() > 10)
        this->flush_entity_();
      return;
    }
    this->token_(std::string(1, c));
  }
  void flush_entity_() {
    std::string e;
    e.swap(this->entity_);
    this->token_(e);
  }

  void token_(const std::string &t) {
    if (t == "<") {  // the end of the escaped value
      this->pass_();
      this->state_ = State::TEXT;
    }
    switch (this->state_) {
      case State::TEXT:
        this->out_ += t;
        if (t == "&lt;")
          this->state_ = State::TAG;
        return;
      case State::NAME:  // after a space in a tag: `held_` is the space and the name
        if (t == "=") {
          this->held_ += t;
          this->state_ = State::QUOTE;
          return;
        }
        if (t != " " && t != "\t" && t != "\r" && t != "\n" && t != "/" && t != "&gt;" && this->held_.size() < 64) {
          this->held_ += t;
          return;
        }
        this->pass_();
        this->state_ = State::TAG;
        break;
      case State::QUOTE:
        if (t == "&quot;" || t == "\"" || t == "&apos;" || t == "'") {
          const std::string name = this->held_.substr(1, this->held_.size() - 2);
          this->keep_ = std::any_of(std::begin(KEPT_ATTRS), std::end(KEPT_ATTRS),
                                    [&](const char *kept) { return name == kept; });
          if (this->keep_)
            this->out_ += this->held_ + t;
          this->held_.clear();
          this->quote_ = t;
          this->state_ = State::VALUE;
          return;
        }
        this->pass_();
        this->state_ = State::TAG;
        break;
      case State::VALUE:
        if (this->keep_)
          this->out_ += t;
        if (t == this->quote_)
          this->state_ = State::TAG;
        return;
      case State::TAG:
        break;
    }
    // In a tag, outside an attribute.
    if (t == " " || t == "\t" || t == "\r" || t == "\n") {
      this->held_ = t;
      this->state_ = State::NAME;
      return;
    }
    this->out_ += t;
    if (t == "&gt;")
      this->state_ = State::TEXT;
  }
  void pass_() {
    this->out_ += this->held_;
    this->held_.clear();
  }

  State state_ = State::TEXT;
  std::string out_, entity_, held_, quote_;
  bool keep_ = false;
};

}  // namespace

BodyFilter zone_group_filter() { return ZoneGroupFilter(); }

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
  XmlElement zg, m;
  for (size_t at = 0; xml_next_child(groups_el.inner, zg, at);) {
    if (zg.name != "ZoneGroup")
      continue;
    Group group;
    group.id = zg.attr("ID");
    group.coordinator = zg.attr("Coordinator");
    for (size_t in_group = 0; xml_next_child(zg.inner, m, in_group);) {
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
