#pragma once

#include <atomic>
#include <mutex>
#include <string>
#include <vector>

#include "esphome/core/helpers.h"

namespace esphome::sonos_ui {

/// A string in PSRAM: plain malloc on this board uses internal RAM only.
using PString = std::basic_string<char, std::char_traits<char>, RAMAllocator<char>>;
using PStringList = std::vector<PString>;

/// Lists the photos of a public iCloud shared album ("Public Website" on), in its own task.
///
/// Calls, as the album web page makes them (found 2026-12-19, unofficial):
/// 1. POST ckdatabasews.icloud.com/.../public/records/resolve {"shortGUIDs":[{"value":<token>}]}
///    → zoneID + anonymousPublicAccess {token, databasePartition}.
/// 2. POST <partition>/.../shared/changes/zone?remapEnums=true&publicAccessAuthToken=<t> → CPLPost records.
/// 3. POST <partition>/.../shared/records/query, recordType CPLAssetAndMasterInPost per post
///    → CPLMaster/CPLAsset records with downloadURLs (valid for 15 minutes, measured 2026-12-31).
class AlbumFetcher {
 public:
  /// Starts a fetch in a new task. Returns false if one is still running.
  bool start(const std::string &link);
  bool busy() const { return this->busy_.load(); }
  /// After a fetch: true and the results once, then false until the next fetch ends.
  bool take(PStringList &urls, std::string &error);

 protected:
  static void task_(void *arg);
  void run_();
  bool post_(const std::string &url, const std::string &body, PString &reply);

  std::string link_;
  std::atomic<bool> busy_{false};
  std::mutex lock_;
  bool done_{false};
  PStringList urls_;
  std::string error_;
};

/// The album token of a link such as https://www.icloud.com/sharedalbum/#B0... or
/// https://photos.icloud.com/shared/album/<token>. Empty if there is none.
std::string album_token(const std::string &link);

}  // namespace esphome::sonos_ui
