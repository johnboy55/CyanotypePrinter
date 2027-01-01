#pragma once
#include <Arduino.h>
class Preferences {                    // a new board with nothing stored, except a quicker Z so that the tests do not take minutes
public:
  void begin(const char *, bool) {} void end() {}
  int32_t getInt(const char *k, int32_t d) {
    return !strcmp(k, "z_speed_um_s") ? 15000 : !strcmp(k, "probe_speed_um_s") ? 4000 : !strcmp(k, "probe_safe_um") ? 5000 : d;
  }
  uint16_t getUShort(const char *, uint16_t d) { return d; }
  void putInt(const char *, int32_t) {} void putUShort(const char *, uint16_t) {}
};
