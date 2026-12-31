// A small XML scanner for UPnP replies: no DOM, no validation. Element names
// are matched by local name (the part after any "prefix:").
#pragma once

#include <map>
#include <string>
#include <string_view>
#include <vector>

namespace sonos_core {

struct XmlElement {
  std::string name;                          // local name
  std::map<std::string, std::string> attrs;  // local names, values decoded
  std::string_view inner;                    // raw content between the tags

  std::string text() const;  // inner with entities decoded
  std::string attr(const std::string &name) const {
    auto it = attrs.find(name);
    return it == attrs.end() ? std::string() : it->second;
  }
};

std::string xml_unescape(std::string_view s);
std::string xml_escape(std::string_view s);

// Finds the next element with local name `name` at or after `pos` in `doc`,
// at any depth. Moves `pos` past its start tag, so a loop finds each one,
// nested ones included. Returns false when there is no more.
bool xml_find(std::string_view doc, std::string_view name, XmlElement &out, size_t &pos);

// First element with local name `name`; false if none.
bool xml_first(std::string_view doc, std::string_view name, XmlElement &out);

// Text of the first element with local name `name`; empty if none.
std::string xml_text(std::string_view doc, std::string_view name);

// The next direct child element of a fragment (for example an element's inner)
// at or after `pos`. Moves `pos` past its end tag. One at a time, because the
// attributes of all of them take far more RAM than their text.
bool xml_next_child(std::string_view fragment, XmlElement &out, size_t &pos);

// All of them.
std::vector<XmlElement> xml_children(std::string_view fragment);

}  // namespace sonos_core
