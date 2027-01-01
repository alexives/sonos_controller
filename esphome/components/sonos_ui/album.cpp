#include "album.h"
// From the kitchen panel (smac_hass kitchen_panel/components/kitchen/album.cpp),
// with one change: a HEIC photo uses its JPEG copy (the panel decodes JPEG only).

#include <algorithm>
#include <map>
#include <set>

#include <esp_crt_bundle.h>
#include <esp_heap_caps.h>
#include <esp_http_client.h>
#include <freertos/FreeRTOS.h>
#include <freertos/task.h>

#include "esphome/components/json/json_util.h"
#include "esphome/core/log.h"

namespace esphome::sonos_ui {

static const char *const TAG = "sonos_ui.album";
static const char *const DB = "/database/1/com.apple.photos.cloud/production/";
static const size_t MAX_REPLY = 2 * 1024 * 1024;
static const size_t MAX_PHOTOS = 400;
static const int PAGE = 50;
static json::SpiRamAllocator psram_alloc;

std::string album_token(const std::string &link) {
  std::string s = link;
  // Trim spaces.
  while (!s.empty() && isspace((unsigned char) s.back()))
    s.pop_back();
  size_t p = s.find("/shared/album/");
  if (p != std::string::npos) {
    s = s.substr(p + 14);
  } else if ((p = s.find('#')) != std::string::npos) {
    s = s.substr(p + 1);
  } else {
    return "";
  }
  size_t end = s.find_first_of("/?#;&");
  if (end != std::string::npos)
    s = s.substr(0, end);
  return s;
}

static std::string url_encode(const std::string &s) {
  static const char *hex = "0123456789ABCDEF";
  std::string out;
  for (unsigned char c : s) {
    if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') {
      out += (char) c;
    } else {
      out += '%';
      out += hex[c >> 4];
      out += hex[c & 15];
    }
  }
  return out;
}

bool AlbumFetcher::start(const std::string &link) {
  bool expected = false;
  if (!this->busy_.compare_exchange_strong(expected, true))
    return false;
  this->link_ = link;
  // The TLS handshake needs a deep stack; keep it in internal RAM.
  if (xTaskCreate(&AlbumFetcher::task_, "album", 12288, this, 2, nullptr) != pdPASS) {
    ESP_LOGE(TAG, "Could not start the album task");
    std::lock_guard<std::mutex> guard(this->lock_);
    this->urls_.clear();
    this->error_ = "No memory for the album task";
    this->done_ = true;
    this->busy_ = false;
    return false;
  }
  return true;
}

bool AlbumFetcher::take(PStringList &urls, std::string &error) {
  std::lock_guard<std::mutex> guard(this->lock_);
  if (!this->done_)
    return false;
  this->done_ = false;
  urls.swap(this->urls_);
  this->urls_.clear();
  error = this->error_;
  return true;
}

void AlbumFetcher::task_(void *arg) {
  auto *self = static_cast<AlbumFetcher *>(arg);
  self->run_();
  self->busy_ = false;
  vTaskDelete(nullptr);
}

bool AlbumFetcher::post_(const std::string &url, const std::string &body, PString &reply) {
  reply.clear();
  esp_http_client_config_t cfg{};
  cfg.url = url.c_str();
  cfg.method = HTTP_METHOD_POST;
  cfg.timeout_ms = 20000;
  cfg.crt_bundle_attach = esp_crt_bundle_attach;
  cfg.buffer_size = 4096;
  cfg.buffer_size_tx = 2048;
  esp_http_client_handle_t client = esp_http_client_init(&cfg);
  if (client == nullptr)
    return false;
  esp_http_client_set_header(client, "Content-Type", "text/plain");
  esp_http_client_set_header(client, "Origin", "https://www.icloud.com");
  bool ok = false;
  // The reply goes to PSRAM: plain malloc on this board uses internal RAM only.
  char *buf = nullptr;
  size_t cap = 0, len = 0;
  do {
    if (esp_http_client_open(client, body.size()) != ESP_OK)
      break;
    if (esp_http_client_write(client, body.data(), body.size()) != (int) body.size())
      break;
    esp_http_client_fetch_headers(client);
    int status = esp_http_client_get_status_code(client);
    cap = 32768;
    buf = (char *) heap_caps_malloc(cap, MALLOC_CAP_SPIRAM);
    if (buf == nullptr)
      break;
    while (true) {
      if (len + 4096 > cap) {
        if (cap * 2 > MAX_REPLY)
          break;
        char *nb = (char *) heap_caps_realloc(buf, cap * 2, MALLOC_CAP_SPIRAM);
        if (nb == nullptr)
          break;
        buf = nb;
        cap *= 2;
      }
      int n = esp_http_client_read(client, buf + len, cap - len);
      if (n <= 0)
        break;
      len += n;
    }
    if (status != 200) {
      ESP_LOGW(TAG, "HTTP %d from %.60s", status, url.c_str());
      break;
    }
    reply.assign(buf, len);
    ok = true;
  } while (false);
  if (buf != nullptr)
    heap_caps_free(buf);
  esp_http_client_close(client);
  esp_http_client_cleanup(client);
  return ok;
}

