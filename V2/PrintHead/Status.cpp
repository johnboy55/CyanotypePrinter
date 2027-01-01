#include "Status.h"

static const char *onOff(bool b) { return b ? "ON" : "off"; }
static const char *hiLo(int v) { return v ? "high" : "low"; }

static int i2cRead8(TwoWire &w, uint8_t addr, uint8_t reg) {
  w.beginTransmission(addr);
  w.write(reg);
  if (w.endTransmission(false) != 0) return -1;
  if (w.requestFrom((int)addr, 1) != 1) return -1;
  return w.read();
}

static bool tmp75C(TwoWire &w, float &c) {
  w.beginTransmission(i2caddr::TMP75);
  w.write(0x00);
  if (w.endTransmission(false) != 0) return false;
  if (w.requestFrom((int)i2caddr::TMP75, 2) != 2) return false;
  int16_t raw = (int16_t)((w.read() << 8) | w.read());
  c = raw / 256.0f;
  return true;
}

void printFlags(HeadState &h, Print &out) {
  out.println("\n===== Head state =====");

  // ---- LED driver ----
  out.println("LED driver");
  out.printf("  pot (0x2C)        %s\n", h.led.potPresent() ? "answering" : "NOT answering");
  out.printf("  LED_EN            firmware %s, pin %s\n", onOff(h.led.enabled()), hiLo(digitalRead(pins::LED_EN)));
  for (int ch = 0; ch < LED_CHANNELS; ch++) {
    int code = h.led.readCode(ch);
    out.printf("  CH%d               gate pin %s, wiper %d (%.3f A model), sense now %.3f A\n", ch + 1,
               hiLo(digitalRead(pins::GATE[ch])), code, code < 0 ? NAN : LedDriver::modelAmps(code), h.led.senseAmps(ch, 16));
  }
  int alert = digitalRead(pins::TMP_ALERT);
  out.printf("  TMP_ALERT         %s%s\n", hiLo(alert), alert ? "" : "  <- LED board over-temp: LEDs held off by D3");
  float c;
  if (tmp75C(h.wire, c)) out.printf("  LED board temp    %.2f C (cutoff 70 C, clears 60 C)\n", c);
  else out.println("  LED board temp    TMP75 not answering");
  int ht = i2cRead8(h.wire, i2caddr::EMC2101, 0x00);
  if (ht >= 0) out.printf("  head board temp   %d C (EMC2101)\n", (int8_t)ht);
  else out.println("  head board temp   EMC2101 not answering");

  // ---- Z axis ----
  out.println("Z axis");
  out.printf("  driver            %s\n", h.z.found() ? "TMC2209 answering" : "NOT answering (24 V off, or UART)");
  out.printf("  enable            firmware %s, EN pin %s (low = on)\n", onOff(h.z.enabled()), hiLo(digitalRead(pins::Z_EN)));
  out.printf("  config            %u microsteps, IRUN %u/31, IHOLD %u/31, %s, DIR %s\n", h.z.cfg.microsteps,
             h.z.cfg.irun, h.z.cfg.ihold, h.z.cfg.spreadCycle ? "SpreadCycle" : "StealthChop",
             h.z.cfg.invertDir ? "inverted" : "normal");
  out.printf("  position          %ld microsteps since boot\n", h.z.position);
  int zm = digitalRead(pins::Z_MAX);
  out.printf("  Z-max             pin %s = %s (switch set as %s)\n", hiLo(zm), h.z.endstopHit() ? "TRIGGERED" : "open",
             h.z.cfg.endstopActiveLow ? "normally-open" : "normally-closed");
  if (h.z.found()) {
    uint32_t gs = 0, ds = 0, ioin = 0, gc = 0, ch = 0, ms = 0, ts = 0;
    bool ok = h.z.readReg(tmc::GSTAT, gs) & h.z.readReg(tmc::DRV_STATUS, ds) & h.z.readReg(tmc::IOIN, ioin) &
              h.z.readReg(tmc::GCONF, gc) & h.z.readReg(tmc::CHOPCONF, ch) & h.z.readReg(tmc::MSCNT, ms) &
              h.z.readReg(tmc::TSTEP, ts);
    if (!ok) out.println("  (some register reads failed)");
    out.printf("  GSTAT             reset %s, driver error %s, charge-pump undervoltage %s\n",
               gs & tmc::GSTAT_RESET ? "SET" : "-", gs & tmc::GSTAT_DRV_ERR ? "SET (latched, R clears)" : "-",
               gs & tmc::GSTAT_UV_CP ? "SET (no 24 V)" : "-");
    out.printf("  DRV_STATUS 0x%08lX  standstill %s, %s, current %lu/31\n", (unsigned long)ds,
               ds & tmc::DS_STST ? "yes" : "no", ds & (1u << 30) ? "StealthChop" : "SpreadCycle",
               (unsigned long)((ds >> 16) & 31));
    out.printf("    temperature     %s%s%s%s%s%s\n", ds & tmc::DS_OT ? "OVER-TEMP SHUTDOWN " : "",
               ds & tmc::DS_OTPW ? "pre-warning " : "", ds & (1u << 8) ? ">120C " : "", ds & (1u << 9) ? ">143C " : "",
               ds & (1u << 10) ? ">150C " : "", ds & (1u << 11) ? ">157C" : (ds & 0xF03) ? "" : "ok");
    out.printf("    coil A          %s%s%s\n", ds & tmc::DS_S2GA ? "SHORT-TO-GND " : "", ds & tmc::DS_S2VSA ? "SHORT-TO-VS " : "",
               ds & tmc::DS_OLA ? "open-load (valid only while moving)" : (ds & (tmc::DS_S2GA | tmc::DS_S2VSA)) ? "" : "ok");
    out.printf("    coil B          %s%s%s\n", ds & tmc::DS_S2GB ? "SHORT-TO-GND " : "", ds & tmc::DS_S2VSB ? "SHORT-TO-VS " : "",
               ds & tmc::DS_OLB ? "open-load (valid only while moving)" : (ds & (tmc::DS_S2GB | tmc::DS_S2VSB)) ? "" : "ok");
    out.printf("  IOIN 0x%08lX     EN at driver %s, STEP %s, DIR %s, UART line %s\n", (unsigned long)ioin,
               ioin & 1 ? "high (off)" : "low (on)", hiLo(ioin & (1u << 7)), hiLo(ioin & (1u << 9)), hiLo(ioin & (1u << 6)));
    uint8_t mres = (ch >> 24) & 0xF, toff = ch & 0xF;
    out.printf("  GCONF 0x%03lX, CHOPCONF 0x%08lX  driver microsteps %u, toff %u%s\n", (unsigned long)(gc & 0x3FF),
               (unsigned long)ch, 256u >> mres, toff, toff ? "" : "  <- toff 0 = power stage OFF");
    out.printf("  MSCNT %lu, TSTEP %lu%s\n", (unsigned long)(ms & 0x3FF), (unsigned long)(ts & 0xFFFFF),
               (ts & 0xFFFFF) == 0xFFFFF ? " (standstill)" : "");
  }

  // ---- CR Touch ----
  out.println("CR Touch");
  out.printf("  last command      %u us = %s\n", h.probe.lastCommand(), CrTouch::name(h.probe.lastCommand()));
  int po = digitalRead(pins::PROBE_IN);
  out.printf("  output            %s%s\n", hiLo(po),
             !po ? " (connected, idle)"
                 : h.probe.deployed() ? " = TRIGGERED, or alarm if the pin never dropped"
                                      : " = not connected, or in alarm (blinking)");

  // ---- What blocks a Z move right now ----
  String up = zBlocker(h, +1), down = zBlocker(h, -1);
  out.printf("Z move +  %s\n", up.length() ? up.c_str() : "free");
  out.printf("Z move -  %s\n", down.length() ? down.c_str() : "free");
  out.println("======================");
}

