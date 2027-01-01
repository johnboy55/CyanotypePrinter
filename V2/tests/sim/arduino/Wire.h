#pragma once
#include <Arduino.h>
class TwoWire {
public:
  void beginTransmission(uint8_t a) { addr = a; tx.clear(); }
  void write(uint8_t v) { tx.push_back(v); }
  int endTransmission(bool = true);
  int requestFrom(int a, int n);
  int read() { if (at >= rx.size()) return -1; return rx[at++]; }
  uint16_t wiper[16] = {};
private:
  uint8_t addr = 0; std::vector<uint8_t> tx, rx; size_t at = 0;
};
extern TwoWire Wire;
