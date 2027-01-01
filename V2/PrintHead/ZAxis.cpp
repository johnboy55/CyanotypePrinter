#include "ZAxis.h"

static uint8_t mresFor(uint8_t usteps) {   // CHOPCONF MRES: 0 = 256 ... 8 = full step
  uint8_t m = 0;
  for (uint16_t s = 256; s > usteps && m < 8; s >>= 1) m++;
  return m;
}

bool ZAxis::begin() {
  pinMode(pins::Z_EN, OUTPUT);
  digitalWrite(pins::Z_EN, HIGH);          // off
  en_ = false;
  pinMode(pins::Z_STEP, OUTPUT);
  digitalWrite(pins::Z_STEP, LOW);
  pinMode(pins::Z_DIR, OUTPUT);
  digitalWrite(pins::Z_DIR, LOW);
  pinMode(pins::Z_MAX, INPUT);             // external pull-up R10
  addr_ = -1;
  if (!uart.begin(pins::Z_UART)) return false;
  for (uint8_t a = 0; a < 4; a++) {        // MS1/MS2 set the address; StepSticks usually leave them low = 0
    uint32_t ioin;
    if (uart.read(a, tmc::IOIN, ioin) && (ioin >> 24) == tmc::VERSION_TMC2209) { addr_ = a; break; }
  }
  return found();
}

uint32_t ZAxis::gconfValue() const {
  return tmc::GCONF_I_SCALE_ANALOG | tmc::GCONF_PDN_DISABLE | tmc::GCONF_MSTEP_REG_SELECT |
         tmc::GCONF_MULTISTEP_FILT | (cfg.spreadCycle ? tmc::GCONF_EN_SPREADCYCLE : 0);
}

uint32_t ZAxis::chopconfValue() const {
  return (0x10000053u & ~0x0F000000u) | ((uint32_t)mresFor(cfg.microsteps) << 24);   // reset default + MRES
}

bool ZAxis::configure() {
  if (!found()) return false;
  bool ok = writeReg(tmc::GCONF, gconfValue());
  ok &= writeReg(tmc::CHOPCONF, chopconfValue());
  ok &= writeReg(tmc::IHOLD_IRUN, (8u << 16) | ((uint32_t)(cfg.irun & 31) << 8) | (cfg.ihold & 31));
  return ok;
}

void ZAxis::enable(bool on) {
  digitalWrite(pins::Z_EN, on ? LOW : HIGH);
  en_ = on;
  if (on) delay(5);
}

bool ZAxis::endstopHit() const {
  return digitalRead(pins::Z_MAX) == (cfg.endstopActiveLow ? LOW : HIGH);
}

void ZAxis::move(long usteps, float speed, float accel, float startSpeed) {
  if (!usteps) return;
  bool fwd = usteps > 0;
  digitalWrite(pins::Z_DIR, (fwd != cfg.invertDir) ? HIGH : LOW);
  delayMicroseconds(20);
  long n = fwd ? usteps : -usteps;
  for (long i = 0; i < n; i++) {
    long fromEnd = n - i;
    long fromStart = i + 1;
    float v = sqrtf(startSpeed * startSpeed + 2.0f * accel * (float)(fromStart < fromEnd ? fromStart : fromEnd));
    if (v > speed) v = speed;
    uint32_t period = (uint32_t)(1e6f / v);
    digitalWrite(pins::Z_STEP, HIGH);
    delayMicroseconds(3);
    digitalWrite(pins::Z_STEP, LOW);
    delayMicroseconds(period > 3 ? period - 3 : 1);
    position += fwd ? 1 : -1;
  }
}

bool ZAxis::seek(long maxUsteps, float speed, float accel, bool (*stop)(void *), void *ctx, long &trigger) {
  trigger = position;
  if (!maxUsteps) return false;
  bool fwd = maxUsteps > 0, stopped = false;
  digitalWrite(pins::Z_DIR, (fwd != cfg.invertDir) ? HIGH : LOW);
  delayMicroseconds(20);
  const float START = 50.0f * cfg.microsteps;           // a quarter turn per second needs no ramp
  if (speed < 1) speed = 1;
  float v0 = speed < START ? speed : START, v2 = v0 * v0, v = v0;   // v2 = speed squared, grows by 2a per step
  long left = labs(maxUsteps);
  uint32_t due = micros();
  while (left > 0) {
    if (!stopped && stop(ctx)) {
      stopped = true;
      trigger = position;
      long need = (long)((v2 - v0 * v0) / (2 * accel));
      if (need < left) left = need;
      if (!left) break;
    }
    float brake = v0 * v0 + 2 * accel * (left - 1);      // fastest we may go and still stop in time
    v2 += 2 * accel;
    if (v2 > speed * speed) v2 = speed * speed;
    if (v2 > brake) v2 = brake;
    v = sqrtf(v2);
    uint32_t now = micros();
    if ((int32_t)(now - due) > 1000) { v2 = v0 * v0; v = v0; due = now; }   // held up > 1 ms: the motor has stopped, ramp again
    while ((int32_t)(micros() - due) < 0) {}
    digitalWrite(pins::Z_STEP, HIGH);
    delayMicroseconds(3);
    digitalWrite(pins::Z_STEP, LOW);
    due += (uint32_t)(1e6f / v);
    position += fwd ? 1 : -1;
    left--;
  }
  while ((int32_t)(micros() - due) < 0) {}               // let the last step finish before DIR may change
  return stopped;
}
