// Finta libreria Preferences (NVS): tiene i valori in memoria.
// Ogni scrittura costa del tempo con gli interrupt sospesi, come la flash vera.
#pragma once
#include "arduino_mock.h"
#include <map>
#include <string>

namespace sim {
extern double nvsWriteUs;            // durata simulata di una scrittura
extern std::map<std::string, int> nvs;
}

class Preferences {
 public:
  bool begin(const char*, bool) { return true; }
  int getInt(const char* k, int def) {
    auto it = sim::nvs.find(k);
    return it == sim::nvs.end() ? def : it->second;
  }
  size_t putInt(const char* k, int v) {
    sim::busyNoIrq(sim::nvsWriteUs);
    sim::nvs[k] = v;
    return 4;
  }
  void end() {}
};