void AlbumFetcher::run_() {
  PStringList urls;
  std::string error;
  auto finish = [&]() {
    std::lock_guard<std::mutex> guard(this->lock_);
    this->urls_.swap(urls);
    this->error_ = error;
    this->done_ = true;
  };

  std::string token = album_token(this->link_);
  if (token.empty()) {
    error = "Album link not recognized";
    finish();
    return;
  }

  PString reply;
  // 1. Resolve the link. The reply also holds the owner's name and email: not logged.
  if (!this->post_(std::string("https://ckdatabasews.icloud.com") + DB + "public/records/resolve",
                   "{\"shortGUIDs\":[{\"value\":\"" + token + "\"}]}", reply)) {
    error = "Album not reachable";
    finish();
    return;
  }
  std::string zone_json, access_token, partition;
  {
    // In PSRAM, with only the fields used: an album's first reply can be
    // over 100 KB (the album's photo list), too much for internal RAM.
    JsonDocument filter;
    filter["results"][0]["zoneID"] = true;
    filter["results"][0]["anonymousPublicAccess"]["token"] = true;
    filter["results"][0]["anonymousPublicAccess"]["databasePartition"] = true;
    JsonDocument doc(&psram_alloc);
    DeserializationError de =
        deserializeJson(doc, reply.data(), reply.size(), DeserializationOption::Filter(filter));
    if (de != DeserializationError::Ok)
      ESP_LOGW(TAG, "Album reply did not parse: %s (%u bytes)", de.c_str(), (unsigned) reply.size());
    JsonObjectConst r = doc["results"][0];
    if (r.isNull() || r["anonymousPublicAccess"].isNull()) {
      error = "Album is not public";
      finish();
      return;
    }
    serializeJson(r["zoneID"], zone_json);
    // Not as<std::string>(): that gives "null" for a field that is not there.
    access_token = r["anonymousPublicAccess"]["token"] | "";
    partition = r["anonymousPublicAccess"]["databasePartition"] | "";
  }
  if (partition.empty() || access_token.empty()) {
    error = "Album is not public";
    finish();
    return;
  }
  const std::string base = partition + DB + "shared/";
  const std::string query =
      "?remapEnums=true&getCurrentSyncToken=true&publicAccessAuthToken=" + url_encode(access_token);

  // 2. The posts (each upload batch is a post).
  std::vector<std::string> posts;
  std::string sync;
  for (int round = 0; round < 20; round++) {
    std::string body = "{\"zones\":[{\"zoneID\":" + zone_json;
    if (!sync.empty())
      body += ",\"syncToken\":\"" + sync + "\"";
    body += "}]}";
    if (!this->post_(base + "changes/zone" + query, body, reply)) {
      error = "Album list failed";
      finish();
      return;
    }
    JsonDocument filter;
    filter["zones"][0]["records"][0]["recordType"] = true;
    filter["zones"][0]["records"][0]["recordName"] = true;
    filter["zones"][0]["records"][0]["deleted"] = true;
    filter["zones"][0]["syncToken"] = true;
    filter["zones"][0]["moreComing"] = true;
    JsonDocument doc(&psram_alloc);
    if (deserializeJson(doc, reply.data(), reply.size(), DeserializationOption::Filter(filter)) !=
        DeserializationError::Ok)
      ESP_LOGW(TAG, "Post list did not parse (%u bytes)", (unsigned) reply.size());
    JsonObjectConst z = doc["zones"][0];
    for (JsonObjectConst rec : z["records"].as<JsonArrayConst>()) {
      if (rec["recordType"] == "CPLPost" && !rec["deleted"].as<bool>())
        posts.push_back(rec["recordName"].as<std::string>());
    }
    sync = z["syncToken"].as<std::string>();
    if (!z["moreComing"].as<bool>())
      break;
  }

  // 3. The photos of each post.
  for (const auto &post : posts) {
    for (int start = 0; urls.size() < MAX_PHOTOS;) {
      std::string body =
          "{\"query\":{\"recordType\":\"CPLAssetAndMasterInPost\",\"filterBy\":["
          "{\"fieldName\":\"direction\",\"comparator\":\"EQUALS\",\"fieldValue\":{\"value\":\"ASCENDING\",\"type\":"
          "\"STRING\"}},"
          "{\"fieldName\":\"startRank\",\"comparator\":\"EQUALS\",\"fieldValue\":{\"value\":" +
          std::to_string(start) +
          ",\"type\":\"INT64\"}},"
          "{\"fieldName\":\"assetBatchId\",\"comparator\":\"EQUALS\",\"fieldValue\":{\"value\":\"" +
          post + "\",\"type\":\"STRING\"}}]},\"zoneID\":" + zone_json +
          ",\"resultsLimit\":" + std::to_string(PAGE * 2) + "}";
      if (!this->post_(base + "records/query" + query, body, reply)) {
        ESP_LOGW(TAG, "Query failed for a post");
        break;
      }
      // Only the fields used here, to keep the parse small.
      JsonDocument filter;
      filter["records"][0]["recordType"] = true;
      filter["records"][0]["recordName"] = true;
      filter["records"][0]["fields"]["itemType"]["value"] = true;
      filter["records"][0]["fields"]["resOriginalRes"]["value"]["downloadURL"] = true;
      filter["records"][0]["fields"]["resJPEGMedRes"]["value"]["downloadURL"] = true;
      filter["records"][0]["fields"]["resJPEGFullRes"]["value"]["downloadURL"] = true;
      filter["records"][0]["fields"]["masterRef"]["value"]["recordName"] = true;
      JsonDocument doc(&psram_alloc);
      if (deserializeJson(doc, reply.data(), reply.size(), DeserializationOption::Filter(filter)) != DeserializationError::Ok) {
        ESP_LOGW(TAG, "Query reply did not parse");
        break;
      }
      std::map<std::string, std::string> master_url;  // master recordName -> URL of a JPEG
      std::set<std::string> has_med;                   // masters with a 2048 px JPEG copy
      std::vector<std::pair<std::string, std::string>> assets;  // masterRef, edited JPEG URL
      for (JsonObjectConst rec : doc["records"].as<JsonArrayConst>()) {
        JsonObjectConst f = rec["fields"];
        if (rec["recordType"] == "CPLMaster") {
          std::string type = f["itemType"]["value"] | "";
          // Shared albums keep photos as JPEG; videos and others are skipped.
          // A HEIC original has a 2048 px JPEG copy (seen 2026-12-20).
          std::string med = f["resJPEGMedRes"]["value"]["downloadURL"] | "";
          if (type == "public.jpeg" || type == "public.heic")
            master_url[rec["recordName"].as<std::string>()] =
                !med.empty() ? med : type == "public.jpeg" ? (f["resOriginalRes"]["value"]["downloadURL"] | "") : "";
          if (!med.empty())
            has_med.insert(rec["recordName"].as<std::string>());
        } else if (rec["recordType"] == "CPLAsset") {
          assets.emplace_back(f["masterRef"]["value"]["recordName"] | "",
                              f["resJPEGFullRes"]["value"]["downloadURL"] | "");
        }
      }
      for (auto &a : assets) {
        // The master's JPEG copy first: for a HEIC photo the asset's
        // "JPEG full" file is HEIC data (seen 2026-12-20).
        const std::string &src = has_med.count(a.first) || a.second.empty() ? master_url[a.first] : a.second;
        if (src.empty())
          continue;
        PString url(src.c_str());
        size_t p = url.find("${f}");
        if (p != PString::npos)
          url.replace(p, 4, "photo.jpg");
        urls.push_back(std::move(url));
      }
      if ((int) assets.size() < PAGE)
        break;
      start += assets.size();
    }
  }
  ESP_LOGI(TAG, "Album: %u posts, %u photos", (unsigned) posts.size(), (unsigned) urls.size());
  if (urls.empty())
    error = posts.empty() ? "Album is empty" : "No photos in the album";
  finish();
}

}  // namespace esphome::sonos_ui
