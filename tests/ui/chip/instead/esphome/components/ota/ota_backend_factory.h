// Takes a firmware file in RAM. The real one of the host platform would write
// a new test program.
#pragma once
#include <atomic>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <string>

namespace esphome::ota {

enum OTAResponseTypes { OTA_RESPONSE_OK = 0x00, OTA_RESPONSE_ERROR_UNKNOWN = 0xFF };

// What a test sets and reads.
struct TestOta {
  enum Fail { NOTHING, BEGIN, WRITE, END };
  std::atomic<Fail> fail{NOTHING};
  std::string image;     // all bytes since the last begin()
  size_t size = 0;       // what begin() was told
  std::string md5;       // the one that end() has to check
  int done = 0, aborts = 0;
};
inline TestOta test_ota;

class OTABackend {
 public:
  OTAResponseTypes begin(size_t size) {
    test_ota.image.clear();
    test_ota.size = size;
    test_ota.md5.clear();
    return result_(TestOta::BEGIN);
  }
  OTAResponseTypes write(uint8_t *data, size_t len) {
    test_ota.image.append(reinterpret_cast<const char *>(data), len);
    return result_(TestOta::WRITE);
  }
  OTAResponseTypes end() {
    test_ota.done++;
    return result_(TestOta::END);
  }
  void set_update_md5(const char *md5) { test_ota.md5.assign(md5, 32); }
  void abort() { test_ota.aborts++; }

 protected:
  static OTAResponseTypes result_(TestOta::Fail step) {
    return test_ota.fail == step ? OTA_RESPONSE_ERROR_UNKNOWN : OTA_RESPONSE_OK;
  }
};

using OTABackendPtr = std::unique_ptr<OTABackend>;
inline OTABackendPtr make_ota_backend() { return std::make_unique<OTABackend>(); }

}  // namespace esphome::ota
