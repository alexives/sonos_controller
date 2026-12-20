#include "didl.h"

#include "xml.h"

namespace sonos_core {

namespace {

void fill(const XmlElement &el, DidlItem &item) {
  item.id = el.attr("id");
  item.parent_id = el.attr("parentID");
  for (const auto &c : xml_children(el.inner)) {
    if (c.name == "title")
      item.title = c.text();
    else if (c.name == "class")
      item.upnp_class = c.text();
    else if (c.name == "res") {
      item.uri = c.text();
      item.protocol_info = c.attr("protocolInfo");
    } else if (c.name == "resMD")
      item.res_md = c.text();
    else if (c.name == "albumArtURI")
      item.album_art = c.text();
    else if (c.name == "description")
      item.description = c.text();
    else if (c.name == "type")
      item.type = c.text();
    else if (c.name == "creator")
      item.creator = c.text();
    else if (c.name == "album")
      item.album = c.text();
    else if (c.name == "streamContent")
      item.stream_content = c.text();
    else if (c.name == "radioShowMd")
      item.radio_show = c.text();
  }
}

}  // namespace

std::vector<DidlItem> parse_didl(const std::string &didl) {
  std::vector<DidlItem> out;
  XmlElement root;
  std::string_view body = didl;
  if (xml_first(didl, "DIDL-Lite", root))
    body = root.inner;
  for (const auto &el : xml_children(body)) {
    if (el.name != "item" && el.name != "container")
      continue;
    DidlItem item;
    fill(el, item);
    out.push_back(std::move(item));
  }
  return out;
}

bool favorite_plays_direct(const DidlItem &fav) {
  const std::string &u = fav.uri;
  auto starts = [&u](const char *p) { return u.rfind(p, 0) == 0; };
  if (starts("x-sonosapi-stream:") || starts("x-sonosapi-radio:") || starts("x-rincon-mp3radio:") ||
      starts("aac:") || starts("hls-radio:") || starts("x-sonosapi-hls:") || starts("x-rincon-stream:") ||
      starts("x-sonos-htastream:") || starts("x-sonosapi-hls-static:"))
    return true;
  // Audiobooks: the target item's class.
  return fav.res_md.find("object.item.audioItem.audioBook") != std::string::npos ||
         fav.res_md.find("object.item.audioItem.audioBroadcast") != std::string::npos;
}

}  // namespace sonos_core
