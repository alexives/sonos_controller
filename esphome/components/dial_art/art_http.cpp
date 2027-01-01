#include "art_http.h"

#include <algorithm>
#include <cctype>
#include <cerrno>
#include <cstdlib>
#include <cstring>

#include <esp_crt_bundle.h>
#include <fcntl.h>
#include <netdb.h>
#include <strings.h>
#include <sys/select.h>
#include <unistd.h>

#include "esphome/core/hal.h"

namespace esphome::dial_art {

// How long one wait for the server can take.
static const int TIMEOUT_MS = 8000;
// How long a stop can go unnoticed in a wait.
static const int SLICE_MS = 50;
// The request line: art URLs reach 600 characters.
static const int REQUEST_SIZE = 2048;

std::string Address::url() const {
  std::string out = (this->https ? "https://" : "http://") + this->host;
  if (this->port != (this->https ? 443 : 80))
    out += ":" + std::to_string(this->port);
  return out + this->path;
}

bool parse_address(const std::string &url, Address &out) {
  // What ESP-IDF's parser refuses too.
  if (std::any_of(url.begin(), url.end(), [](unsigned char c) { return c <= ' ' || c >= 0x7F; }))
    return false;
  if (strncasecmp(url.c_str(), "http://", 7) == 0) {
    out.https = false;
  } else if (strncasecmp(url.c_str(), "https://", 8) == 0) {
    out.https = true;
  } else {
    return false;
  }
  const size_t from = out.https ? 8 : 7, end = std::min(url.find_first_of("/?#", from), url.size());
  std::string host = url.substr(from, end - from);
  // A user name is not sent: ESP-IDF did not do it either.
  host.erase(0, host.rfind('@') + 1);
  out.port = out.https ? 443 : 80;
  const size_t colon = host.find(':');
  if (colon != std::string::npos) {
    const std::string port = host.substr(colon + 1);
    if (port.empty() || port.size() > 5 || port.find_first_not_of("0123456789") != std::string::npos)
      return false;
    const long number = strtol(port.c_str(), nullptr, 10);
    if (number < 1 || number > 65535)
      return false;
    out.port = number;
    host.erase(colon);
  }
  if (host.empty() ||
      !std::all_of(host.begin(), host.end(), [](unsigned char c) { return isalnum(c) || strchr(".-", c) != nullptr; }))
    return false;
  out.host = std::move(host);
  out.path = url.substr(end, url.find('#', end) - end);
  if (out.path.empty() || out.path[0] != '/')
    out.path.insert(0, "/");
  return true;
}

bool redirect_address(const Address &from, const std::string &to, Address &out) {
  if (to[0] == '/' && to[1] != '/') {
    Address origin = from;
    origin.path.clear();
    return parse_address(origin.url() + to, out);
  }
  return parse_address(to, out) && (out.https || !from.https);
}

bool Request::find(const Address &to, std::string &error) {
  addrinfo hints{};
  hints.ai_family = AF_UNSPEC;
  hints.ai_socktype = SOCK_STREAM;
  addrinfo *found = nullptr;
  if (getaddrinfo(to.host.c_str(), std::to_string(to.port).c_str(), &hints, &found) != 0 || found == nullptr) {
    error = "the server has no IP address";
    return false;
  }
  this->server_len_ = std::min<size_t>(found->ai_addrlen, sizeof this->server_);
  memcpy(&this->server_, found->ai_addr, this->server_len_);
  freeaddrinfo(found);
  return true;
}

Request *Request::of_(esp_transport_handle_t transport) {
  return static_cast<Request *>(esp_transport_get_context_data(transport));
}

int Request::get(const Address &to, std::string &error) {
  this->https_ = to.https;
  this->transport_ = esp_transport_init();
  if (this->transport_ == nullptr) {
    error = "no memory for the connection";
    return 0;
  }
  esp_transport_set_context_data(this->transport_, this);
  esp_transport_set_func(
      this->transport_,
      [](esp_transport_handle_t t, const char *host, int, int ms) { return of_(t)->connect_(host, ms); },
      [](esp_transport_handle_t t, char *buf, int len, int ms) { return of_(t)->receive_(buf, len, ms); },
      [](esp_transport_handle_t t, const char *buf, int len, int ms) { return of_(t)->send_(buf, len, ms); },
      [](esp_transport_handle_t t) {
        of_(t)->disconnect_();
        return 0;
      },
      nullptr, nullptr, nullptr);

  const std::string url = to.url();
  esp_http_client_config_t cfg{};
  cfg.url = url.c_str();
  cfg.timeout_ms = TIMEOUT_MS;
  cfg.buffer_size = 1536;
  cfg.buffer_size_tx = REQUEST_SIZE;
  cfg.event_handler = on_event_;
  cfg.user_data = this;
  cfg.transport = this->transport_;
  this->client_ = esp_http_client_init(&cfg);
  if (this->client_ == nullptr) {
    error = "no HTTP client";
    return 0;
  }
  const esp_err_t err = esp_http_client_open(this->client_, 0);
  if (err != ESP_OK) {
    error = std::string("connection: ") + esp_err_to_name(err);
    return 0;
  }
  if (esp_http_client_fetch_headers(this->client_) < 0) {
    error = "no reply";
    return 0;
  }
  return esp_http_client_get_status_code(this->client_);
}

esp_err_t Request::on_event_(esp_http_client_event_t *event) {
  if (event->event_id == HTTP_EVENT_ON_HEADER && strcasecmp(event->header_key, "Location") == 0 &&
      strlen(event->header_value) < REQUEST_SIZE)
    static_cast<Request *>(event->user_data)->location_ = event->header_value;
  return ESP_OK;
}

int64_t Request::length() const {
  return std::max<int64_t>(0, esp_http_client_get_content_length(this->client_));
}

int Request::read(uint8_t *buf, int len) {
  const int n = esp_http_client_read(this->client_, reinterpret_cast<char *>(buf), len);
  return n == 0 && !esp_http_client_is_complete_data_received(this->client_) ? -1 : n;
}

void Request::close() {
  if (this->client_ != nullptr)
    esp_http_client_cleanup(this->client_);
  this->client_ = nullptr;
  this->disconnect_();
  if (this->transport_ != nullptr)
    esp_transport_destroy(this->transport_);
  this->transport_ = nullptr;
  this->location_.clear();
}

// ---------------------------------------------------------------- the connection

// Until the socket has data, or takes some. False after a stop or `timeout_ms`.
bool Request::wait_(bool write, int timeout_ms) {
  const uint32_t from = millis();
  do {
    if (this->stop_())
      return false;
    fd_set set;
    FD_ZERO(&set);
    FD_SET(this->fd_, &set);
    timeval slice{0, SLICE_MS * 1000};
    const int n = select(this->fd_ + 1, write ? nullptr : &set, write ? &set : nullptr, nullptr, &slice);
    if (n != 0)
      return n > 0;
  } while (millis() - from < static_cast<uint32_t>(timeout_ms));
  return false;
}

int Request::connect_(const char *host, int timeout_ms) {
  this->fd_ = socket(this->server_.ss_family, SOCK_STREAM, 0);
  if (this->fd_ < 0)
    return -1;
  fcntl(this->fd_, F_SETFL, fcntl(this->fd_, F_GETFL, 0) | O_NONBLOCK);
  int failed = 0;
  socklen_t len = sizeof failed;
  if ((connect(this->fd_, reinterpret_cast<sockaddr *>(&this->server_), this->server_len_) != 0 &&
       (errno != EINPROGRESS || !this->wait_(true, timeout_ms))) ||
      getsockopt(this->fd_, SOL_SOCKET, SO_ERROR, &failed, &len) != 0 || failed != 0) {
    this->disconnect_();
    return -1;
  }
  if (!this->https_)
    return 0;
  // esp_tls gets the socket when it is connected. Its own connect waits
  // without a stop.
  this->tls_ = esp_tls_init();
  if (this->tls_ == nullptr) {
    this->disconnect_();
    return -1;
  }
  esp_tls_set_conn_sockfd(this->tls_, this->fd_);
  esp_tls_set_conn_state(this->tls_, ESP_TLS_CONNECTING);
  esp_tls_cfg_t cfg{};
  cfg.crt_bundle_attach = esp_crt_bundle_attach;
  cfg.timeout_ms = timeout_ms;
  int done;
  while ((done = esp_tls_conn_new_async(host, strlen(host), 0, &cfg, this->tls_)) == 0)
    if (!this->wait_(false, timeout_ms))
      break;
  if (done == 1)
    return 0;
  this->disconnect_();
  return -1;
}

int Request::receive_(char *buf, int len, int timeout_ms) {
  while (!this->stop_()) {
    const int n = this->tls_ != nullptr ? esp_tls_conn_read(this->tls_, buf, len) : recv(this->fd_, buf, len, 0);
    if (n > 0)
      return n;
    if (n == 0)
      return ERR_TCP_TRANSPORT_CONNECTION_CLOSED_BY_FIN;
    const bool later = this->tls_ != nullptr ? n == ESP_TLS_ERR_SSL_WANT_READ || n == ESP_TLS_ERR_SSL_WANT_WRITE
                                             : errno == EAGAIN || errno == EWOULDBLOCK;
    if (!later)
      return ERR_TCP_TRANSPORT_CONNECTION_FAILED;
    if (!this->wait_(false, timeout_ms))
      break;
  }
  errno = 0;
  return ERR_TCP_TRANSPORT_CONNECTION_TIMEOUT;
}

int Request::send_(const char *buf, int len, int timeout_ms) {
  while (!this->stop_()) {
    const int n = this->tls_ != nullptr ? esp_tls_conn_write(this->tls_, buf, len) : send(this->fd_, buf, len, 0);
    if (n > 0)
      return n;
    const bool later = this->tls_ != nullptr ? n == ESP_TLS_ERR_SSL_WANT_READ || n == ESP_TLS_ERR_SSL_WANT_WRITE
                                             : errno == EAGAIN || errno == EWOULDBLOCK;
    if (!later || !this->wait_(true, timeout_ms))
      break;
  }
  return -1;
}

void Request::disconnect_() {
  if (this->tls_ != nullptr) {
    esp_tls_conn_destroy(this->tls_);  // closes the socket too
  } else if (this->fd_ >= 0) {
    ::close(this->fd_);
  }
  this->tls_ = nullptr;
  this->fd_ = -1;
}

}  // namespace esphome::dial_art
