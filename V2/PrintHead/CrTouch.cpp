#include "CrTouch.h"

static volatile bool trig = false;
static void IRAM_ATTR onTrig() { trig = true; }

static const uint32_t PWM_HZ = 50;      // 20 ms frame
static const uint8_t PWM_BITS = 14;     // 16384 counts per 20 ms = ~1.2 us resolution

void CrTouch::begin() {
  pinMode(pins::PROBE_IN, INPUT);       // R8 10k pull-up on the board
  ledcAttach(pins::SERVO, PWM_HZ, PWM_BITS);
  ledcWrite(pins::SERVO, 0);            // no pulses until a command
}

void CrTouch::command(uint16_t us, uint32_t settleMs) {
  uint32_t duty = (uint32_t)us * (1u << PWM_BITS) / (1000000u / PWM_HZ);
  ledcWrite(pins::SERVO, duty);         // keep sending the pulse, like a servo signal
  last_ = us;
  delay(settleMs);
}

bool CrTouch::waitTrigger(uint32_t timeoutMs, uint32_t &atMs, uint32_t &highUs) {
  uint32_t t0 = millis();
  while (millis() - t0 < timeoutMs) {
    if (outputHigh()) {
      atMs = millis() - t0;
      uint32_t r = micros();
      while (outputHigh() && micros() - r < 200000) {}
      highUs = micros() - r;
      return true;
    }
  }
  return false;
}

const char *CrTouch::name(uint16_t cmd) {
  switch (cmd) {
    case DEPLOY: return "deployed (pin down)";
    case TOUCH_SWITCH: return "touch-switch mode (pin down)";
    case STOW: return "stowed (pin up)";
    case SELF_TEST: return "self-test";
    case ALARM_RELEASE: return "alarm release";
    case 0: return "no command since boot";
    default: return "unknown";
  }
}

void CrTouch::arm() {
  trig = false;
  attachInterrupt(digitalPinToInterrupt(pins::PROBE_IN), onTrig, RISING);
}

bool CrTouch::latched() const { return trig; }

void CrTouch::disarm() { detachInterrupt(digitalPinToInterrupt(pins::PROBE_IN)); }