String zBlocker(HeadState &h, int dir, bool checkDriver) {
  if (dir > 0 && h.z.endstopHit()) return "BLOCKED by Z-max switch";
  if (dir < 0 && h.probe.deployed() && digitalRead(pins::PROBE_IN))
    return "BLOCKED by CR Touch: deployed and its output is high (triggered or in alarm) - C s or R";
  if (!checkDriver) return "";
  if (!h.z.found()) return "NO DRIVER: TMC2209 not answering (24 V off?)";
  uint32_t gs = 0, ds = 0, ch = 0;
  if (h.z.readReg(tmc::GSTAT, gs)) {
    if (gs & tmc::GSTAT_UV_CP) return "NO 24 V: driver reports charge-pump undervoltage";
    if (gs & tmc::GSTAT_DRV_ERR) return "DRIVER ERROR latched (over-temp or short) - R clears it";
  }
  if (h.z.readReg(tmc::DRV_STATUS, ds)) {
    if (ds & tmc::DS_OT) return "DRIVER OVER-TEMP shutdown";
    if (ds & (tmc::DS_S2GA | tmc::DS_S2GB | tmc::DS_S2VSA | tmc::DS_S2VSB)) return "COIL SHORT reported by driver";
  }
  if (h.z.readReg(tmc::CHOPCONF, ch) && (ch & 0xF) == 0) return "DRIVER POWER STAGE OFF (CHOPCONF toff = 0) - R reconfigures";
  return "";
}

void resetFlags(HeadState &h, Print &out) {
  out.println("Resetting latched state:");
  h.led.allOff();
  for (int ch = 0; ch < LED_CHANNELS; ch++) h.led.setCode(ch, 0);
  out.println("  LEDs: gates and LED_EN off, wipers 0");
  pinMode(pins::TMP_ALERT, INPUT);
  out.println("  TMP_ALERT released to input");
  h.z.enable(false);
  if (h.z.found() || h.z.begin()) {
    h.z.writeReg(tmc::GSTAT, 0x7);           // write-1-to-clear reset / drv_err / uv_cp
    h.z.configure();
    out.println("  Z: driver off, GSTAT cleared, GCONF/CHOPCONF/IHOLD_IRUN rewritten");
  } else {
    out.println("  Z: driver off (not answering, so no registers cleared)");
  }
  h.probe.command(CrTouch::ALARM_RELEASE);
  h.probe.command(CrTouch::STOW);
  out.printf("  CR Touch: alarm released, stowed, output now %s\n", hiLo(digitalRead(pins::PROBE_IN)));
}
