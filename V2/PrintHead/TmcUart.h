// TmcUart.h - TMC2209 single-wire UART on one GPIO (open-drain TX + RX on the same pin, UART1)
// The pin goes to PDN_UART through a 1k resistor. TX is open-drain so the TMC can drive the line when it replies;
// our own request is echoed back on RX and skipped.
#pragma once
#include <Arduino.h>

class TmcUart {
public:
  bool begin(int pin, uint32_t baud = 115200);
  bool read(uint8_t addr, uint8_t reg, uint32_t &val);    // retries; false = no valid reply
  bool write(uint8_t addr, uint8_t reg, uint32_t val);    // unverified; check IFCNT to confirm
  static uint8_t crc(const uint8_t *d, int n);
private:
  bool ready_ = false;
};

// Registers and bits used here
namespace tmc {
constexpr uint8_t GCONF = 0x00, GSTAT = 0x01, IFCNT = 0x02, IOIN = 0x06, IHOLD_IRUN = 0x10,
                  TSTEP = 0x12, MSCNT = 0x6A, CHOPCONF = 0x6C, DRV_STATUS = 0x6F;
constexpr uint32_t GCONF_I_SCALE_ANALOG = 1u << 0, GCONF_EN_SPREADCYCLE = 1u << 2, GCONF_PDN_DISABLE = 1u << 6,
                   GCONF_MSTEP_REG_SELECT = 1u << 7, GCONF_MULTISTEP_FILT = 1u << 8;
constexpr uint32_t GSTAT_RESET = 1u << 0, GSTAT_DRV_ERR = 1u << 1, GSTAT_UV_CP = 1u << 2;
constexpr uint32_t DS_OTPW = 1u << 0, DS_OT = 1u << 1, DS_S2GA = 1u << 2, DS_S2GB = 1u << 3,
                   DS_S2VSA = 1u << 4, DS_S2VSB = 1u << 5, DS_OLA = 1u << 6, DS_OLB = 1u << 7, DS_STST = 1u << 31;
constexpr uint8_t VERSION_TMC2209 = 0x21;   // IOIN bits 31:24
}
