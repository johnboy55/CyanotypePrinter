// SelfCheck.h - self-test framework for the head: I2C devices, LED driver interlock, currents, thermal cutoff.
// Each check has a stable id and reports PASS / WARN / FAIL / SKIP plus one key value, so the firmware can
// run the dark set at boot and send the results to the main board over the link.
#pragma once
#include <Arduino.h>
#include "LedDriver.h"
#include "ZAxis.h"
#include "CrTouch.h"

enum class Result : uint8_t { Pass = 0, Skip = 1, Warn = 2, Fail = 3 };   // ordered by severity
const char *resultName(Result r);

// What is connected to J3. The current a channel can actually reach is limited by the supply:
//   I_max = (supplyV - vf - DRIVER_HEADROOM_V) / (ohms + 0.1 sense)
struct LoadModel {
  float vf;        // forward voltage (0 for a resistor, ~3.8 V for a QLUV07)
  float ohms;      // series resistance (dummy resistor value, or ~0.3 for LED + wiring)
  float supplyV;   // LED supply voltage on J1 of the driver board
};

struct CheckEntry;

class SelfCheck {
public:
  SelfCheck(LedDriver &drv, ZAxis &z, TwoWire &wire, Print &out);

  void setProbe(CrTouch *p) { probe_ = p; }

  long zTestSteps = 800;    // z_motion travel each way in microsteps (800 at 16x = 1/4 rev = 2 mm on a T8 screw)
  float zTestSpeed = 800;   // microsteps/s for z_motion

  void setLoad(const LoadModel &m) { load_ = m; }
  const LoadModel &load() const { return load_; }
  float maxReachableAmps() const;           // compliance limit for the configured load

  Result runAll(bool quickOnly);            // quick = safe boot subset (short low-current pulses only)
  Result runDark();                         // the quick checks that light no LED: safe with paper loaded, used at boot
  Result runOne(const char *id);
  void list();

  // last run summary
  int passes = 0, warns = 0, fails = 0, skips = 0;

  // ---- individual checks (public so the full firmware can call any one directly) ----
  Result chkPot();          // MCP4451 answers
  Result chkPotRW();        // wiper write / read-back
  Result chkTmp75();        // LED board temperature sensor, configures 12-bit and 60/70 C limits
  Result chkEmc2101();      // fan controller ID
  Result chkAlertLine();    // TMP_ALERT idles high
  Result chkSenseZero();    // no current with everything off (ADC offset, leaky FET)
  Result chkInterlock();    // current only with LED_EN AND GATEn, and a load is present on each channel
  Result chkThermalKill();  // pulling TMP_ALERT low kills the current through D3, with firmware still enabling
  Result chkMapping();      // wiper n only moves channel n
  Result chkAccuracy();     // setpoint vs measured, up to what the load allows
  Result chkCeiling();      // full scale ~1.0 A (or the load's compliance limit), never above 1.06 A
  Result chkSwitching();    // rise / fall time
  Result chkTiming();       // requested vs actual pulse length
  Result chkTmcUart();      // TMC2209 answers on the single-wire UART, version 0x21
  Result chkTmcWrite();     // writes land (IFCNT counts) and read back
  Result chkTmcPower();     // 24 V present (no charge-pump undervoltage), no driver error
  Result chkTmcStandstill();// enabled at standstill: no shorts, no over-temperature
  Result chkZStepDir();     // STEP and DIR reach the driver: 1 full step out and back, checked on MSCNT
  Result chkZEndstop();     // Z-max switch state
  Result chkZMotion();
  Result chkProbe();        // CR Touch connected and not in alarm
  Result chkProbeCycle();   // CR Touch deploys and stows without alarm
  Result chkWifi();         // signal to the router: PASS >= -67 dBm, WARN to -80, FAIL below      // short move out and back in SpreadCycle: open-coil / short flags, position returns

  float lastTempC = NAN;    // from chkTmp75, used as a safety interlock between energising checks

private:
  LedDriver &drv_;
  ZAxis &z_;
  CrTouch *probe_ = nullptr;
  TwoWire &wire_;
  Print &out_;
  LoadModel load_{0.0f, 5.0f, 5.4f};
  Result cur_ = Result::Pass;               // worst result inside the running check
  float value_ = NAN;                       // key value reported for the running check

  Result runSet(const char *name, bool quickOnly, bool darkOnly);
  Result runEntry(const CheckEntry &e);
  void sub(Result r, const char *fmt, ...); // one sub-check line inside a check
  bool tooHot();
  float pulse(int ch, uint32_t ms, bool en = true, bool gate = true, uint32_t coolMs = 600);
  bool i2cPing(uint8_t addr);
  int  i2cRead8(uint8_t addr, uint8_t reg);
  bool i2cWrite8(uint8_t addr, uint8_t reg, uint8_t v);
  bool tmpReadC(float &c);
  bool zReady(bool needPower);
  bool zPowered_ = false;
  int mscnt();
};
