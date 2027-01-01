// StepProfile.h - when to take the next step: a trapezoid (accelerate, cruise, slow down) in whole numbers only,
// because it runs inside the step timer interrupt, where the ESP32 must not use floating point.
// Plain C++, no Arduino, so the PC tests can run it.
#pragma once
#include <stdint.h>
#include <math.h>

#ifndef STEP_IRAM
#define STEP_IRAM
#endif

class StepProfile {
public:
  static constexpr uint32_t TICK_HZ = 10000000;   // 0.1 us timer ticks

  // steps > 0, speed in steps/s, accel in steps/s^2. Call outside the interrupt.
  void start(uint32_t steps, float speed, float accel) {
    if (speed < 20) speed = 20;
    if (accel < 20) accel = 20;
    left_ = steps;
    ramp_ = 0;
    minTicks_ = (uint32_t)(TICK_HZ / speed);
    // First interval of a constant-acceleration ramp (D. Austin): 0.676 corrects the error of the first step.
    float c0 = 0.676f * TICK_HZ * sqrtf(2.0f / accel);
    if (c0 < minTicks_) c0 = (float)minTicks_;
    c16_ = (uint64_t)(c0 * 65536.0f);
    minC16_ = (uint64_t)minTicks_ << 16;
    cruise_ = c16_ <= minC16_;
    stopping_ = false;
  }

  // Ticks to wait before the next step, or 0 when the move is finished. Call once per step, from the interrupt.
  STEP_IRAM uint32_t next() {
    if (!left_) return 0;
    if (ramp_ && left_ <= ramp_) {                  // slow down: mirror of the speeding up
      if (ramp_ > 1) c16_ += (2 * c16_) / (4 * ramp_ - 5);
      ramp_--;
    } else if (!stopping_ && !cruise_) {
      if (ramp_) c16_ -= (2 * c16_) / (4 * ramp_ + 1);
      ramp_++;
      if (c16_ <= minC16_) { c16_ = minC16_; cruise_ = true; }
    }
    left_ = left_ - 1;
    return (uint32_t)(c16_ >> 16);
  }

  // Slow down and finish as soon as the ramp allows. Safe to call from the interrupt or with it locked out.
  STEP_IRAM void stop() {
    if (left_ > ramp_) left_ = ramp_;
    stopping_ = true;
  }
  STEP_IRAM void kill() { left_ = 0; }
  STEP_IRAM void limit(uint32_t n) { if (left_ > n) left_ = n; }     // at most n more steps
  uint32_t left() const { return left_; }

private:
  volatile uint32_t left_ = 0;
  uint32_t ramp_ = 0;        // steps taken speeding up = steps needed to slow down
  uint32_t minTicks_ = 0;
  uint64_t c16_ = 0, minC16_ = 0;                   // current and shortest interval, 16 fractional bits
  bool cruise_ = false, stopping_ = false;
};
