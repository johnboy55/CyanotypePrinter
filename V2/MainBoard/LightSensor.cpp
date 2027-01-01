#include "LightSensor.h"
#include "I2cRead.h"
#include "MainBoard.h"

namespace light {

// Register numbers mean different things in the sensor's two states: settings are only reachable in the first.
enum : uint8_t { OSR = 0x00, AGEN = 0x02, CREG1 = 0x06, CREG2 = 0x07, CREG3 = 0x08, MRES1 = 0x02 };
enum : uint8_t { OSR_CONFIG = 0x02, OSR_MEASURE = 0x83, CHIP_ID = 0x21, TIME_128MS = 7, MODE_COMMAND = 0x40 };
enum : uint8_t { ST_NOT_READY = 0x04, ST_NEW = 0x08, ST_OVERDRIVE = 0x20, ST_OVERFLOW = 0x40 };      // in the STATUS byte

static int gainNow = 1;
static uint16_t last = 0;
static uint8_t state = 0;

static bool write(uint8_t reg, uint8_t v) {
  Wire.beginTransmission(i2caddr::LIGHT);
  Wire.write(reg); Wire.write(v);
  return Wire.endTransmission() == 0;
}
static bool read(uint8_t reg, uint8_t *d, int n) { return i2cRead(i2caddr::LIGHT, reg, d, n); }

bool present() {
  Wire.beginTransmission(i2caddr::LIGHT);
  return Wire.endTransmission() == 0;
}

std::string begin(int gain) {
  uint8_t id = 0, code = 11;                                // 11 = gain 1, 0 = gain 2048
  for (int g = gain; g > 1; g >>= 1) code--;
  gainNow = gain;
  if (!write(OSR, OSR_CONFIG)) return "the light sensor does not answer (I2C 0x74)";
  delay(3);                                                 // waking up takes up to 2 ms
  if (!read(AGEN, &id, 1) || id != CHIP_ID) return "the chip at 0x74 is not an AS7331";
  if (!write(CREG1, code << 4 | TIME_128MS) || !write(CREG2, 0) || !write(CREG3, MODE_COMMAND)) return "the light sensor does not take its settings";
  return "";
}

bool start() { return write(OSR, OSR_MEASURE); }

bool finished(bool &ok) {
  uint8_t d[2];
  ok = read(OSR, d, 2);
  if (!ok) return true;
  state = d[1];
  return !(state & ST_NOT_READY) && (state & (ST_NEW | ST_OVERDRIVE | ST_OVERFLOW));
}

std::string value(float &uva) {
  uint8_t d[2];
  if (!read(MRES1, d, 2)) return "the light sensor stopped answering";
  last = d[0] | d[1] << 8;
  uva = last / (float)gainNow;
  return state & (ST_OVERDRIVE | ST_OVERFLOW) || last >= 65000 ? OVERDRIVEN : "";
}

int raw() { return last; }

}  // namespace light
