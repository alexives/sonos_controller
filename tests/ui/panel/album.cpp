// The list of photos in a shared album: what the Panel asks iCloud, and what
// it makes of the replies. screensaver.cpp has what the screen does with it.
#include "esphome/components/sonos_ui/album.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <thread>

#include "esphome/components/ui_test/ui_test.h"

#include "chip.h"
#include "icloud.h"
#include "test_web.h"

using namespace icloud;
using chip::WebReply;
using chip::WebRequest;
using esphome::sonos_ui::album_token;
using esphome::sonos_ui::AlbumFetcher;
using esphome::ui_test::t;

namespace {

using Urls = std::vector<std::string>;

struct Got {
  Urls urls;
  std::string error;
};

Got take(AlbumFetcher &album) {
  Got got;
  esphome::sonos_ui::PStringList urls;
  CHECK(t->until([&] { return album.take(urls, got.error); }));
  for (const auto &u : urls)
    got.urls.emplace_back(u.c_str(), u.size());
  // Once only, and then it can start again.
  CHECK(!album.take(urls, got.error) && t->until([&] { return !album.busy(); }));
  return got;
}

Got fetch(const std::string &link = LINK) {
  // Not on the stack: its task can still run when a check failed.
  auto &album = *new AlbumFetcher;
  CHECK(album.start(link));
  return take(album);
}

bool has(const std::string &text, const std::string &part) { return text.find(part) != std::string::npos; }

std::string header(const WebRequest &r, const std::string &name) {
  const auto it = r.headers.find(name);
  return it == r.headers.end() ? "" : it->second;
}

// What the server was asked, without the picture of the song: the home page
// loads that at the same time.
std::vector<WebRequest> asked_of(chip::WebServer &web) {
  auto all = web.requests();
  all.erase(std::remove_if(all.begin(), all.end(), [](const WebRequest &r) { return has(r.url, "/getaa"); }), all.end());
  return all;
}

bool fails(const Got &got, const std::string &error) { return got.urls.empty() && got.error == error; }

UI_TEST(album_links) {
  CHECK(album_token("https://www.icloud.com/sharedalbum/#B0abc") == "B0abc");
  CHECK(album_token("https://www.icloud.com/sharedalbum/de-de/#B0abc;12-34") == "B0abc");
  CHECK(album_token("https://photos.icloud.com/shared/album/0a-b_C") == "0a-b_C");
  CHECK(album_token("https://photos.icloud.com/shared/album/0abc/?x=1#Name") == "0abc");
  CHECK(album_token("https://photos.icloud.com/shared/album/0abc#Name") == "0abc");
  CHECK(album_token("https://photos.icloud.com/shared/album/0abc&x=1") == "0abc");
  CHECK(album_token("https://www.icloud.com/sharedalbum/#B0abc \r\n") == "B0abc");
  CHECK(album_token("https://www.icloud.com/sharedalbum/#").empty());
  CHECK(album_token("https://www.icloud.com/photos/").empty());
  CHECK(album_token("  ").empty() && album_token("").empty());
}

UI_TEST(album_requests) {
  chip::WebServer web;
  web.on(RESOLVE, {.body = resolved()});
  web.on(ZONE, {.body = zone({post("post-1"), post("post-2")})});
  web.on(QUERY, [](const WebRequest &r) {
    return WebReply{.body = has(r.body, "post-1") ? jpegs({"https://a.example.com/${f}?k=1", "https://a.example.com/2"})
                                                  : jpegs({"https://b.example.com/3"})};
  });
  const Got got = fetch();
  CHECK(got.error.empty());
  CHECK((got.urls == Urls{"https://a.example.com/photo.jpg?k=1", "https://a.example.com/2", "https://b.example.com/3"}));

  const auto asked = asked_of(web);
  CHECK(asked.size() == 4);
  if (asked.size() != 4)
    return;
  for (const auto &r : asked)
    CHECK(r.method == "POST" && header(r, "origin") == "https://www.icloud.com" &&
          header(r, "content-type") == "text/plain");
  const std::string db = "/database/1/com.apple.photos.cloud/production/";
  CHECK(asked[0].url == "https://ckdatabasews.icloud.com" + db + RESOLVE);
  CHECK(asked[0].body == R"({"shortGUIDs":[{"value":"TestAlbum"}]})");
  // The rest goes to the server that the first reply names, with its key.
  CHECK(asked[1].url.find(HOST + db + ZONE + "?") == 0 && asked[2].url.find(HOST + db + QUERY + "?") == 0);
  for (int i = 1; i < 4; i++)
    CHECK(has(asked[i].url, "publicAccessAuthToken=" + KEY_IN_URL) && has(asked[i].body, "\"zoneID\":" + ZONE_ID));
  CHECK(!has(asked[1].body, "syncToken"));
  CHECK(has(asked[2].body, R"("value":"post-1")") && has(asked[3].body, R"("value":"post-2")"));
}

// The Panel shows JPEG only.
UI_TEST(album_kinds_of_photos) {
  chip::WebServer web;
  serve(web, {});
  web.on(QUERY, {.body = photos({
                     asset("jpeg"), master("jpeg", "public.jpeg", "u/jpeg"),
                     asset("large"), master("large", "public.jpeg", "u/large", "u/large-medium"),
                     asset("heic"), master("heic", "public.heic", "u/heic", "u/heic-medium"),
                     asset("heic-only"), master("heic-only", "public.heic", "u/heic-only"),
                     asset("edited", "u/edited-full"), master("edited", "public.jpeg", "u/edited"),
                     asset("edited-heic", "u/is-heic"), master("edited-heic", "public.heic", "", "u/edited-medium"),
                     asset("video", "u/video-full"), master("video", "com.apple.quicktime-movie", "u/video", "u/poster"),
                     asset("png"), master("png", "public.png", "u/png"),
                     asset("no-master"),
                     R"({"recordType":"Other","recordName":"x"})",
                 })});
  const Got got = fetch();
  CHECK(got.error.empty());
  CHECK((got.urls == Urls{"u/jpeg", "u/large-medium", "u/heic-medium", "u/edited-full", "u/edited-medium"}));
}

// 50 photos or more: there can be another page.
UI_TEST(album_pages) {
  chip::WebServer web;
  serve(web, {});
  web.on(QUERY, [](const WebRequest &r) {
    const int start = has(r.body, R"("startRank","comparator":"EQUALS","fieldValue":{"value":50,)") ? 50 : 0;
    Urls urls;
    for (int i = start; i < (start == 0 ? 50 : 53); i++)
      urls.push_back("u/" + std::to_string(i));
    return WebReply{.body = jpegs(urls)};
  });
  const Got got = fetch();
  CHECK(got.urls.size() == 53 && got.urls.front() == "u/0" && got.urls[50] == "u/50" && got.urls.back() == "u/52");
  CHECK(web.count(QUERY) == 2);
}

UI_TEST(album_with_too_many_photos) {
  chip::WebServer web;
  serve(web, Urls(100, "u/again"));  // each page is full, without end
  web.on(ZONE, {.body = zone({post("post-1"), post("post-2")})});
  const Got got = fetch();
  CHECK(got.urls.size() == 400 && got.error.empty());
  CHECK(web.count(QUERY) == 4);
}

UI_TEST(album_posts_in_parts) {
  chip::WebServer web;
  serve(web, {"u/1"});
  web.on(ZONE, [](const WebRequest &r) {
    if (!has(r.body, "syncToken"))
      return WebReply{.body = zone({post("post-1"), post("gone", R"(,"deleted":true)"),
                                    R"({"recordType":"CPLAsset","recordName":"no-post"})"},
                                   R"(,"syncToken":"next-1","moreComing":true)")};
    return WebReply{.body = zone({post("post-2")}, R"(,"syncToken":"next-2","moreComing":false)")};
  });
  CHECK(fetch().urls.size() == 2);
  CHECK(web.count(ZONE) == 2 && web.count(QUERY) == 2);
  const auto asked = asked_of(web);
  CHECK(has(asked[2].body, R"("syncToken":"next-1")"));
  CHECK(has(asked[3].body, "post-1") && has(asked[4].body, "post-2"));
}

UI_TEST(album_posts_without_end) {
  chip::WebServer web;
  serve(web, {"u/1"});
  web.on(ZONE, {.body = zone({}, R"(,"syncToken":"same","moreComing":true)")});
  CHECK(fails(fetch(), "Album is empty"));
  CHECK(web.count(ZONE) == 20);
}

UI_TEST(album_not_a_link) {
  chip::WebServer web;
  CHECK(fails(fetch("https://www.example.com/"), "Album link not recognized"));
  CHECK(asked_of(web).empty());
}

UI_TEST(album_without_photos) {
  chip::WebServer web;
  serve(web, {});
  CHECK(fails(fetch(), "No photos in the album"));
  web.on(ZONE, {.body = zone({})});
  CHECK(fails(fetch(), "Album is empty"));
  web.on(ZONE, {.body = "<html>"});
  CHECK(fails(fetch(), "Album is empty"));
}

UI_TEST(album_not_public) {
  chip::WebServer web;
  for (const std::string &body : {resolved(""), std::string(R"({"results":[]})"), std::string("{}"),
                                  std::string("<html>"), std::string()}) {
    web.on(RESOLVE, {.body = body});
    CHECK(fails(fetch(), "Album is not public"));
  }
  for (const char *access : {R"("token":"","databasePartition":"https://x.example.com")",
                             R"("token":"key","databasePartition":"")"}) {
    web.on(RESOLVE, {.body = resolved(std::string(",\"anonymousPublicAccess\":{") + access + "}")});
    CHECK(fails(fetch(), "Album is not public"));
  }
  CHECK(web.count(RESOLVE) == 7 && asked_of(web).size() == 7);
}

// A reply with only one of the two that the next request needs.
UI_TEST(album_half_public) {
  chip::WebServer web;
  for (const char *access : {R"("databasePartition":"https://x.example.com")", R"("token":"key")"}) {
    web.on(RESOLVE, {.body = resolved(std::string(",\"anonymousPublicAccess\":{") + access + "}")});
    CHECK(fails(fetch(), "Album is not public"));
  }
  CHECK(asked_of(web).size() == 2);
}

UI_TEST(album_server_says_no) {
  chip::WebServer web;
  // Nothing follows a redirect: the link must not reach another server.
  for (int status : {302, 404, 500}) {
    web.on(RESOLVE, {.status = status, .headers = {{"Location", "https://other.example.com/"}}, .body = resolved()});
    CHECK(fails(fetch(), "Album not reachable"));
  }
  CHECK(asked_of(web).size() == 3 && web.count("other.example.com") == 0);
  serve(web, {"u/1"});
  web.on(ZONE, {.status = 500, .body = zone({post("post-1")})});
  CHECK(fails(fetch(), "Album list failed"));
  web.on(ZONE, {.body = zone({post("post-1")})});
  web.on(QUERY, {.status = 503, .body = jpegs({"u/1"})});
  CHECK(fails(fetch(), "No photos in the album"));
}

// One bad post does not hide the photos of the others.
UI_TEST(album_with_a_bad_post) {
  chip::WebServer web;
  serve(web, {});
  web.on(ZONE, {.body = zone({post("fails"), post("no-json"), post("good")})});
  web.on(QUERY, [](const WebRequest &r) {
    if (has(r.body, "fails"))
      return WebReply{.status = 500};
    return WebReply{.body = has(r.body, "no-json") ? "<html>" : jpegs({"u/1"})};
  });
  const Got got = fetch();
  CHECK(got.error.empty() && got.urls == Urls{"u/1"});
  CHECK(web.count(QUERY) == 3);
}

UI_TEST(album_no_connection) {
  CHECK(fails(fetch(), "Album not reachable"));
  // It names a server that is no address.
  chip::WebServer web;
  web.on(RESOLVE, {.body = resolved(R"(,"anonymousPublicAccess":{"token":"key","databasePartition":"nowhere"})")});
  CHECK(fails(fetch(), "Album list failed"));
  // The connection ends before the request is out.
  chip::http_no_write = true;
  CHECK(fails(fetch(), "Album not reachable"));
  chip::http_no_write = false;
}

// The server stops in the middle of a reply, or does not answer in time.
UI_TEST(album_cut_replies) {
  chip::WebServer web;
  serve(web, {"u/1", "u/2"});
  web.on(RESOLVE, {.body = resolved(), .stop_after = 40});
  CHECK(fails(fetch(), "Album is not public"));
  chip::http_timeout_ms = 100;
  web.on(RESOLVE, {.body = resolved(), .stop_after = 40, .hang = true});
  CHECK(fails(fetch(), "Album is not public"));
  web.on(RESOLVE, [](const WebRequest &) {
    // real time: a server that does not answer in time
    std::this_thread::sleep_for(std::chrono::milliseconds(400));
    return WebReply{.body = resolved()};
  });
  CHECK(fails(fetch(), "Album not reachable"));
  chip::http_timeout_ms = 0;
  web.on(RESOLVE, {.body = resolved()});
  // Cut between two posts: the one that came is good.
  const std::string posts = zone({post("post-1"), post("post-2")});
  web.on(ZONE, {.body = posts, .stop_after = posts.find(post("post-2"))});
  const int before = web.count(QUERY);
  CHECK(fetch().urls.size() == 2 && web.count(QUERY) == before + 1);
  web.on(ZONE, {.body = zone({post("post-1")})});
  const std::string all = jpegs({"u/1", "u/2"});
  web.on(QUERY, {.body = all, .stop_after = all.size() - 5});
  CHECK(fails(fetch(), "No photos in the album"));
  // In small parts, and with no length: that is no fault.
  web.on(QUERY, {.body = all, .framing = WebReply::CHUNKED, .part = 100, .part_delay_ms = 5});
  CHECK(fetch().urls.size() == 2);
}

UI_TEST(album_large_replies) {
  chip::WebServer web;
  serve(web, {});
  // The first reply holds much that the Panel does not use.
  const auto with = [](size_t size) { return R"({"other":")" + std::string(size, 'x') + "\"," + jpegs({"u/1"}).substr(1); };
  web.on(QUERY, {.body = with(1900 * 1024)});
  CHECK(fetch().urls == Urls{"u/1"});
  web.on(QUERY, {.body = with(3 * 1024 * 1024)});
  CHECK(fails(fetch(), "No photos in the album"));
}

UI_TEST(album_no_memory) {
  chip::WebServer web;
  serve(web, {"u/1"});
  chip::no_memory = true;
  CHECK(fails(fetch(), "Album not reachable"));
  chip::no_memory = false;
  // Room for the start of a reply (32 KB), but not for all of it.
  web.on(QUERY, {.body = R"({"other":")" + std::string(100000, 'x') + "\"," + jpegs({"u/1"}).substr(1)});
  chip::largest_malloc = 40000;
  CHECK(fails(fetch(), "No photos in the album"));
  chip::largest_malloc = SIZE_MAX;
  CHECK(fetch().urls == Urls{"u/1"});
  chip::no_task = true;
  AlbumFetcher album;
  CHECK(!album.start(LINK) && !album.busy());
  CHECK(fails(take(album), "No memory for the album task"));
  chip::no_task = false;
  CHECK(fetch().urls == Urls{"u/1"});
}

UI_TEST(album_one_fetch_at_a_time) {
  chip::WebServer web;
  serve(web, {"u/1"});
  std::atomic<bool> go{false};
  web.on(RESOLVE, [&](const WebRequest &) {
    t->until([&] { return go.load(); });
    return WebReply{.body = resolved()};
  });
  auto &album = *new AlbumFetcher;
  CHECK(album.start(LINK) && album.busy() && !album.start(LINK));
  esphome::sonos_ui::PStringList urls;
  std::string error;
  CHECK(!album.take(urls, error));
  go = true;
  CHECK(take(album).urls == Urls{"u/1"});
  CHECK(web.count(RESOLVE) == 1);
  CHECK(album.start(LINK) && take(album).urls == Urls{"u/1"});
}

}  // namespace
