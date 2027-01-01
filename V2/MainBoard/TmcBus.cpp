#include "TmcBus.h"
#include "MainBoard.h"

namespace tmcbus {

enum : uint8_t { GCONF = 0x00, GSTAT = 0x01, IFCNT = 0x02, IOIN = 0x06, IHOLD_IRUN = 0x10, CHOPCONF = 0x6C, DRV_STATUS = 0x6F };
static const char *NAMES[3] = {"X", "YL", "YR"};
static SemaphoreHandle_t lock;
struct Lock { Lock() { xSemaphoreTakeRecursive(lock, portMAX_DELAY); } ~Lock() { xSemaphoreGiveRecursive(lock); } };

static uint8_t crc(const uint8_t *d, int n) {              // poly 0x07, bits LSB first (TMC2209 datasheet 4.2)
  uint8_t c = 0;
  for (int i = 0; i < n; i++) {
    uint8_t b = d[i];
    for (int j = 0; j < 8; j++) { c = ((c >> 7) ^ (b & 1)) ? (uint8_t)((c << 1) ^ 0x07) : (uint8_t)(c << 1); b >>= 1; }
  }
  return c;
}

void begin() {
  lock = xSemaphoreCreateRecursiveMutex();
  Serial1.begin(115200, SERIAL_8N1, pins::TMC_RX, pins::TMC_TX);
}

static void flush() { while (Serial1.available()) Serial1.read(); }

bool read(uint8_t addr, uint8_t reg, uint32_t &v) {
  Lock l;
  for (int attempt = 0; attempt < 3; attempt++) {
    uint8_t q[4] = {0x05, addr, reg, 0};
    q[3] = crc(q, 3);
    flush();
    Serial1.write(q, 4);
    uint8_t b[16];
    int n = 0;
    uint32_t t0 = millis();
    while (millis() - t0 < 10) {                            // our own 4 bytes come back first, then the 8 of the reply
      while (Serial1.available() && n < (int)sizeof b) b[n++] = Serial1.read();
      for (int i = 0; i + 8 <= n; i++)
        if (b[i] == 0x05 && b[i + 1] == 0xFF && b[i + 2] == reg && crc(b + i, 7) == b[i + 7]) {
          v = ((uint32_t)b[i + 3] << 24) | ((uint32_t)b[i + 4] << 16) | ((uint32_t)b[i + 5] << 8) | b[i + 6];
          return true;
        }
      vTaskDelay(1);
    }
  }
  return false;
}

bool write(uint8_t addr, uint8_t reg, uint32_t v) {
  Lock l;
  for (int attempt = 0; attempt < 3; attempt++) {
    uint32_t before, after;
    if (!read(addr, IFCNT, before)) return false;
    uint8_t d[8] = {0x05, addr, (uint8_t)(reg | 0x80), (uint8_t)(v >> 24), (uint8_t)(v >> 16), (uint8_t)(v >> 8), (uint8_t)v, 0};
    d[7] = crc(d, 7);
    Serial1.write(d, 8);
    Serial1.flush();
    delay(2);
    if (read(addr, IFCNT, after) && (uint8_t)after == (uint8_t)(before + 1)) return true;
  }
  return false;
}

static int currentScale(float amps) {                      // 0-31; Vfs 0.18 V (vsense = 1), sense resistor + 20 mohm
  int cs = (int)lroundf(amps * 32 * 1.41421f * (TMC_RSENSE + 0.02f) / 0.18f - 1);
  return constrain(cs, 0, 31);
}

std::string configure(int microsteps, float amps, float holdPct) {
  amps = min(amps, MOTOR_MAX_A);
  int mres = 8;
  for (int m = microsteps; m > 1; m >>= 1) mres--;         // 0 = 256 ... 8 = full steps
  int run = currentScale(amps), hold = currentScale(amps * holdPct / 100);
  for (int i = 0; i < 3; i++) {
    uint8_t a = TMC_ADDR[i];
    uint32_t v;
    if (!read(a, IOIN, v)) return std::string(NAMES[i]) + " motor driver does not answer (24 V on?)";
    if ((v >> 24) != 0x21) return std::string(NAMES[i]) + " motor driver is not a TMC2209";
    bool ok = write(a, GSTAT, 7);                          // clear old flags, so check() sees new ones
    ok &= write(a, GCONF, (1u << 6) | (1u << 7) | (1u << 8));   // settings by wire, current not from the pot, StealthChop
    ok &= write(a, CHOPCONF, 0x10000053u | (1u << 17) | ((uint32_t)mres << 24));
    ok &= write(a, IHOLD_IRUN, (8u << 16) | ((uint32_t)run << 8) | (uint32_t)hold);
    ok &= read(a, CHOPCONF, v) && ((v >> 24) & 0xF) == (uint32_t)mres;
    if (!ok) return std::string(NAMES[i]) + " motor driver did not take its settings";
  }
  return check();
}

std::string check() {
  for (int i = 0; i < 3; i++) {
    std::string n = std::string(NAMES[i]) + " motor driver ";
    uint32_t g, d;
    if (!read(TMC_ADDR[i], GSTAT, g) || !read(TMC_ADDR[i], DRV_STATUS, d)) return n + "does not answer";
    if (g & 4) return n + "has no 24 V";
    if (g & 1) return n + "restarted (24 V dropped out)";
    if (d & 2) return n + "overheated";
    if (d & 0x3C) return n + "reports a shorted motor or cable";
    if (g & 2) return n + "reports an error";
  }
  return "";
}

void report(Print &out) {
  for (int i = 0; i < 3; i++) {
    uint32_t g = 0, d = 0, c = 0;
    if (!read(TMC_ADDR[i], GSTAT, g)) { out.printf("  %-2s driver (address %u): no answer\n", NAMES[i], TMC_ADDR[i]); continue; }
    read(TMC_ADDR[i], DRV_STATUS, d); read(TMC_ADDR[i], CHOPCONF, c);
    out.printf("  %-2s driver: GSTAT %lu, DRV_STATUS %08lX, %lu microsteps, current scale %lu/31\n", NAMES[i], (unsigned long)g,
               (unsigned long)d, 256ul >> ((c >> 24) & 0xF), (unsigned long)((d >> 16) & 31));
  }
}

}  // namespace tmcbus
