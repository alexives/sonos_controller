// The parser of addresses in ESP-IDF, for what a picture address can have.
#pragma once
#include <cstdint>
#include <cstring>
enum http_parser_url_fields { UF_SCHEMA, UF_HOST, UF_PORT, UF_PATH, UF_QUERY, UF_FRAGMENT, UF_USERINFO, UF_MAX };
struct http_parser_url {
  uint16_t field_set, port;
  struct {
    uint16_t off, len;
  } field_data[UF_MAX];
};
inline void http_parser_url_init(http_parser_url *u) { memset(u, 0, sizeof *u); }
// 0: the address is good.
inline int http_parser_parse_url(const char *buf, size_t len, int, http_parser_url *u) {
  const auto set = [&](http_parser_url_fields field, size_t from, size_t to) {
    if (to > from) {
      u->field_set |= 1 << field;
      u->field_data[field] = {static_cast<uint16_t>(from), static_cast<uint16_t>(to - from)};
    }
  };
  const auto find = [&](const char *any, size_t from) {
    while (from < len && strchr(any, buf[from]) == nullptr)
      from++;
    return from;
  };
  for (size_t i = 0; i < len; i++)
    if (static_cast<unsigned char>(buf[i]) <= ' ' || buf[i] == 127)
      return 1;
  size_t host = find(":", 0);
  if (host == 0 || len - host < 4 || strncmp(buf + host, "://", 3) != 0)
    return 1;
  set(UF_SCHEMA, 0, host);
  host += 3;
  const size_t end = find("/?#", host), user = find("@", host);
  if (user < end) {
    set(UF_USERINFO, host, user);
    host = user + 1;
  }
  const size_t colon = find(":/?#", host);
  if (colon == host)
    return 1;
  set(UF_HOST, host, colon);
  if (buf[colon] == ':')
    set(UF_PORT, colon + 1, end);
  const size_t query = find("?#", end), fragment = find("#", end);
  set(UF_PATH, end, query);
  set(UF_QUERY, query + 1, fragment);
  set(UF_FRAGMENT, fragment + 1, len);
  return 0;
}
