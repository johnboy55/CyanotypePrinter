// LedDriver.h - the 4-channel LED current-sink board (MCP4451 setpoints, LED_EN + GATEn interlock, SENSE readback)
// Written to be reused unchanged by the full head firmware.
#pragma once
#include <Arduino.h>
#include <Wire.h>
#include "HeadBoard.h"

class LedDriver {
public:
  static constexpr float    SENSE_V_PER_A = 0.78f;          // 0.1 ohm x gain 7.8
  static constexpr float    AMPS_PER_CODE = 1.0f / 256.0f;  // 256 = 1.0 A hardware ceiling
  static constexpr uint16_t FULL_SCALE    = 256;
  static constexpr uint16_t POWER_UP_CODE = 128;            // MCP4451 mid-scale after power-on

  // Sets up pins (everything off), ADC and I2C. Returns true if the MCP4451 answers.
  bool begin(TwoWire &wire = Wire);
  bool potPresent();

  bool setCode(int ch, uint16_t code);      // ch 0-3, code 0-256
  int  readCode(int ch);                    // -1 on I2C error
  bool setAmps(int ch, float amps);         // rounds to the nearest code
  static float codeToAmps(uint16_t c) { return c * AMPS_PER_CODE; }
  // What the hardware actually delivers: the pot wiper (10k pot + ~75 ohm wiper) driving the 24k + 1k
  // divider sags in the middle of the range, up to ~9 % low at code 128 and exact at 0 and 256.
  static float modelAmps(uint16_t c) {
    float x = c / 256.0f;
    float rth = 10000.0f * x * (1.0f - x) + 75.0f;
    return codeToAmps(c) * 25000.0f / (25000.0f + rth);
  }

  void enable(bool on);                     // LED_EN (master)
  bool enabled() const { return en_; }
  void gate(int ch, bool on);               // GATEn (per channel)
  void allOff();                            // all gates low, then LED_EN low

  uint16_t senseMv(int ch);                 // single raw reading
  float    senseAmps(int ch, int samples = 32);

  // Fire every channel in `mask` together for `ms` (capped at 2000 ms) and measure each one twice:
  // early (25 % into the pulse) and late (90 %), so LED heating / supply sag shows as droop.
  struct AllResult { float early[4]; float late[4]; float total; uint32_t ms; };
  AllResult fireAll(uint32_t ms, uint8_t mask = 0x0F, int samples = 24);

private:
  TwoWire *wire_ = nullptr;
  bool en_ = false;
};
