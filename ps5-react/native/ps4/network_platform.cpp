#include "network.hpp"
#include <unistd.h>
#include <string>

namespace {
const char* data_root() {
  const char* value = std::getenv("PS4_OVERDRIVE_DATA");
  return value && *value ? value : "/data/overdrive";
}
}

namespace network {
bool platform_start(std::string&) { return true; }
void platform_stop() {}
const char* ca_path() {
  static std::string store;
  if (store.empty()) {
    for (const char* root : {data_root(), "/app0"}) {
      std::string candidate = std::string(root) + "/certs/cacert.pem";
      if (access(candidate.c_str(), R_OK) == 0) {
        store = candidate;
        break;
      }
    }
    if (store.empty()) return nullptr;
  }
  return store.c_str();
}
void platform_log(const char*) {}
}
