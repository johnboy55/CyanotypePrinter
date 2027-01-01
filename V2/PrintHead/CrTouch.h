// CrTouch.h - Creality CR Touch / BLTouch-protocol probe on J4.
// Control: servo-style pulses on GPIO 47 (50 Hz, pulse width = command). Output: GPIO 21, idles LOW when the probe is
// connected and healthy, goes HIGH on a trigger, and stays HIGH while the probe is in alarm (pin failed to deploy).
// With nothing on J4 the R8 pull-up holds it HIGH.
#pragma once
#include <Arduino.h>
#include "HeadBoard.h"

class CrTouch {
public:
  enum Cmd : uint16_t {      // pulse width in microseconds (BLTouch / CR Touch protocol)
    DEPLOY = 647,            // pin down
    TOUCH_SWITCH = 1162,     // pin down, output held while touched (not needed for normal probing)
    STOW = 1473,             // pin up
    SELF_TEST = 1782,        // probe cycles its pin by itself
    ALARM_RELEASE = 2194,    // clear the blinking-alarm state
  };
  static constexpr uint32_t SETTLE_MS = 500;   // time the probe needs to finish a command (Marlin uses 500 ms)

  void begin();
  void command(uint16_t us, uint32_t settleMs = SETTLE_MS);
  uint16_t lastCommand() const { return last_; }
  bool deployed() const { return last_ == DEPLOY || last_ == TOUCH_SWITCH; }
  static const char *name(uint16_t cmd);
  bool outputHigh() const { return digitalRead(pins::PROBE_IN) == HIGH; }
  // Waits for a trigger (rising edge). Returns true with the time it took and how long the output stayed high.
  // Latched trigger: arm() clears the latch and watches for a rising edge in an interrupt, so a short trigger pulse
  // is never missed between polls.
  void arm();
  bool latched() const;
  void disarm();
  bool waitTrigger(uint32_t timeoutMs, uint32_t &atMs, uint32_t &highUs);
private:
  uint16_t last_ = 0;     // 0 = no command since boot
};
