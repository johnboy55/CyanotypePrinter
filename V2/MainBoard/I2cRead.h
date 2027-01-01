// I2cRead.h - reading a chip's registers when several tasks use the bus.
//
// Wire locks the bus for each transfer, but hands out the answer from one buffer after letting go of it: a second task
// that reads in between replaces the bytes. Every read on the main board's bus goes through here.
#pragma once
#include <Arduino.h>
#include <Wire.h>

inline bool i2cRead(uint8_t addr, uint8_t reg, uint8_t *d, int n) {
  static SemaphoreHandle_t lock = xSemaphoreCreateMutex();
  xSemaphoreTake(lock, portMAX_DELAY);
  Wire.beginTransmission(addr);
  Wire.write(reg);
  bool ok = Wire.endTransmission(false) == 0 && (int)Wire.requestFrom((int)addr, n) == n;
  for (int i = 0; i < n && ok; i++) d[i] = (uint8_t)Wire.read();
  xSemaphoreGive(lock);
  return ok;
}
