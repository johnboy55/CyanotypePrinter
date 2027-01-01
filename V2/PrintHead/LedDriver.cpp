#include "LedDriver.h"

static const uint8_t WIPER_REG[4] = {0x00, 0x01, 0x06, 0x07};   // MCP4451 volatile wipers 0-3

bool LedDriver::begin(TwoWire &wire) {
  wire_ = &wire;
  for (int i = 0; i < 8; i++) { pinMode(pins::GATE[i], OUTPUT); digitalWrite(pins::GATE[i], LOW); }
  pinMode(pins::LED_EN, OUTPUT);
  digitalWrite(pins::LED_EN, LOW);
  en_ = false;
  analogReadResolution(12);
  for (int i = 0; i < LED_CHANNELS; i++) analogSetPinAttenuation(pins::SENSE[i], ADC_6db);  // ~0-1.3 V, 1 A = 0.78 V
  return potPresent();
}

bool LedDriver::potPresent() {
  wire_->beginTransmission(i2caddr::POT);
  return wire_->endTransmission() == 0;
}

bool LedDriver::setCode(int ch, uint16_t code) {
  if (ch < 0 || ch >= LED_CHANNELS) return false;
  if (code > FULL_SCALE) code = FULL_SCALE;
  wire_->beginTransmission(i2caddr::POT);
  wire_->write((uint8_t)((WIPER_REG[ch] << 4) | ((code >> 8) & 0x01)));   // write command + D8
  wire_->write((uint8_t)(code & 0xFF));
  return wire_->endTransmission() == 0;
}

int LedDriver::readCode(int ch) {
  if (ch < 0 || ch >= LED_CHANNELS) return -1;
  wire_->beginTransmission(i2caddr::POT);
  wire_->write((uint8_t)((WIPER_REG[ch] << 4) | 0x0C));                   // read command
  if (wire_->endTransmission(false) != 0) return -1;
  if (wire_->requestFrom((int)i2caddr::POT, 2) != 2) return -1;
  uint8_t hi = wire_->read(), lo = wire_->read();
  return ((hi & 0x01) << 8) | lo;
}

bool LedDriver::setAmps(int ch, float amps) {
  if (amps < 0) amps = 0;
  return setCode(ch, (uint16_t)lroundf(amps / AMPS_PER_CODE));
}

void LedDriver::enable(bool on) {
  digitalWrite(pins::LED_EN, on ? HIGH : LOW);
  en_ = on;
}

void LedDriver::gate(int ch, bool on) {
  if (ch < 0 || ch >= LED_CHANNELS) return;
  digitalWrite(pins::GATE[ch], on ? HIGH : LOW);
}

void LedDriver::allOff() {
  for (int i = 0; i < 8; i++) digitalWrite(pins::GATE[i], LOW);
  enable(false);
}

uint16_t LedDriver::senseMv(int ch) {
  return analogReadMilliVolts(pins::SENSE[ch]);
}

float LedDriver::senseAmps(int ch, int samples) {
  uint32_t mv = 0;
  for (int i = 0; i < samples; i++) mv += analogReadMilliVolts(pins::SENSE[ch]);
  return (mv / (float)samples) / 1000.0f / SENSE_V_PER_A;
}

LedDriver::AllResult LedDriver::fireAll(uint32_t ms, uint8_t mask, int samples) {
  AllResult r{};
  if (ms < 4) ms = 4;
  if (ms > 2000) ms = 2000;
  r.ms = ms;
  uint32_t tEarly = ms / 4, tLate = ms * 9 / 10;
  enable(true);
  uint32_t t0 = millis();
  for (int ch = 0; ch < LED_CHANNELS; ch++) if (mask & (1 << ch)) gate(ch, true);
  while (millis() - t0 < tEarly) {}
  for (int ch = 0; ch < LED_CHANNELS; ch++) r.early[ch] = (mask & (1 << ch)) ? senseAmps(ch, samples) : 0;
  while (millis() - t0 < tLate) {}
  for (int ch = 0; ch < LED_CHANNELS; ch++) r.late[ch] = (mask & (1 << ch)) ? senseAmps(ch, samples) : 0;
  while (millis() - t0 < ms) {}
  allOff();
  for (int ch = 0; ch < LED_CHANNELS; ch++) r.total += r.late[ch];
  return r;
}
