// ZAxis.h - head Z axis: TMC2209 over single-wire UART, STEP/DIR/EN, Z-max switch.
// Steps are generated in a blocking loop: nothing else on the head needs the CPU while Z moves.
#pragma once
#include <Arduino.h>
#include "HeadBoard.h"
#include "TmcUart.h"

class ZAxis {
public:
  struct Config {
    uint8_t microsteps = 16;      // 1..256
    uint8_t irun = 31;            // run current, 0-31 = 1/32..32/32 of the StepStick's Vref-pot setting
    uint8_t ihold = 10;           // hold current, same scale
    bool spreadCycle = false;     // false = StealthChop (quiet), true = SpreadCycle
    bool invertDir = false;
    bool endstopActiveLow = true; // normally-open switch to GND with the R10 pull-up: pressed = LOW
  };

  bool begin();                   // pins (driver off), UART, finds the driver address
  bool found() const { return addr_ >= 0; }
  int  address() const { return addr_; }
  bool configure();               // writes GCONF, CHOPCONF, IHOLD_IRUN from cfg
  void enable(bool on);
  bool enabled() const { return en_; }
  // Constant speed below startSpeed, trapezoid above it. dir: +1 / -1 via sign of usteps.
  void move(long usteps, float speed = 1600, float accel = 8000, float startSpeed = 400);
  bool endstopHit() const;
  // Ramped move of up to maxUsteps that ends early when stop(ctx), asked before every step, says so. It then slows
  // down instead of stopping dead: at 3200 microsteps/mm the screw turns 5 times a second and would lose steps.
  // Returns true if stopped early; trigger is the position at which that happened.
  bool seek(long maxUsteps, float speed, float accel, bool (*stop)(void *), void *ctx, long &trigger);

  bool readReg(uint8_t reg, uint32_t &v) { return found() && uart.read((uint8_t)addr_, reg, v); }
  bool writeReg(uint8_t reg, uint32_t v) { return found() && uart.write((uint8_t)addr_, reg, v); }
  uint32_t gconfValue() const;
  uint32_t chopconfValue() const;

  Config cfg;
  long position = 0;              // microsteps commanded since boot (+ = DIR high side unless inverted)
  TmcUart uart;
private:
  int addr_ = -1;
  bool en_ = false;
};
