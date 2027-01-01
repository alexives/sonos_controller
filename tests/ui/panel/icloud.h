// A shared album as iCloud serves it, for the tests of the photos. The link,
// the keys and the addresses are made up. An album page needs three kinds of
// requests: "resolve" for the link, "zone" for the posts, "query" for the
// photos of one post.
#pragma once

#include <functional>
#include <string>
#include <vector>

#include "test_web.h"

namespace icloud {

inline const std::string LINK = "https://www.icloud.com/sharedalbum/#TestAlbum";
// What a request says in its address, in the order of the requests.
inline const char *const RESOLVE = "public/records/resolve", *const ZONE = "shared/changes/zone",
                        *const QUERY = "shared/records/query";
inline const std::string HOST = "https://p99-album.example.com:443";
inline const std::string ZONE_ID = R"({"zoneName":"TestZone","ownerRecordName":"_owner"})";
inline const std::string KEY = "key+/=", KEY_IN_URL = "key%2B%2F%3D";

inline std::string resolved(const std::string &access) {
  return R"({"results":[{"shortGUID":{"value":"TestAlbum"},"zoneID":)" + ZONE_ID +
         R"(,"ownerIdentity":{"lookupInfo":{"emailAddress":"owner@example.com"}})" + access + "}]}";
}
inline std::string resolved() {
  return resolved(R"(,"anonymousPublicAccess":{"token":")" + KEY + R"(","databasePartition":")" + HOST + R"("})");
}

inline std::string joined(const std::vector<std::string> &records) {
  std::string out;
  for (const auto &r : records)
    out += (out.empty() ? "" : ",") + r;
  return "[" + out + "]";
}

inline std::string post(const std::string &name, const std::string &more = "") {
  return R"({"recordType":"CPLPost","recordName":")" + name + "\"" + more + "}";
}
// `more`: the sync token and moreComing.
inline std::string zone(const std::vector<std::string> &records, const std::string &more = "") {
  return R"({"zones":[{"zoneID":)" + ZONE_ID + R"(,"records":)" + joined(records) + more + "}]}";
}

inline std::string file(const std::string &field, const std::string &url) {
  return url.empty() ? "" : ",\"" + field + R"(":{"value":{"size":1,"downloadURL":")" + url + R"("}})";
}
// The file as uploaded, and what iCloud made of it. An empty address: no such file.
inline std::string master(const std::string &name, const std::string &type, const std::string &original,
                          const std::string &medium = "") {
  return R"({"recordType":"CPLMaster","recordName":")" + name + R"(","fields":{"itemType":{"value":")" + type + "\"}" +
         file("resOriginalRes", original) + file("resJPEGMedRes", medium) + "}}";
}
// The photo in the album, with the file of an edited one.
inline std::string asset(const std::string &master, const std::string &edited = "") {
  return R"({"recordType":"CPLAsset","recordName":"asset-)" + master +
         R"(","fields":{"masterRef":{"value":{"recordName":")" + master + "\"}}" + file("resJPEGFullRes", edited) + "}}";
}
inline std::string photos(const std::vector<std::string> &records) {
  return R"({"records":)" + joined(records) + "}";
}
// One JPEG for each address.
inline std::string jpegs(const std::vector<std::string> &urls) {
  std::vector<std::string> records;
  for (size_t i = 0; i < urls.size(); i++) {
    records.push_back(master("m" + std::to_string(i), "public.jpeg", urls[i]));
    records.push_back(asset("m" + std::to_string(i)));
  }
  return photos(records);
}

// An album with one post that has these photos.
inline void serve(chip::WebServer &web, const std::vector<std::string> &urls) {
  web.on(RESOLVE, {.body = resolved()});
  web.on(ZONE, {.body = zone({post("post-1")})});
  web.on(QUERY, {.body = jpegs(urls)});
}

}  // namespace icloud
