// DIDL-Lite items: favorites, track metadata, alarm programs.
#pragma once

#include <string>
#include <vector>

namespace sonos_core {

struct DidlItem {
  std::string id;
  std::string parent_id;
  std::string title;
  std::string upnp_class;
  std::string uri;        // <res>, may be empty (Sonos "shortcut" favorites)
  std::string protocol_info;
  std::string res_md;     // <r:resMD>, decoded DIDL of the target item
  std::string album_art;  // <upnp:albumArtURI>, absolute or a path on port 1400
  std::string description;  // <r:description>, e.g. the service name
  std::string type;         // <r:type>, e.g. "instantPlay", "shortcut"
  std::string creator;      // <dc:creator>
  std::string album;        // <upnp:album>
  std::string stream_content;  // <r:streamContent>, radio "now playing"
  std::string radio_show;      // <r:radioShowMd>
};

// Parses every <item> and <container> in a decoded DIDL-Lite document.
std::vector<DidlItem> parse_didl(const std::string &didl);

// Favorite play method (as Home Assistant): radio, line-in and audiobooks
// play the URI directly; everything else goes through the queue.
bool favorite_plays_direct(const DidlItem &fav);

}  // namespace sonos_core
