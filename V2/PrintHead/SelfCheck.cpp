#include "SelfCheck.h"
#include <stdarg.h>
#include "driver/gpio.h"
#include <WiFi.h>

// ---------------- limits (tune here) ----------------
static const float    ZERO_MAX_A        = 0.02f;   // "off" current
static const float    DRIVER_HEADROOM_V = 0.5f;    // MOSFET + op-amp drive margin needed to stay in regulation
static const float    ACCURACY_TOL      = 0.10f;   // 10 %
static const float    CEILING_MAX_A     = 1.06f;
static const float    TEMP_WARN_C       = 50.0f;
static const float    TEMP_ABORT_C      = 60.0f;   // also the TMP75 T_LOW; T_HIGH (hardware cutoff) is 70 C
static const uint32_t MAX_PULSE_MS      = 2000;

const char *resultName(Result r) {
  switch (r) {
    case Result::Pass: return "PASS";
    case Result::Warn: return "WARN";
    case Result::Fail: return "FAIL";
    default:           return "SKIP";
  }
}

struct CheckEntry {
  const char *id;
  const char *title;
  bool quick;          // part of the boot self-check
  bool energises;      // drives LED current through the load
  Result (SelfCheck::*fn)();
};

static const CheckEntry CHECKS[] = {
  {"pot",       "MCP4451 digital pot on I2C",                 true,  false, &SelfCheck::chkPot},
  {"pot_rw",    "Pot wiper write / read-back",                true,  false, &SelfCheck::chkPotRW},
  {"tmp75",     "LED board temperature sensor",               true,  false, &SelfCheck::chkTmp75},
  {"fan_ctl",   "EMC2101 fan controller",                     true,  false, &SelfCheck::chkEmc2101},
  {"alert",     "TMP_ALERT line idles high",                  true,  false, &SelfCheck::chkAlertLine},
  {"zero",      "No current with everything off",             true,  false, &SelfCheck::chkSenseZero},
  {"interlock", "LED_EN AND GATE interlock, load present",    true,  true,  &SelfCheck::chkInterlock},
  {"therm_cut", "Hardware over-temp cutoff (ALERT -> LED_EN)", true, true,  &SelfCheck::chkThermalKill},
  {"mapping",   "Each wiper drives its own channel",          false, true,  &SelfCheck::chkMapping},
  {"accuracy",  "Setpoint vs measured current",               false, true,  &SelfCheck::chkAccuracy},
  {"ceiling",   "Full-scale current",                         false, true,  &SelfCheck::chkCeiling},
  {"switching", "Rise and fall time",                         false, true,  &SelfCheck::chkSwitching},
  {"timing",    "Requested vs actual pulse length",           false, true,  &SelfCheck::chkTiming},
  {"tmc_uart",  "Z TMC2209 on single-wire UART",              true,  false, &SelfCheck::chkTmcUart},
  {"tmc_write", "Z driver register writes",                   true,  false, &SelfCheck::chkTmcWrite},
  {"tmc_power", "Z driver 24 V supply",                       true,  false, &SelfCheck::chkTmcPower},
  {"tmc_still", "Z driver enabled at standstill",             true,  false, &SelfCheck::chkTmcStandstill},
  {"z_stepdir", "Z STEP/DIR, one full step out and back",     true,  false, &SelfCheck::chkZStepDir},
  {"z_endstop", "Z-max switch",                               true,  false, &SelfCheck::chkZEndstop},
  {"z_motion",  "Z short move out and back",                  false, false, &SelfCheck::chkZMotion},
  {"probe",     "CR Touch on J4",                             true,  false, &SelfCheck::chkProbe},
  {"probe_cyc", "CR Touch deploy and stow",                   false, false, &SelfCheck::chkProbeCycle},
  {"wifi",      "Wi-Fi signal",                               true,  false, &SelfCheck::chkWifi},
};
static const int NUM_CHECKS = sizeof(CHECKS) / sizeof(CHECKS[0]);

SelfCheck::SelfCheck(LedDriver &drv, ZAxis &z, TwoWire &wire, Print &out) : drv_(drv), z_(z), wire_(wire), out_(out) {}

float SelfCheck::maxReachableAmps() const {
  float a = (load_.supplyV - load_.vf - DRIVER_HEADROOM_V) / (load_.ohms + 0.1f);
  return a < 0 ? 0 : a;
}

// ---------------- runner ----------------
void SelfCheck::list() {
  for (int i = 0; i < NUM_CHECKS; i++)
    out_.printf("  %-10s %s%s%s\n", CHECKS[i].id, CHECKS[i].title,
                CHECKS[i].quick ? (CHECKS[i].energises ? "  [quick]" : "  [dark, quick]") : "", CHECKS[i].energises ? "  [drives current]" : "");
}

Result SelfCheck::runEntry(const CheckEntry &e) {
  cur_ = Result::Pass;
  value_ = NAN;
  out_.printf("\n-- %s: %s\n", e.id, e.title);
  Result r;
  if (e.energises && !drv_.potPresent()) {
    out_.println("  skipped: driver board not answering");
    r = Result::Skip;
  } else if (e.energises && tooHot()) {
    out_.printf("  skipped: LED board at %.1f C (limit %.0f C)\n", lastTempC, TEMP_ABORT_C);
    r = Result::Fail;
  } else {
    r = (this->*e.fn)();
  }
  drv_.allOff();
  z_.enable(false);
  // machine-readable line for the main board / logs: SC,<id>,<result>,<value>
  out_.printf("SC,%s,%s,%.4f\n", e.id, resultName(r), value_);
  switch (r) {
    case Result::Pass: passes++; break;
    case Result::Warn: warns++;  break;
    case Result::Fail: fails++;  break;
    default:           skips++;  break;
  }
  return r;
}

Result SelfCheck::runAll(bool quickOnly) { return runSet(quickOnly ? "quick" : "full", quickOnly, false); }
Result SelfCheck::runDark() { return runSet("dark", true, true); }

Result SelfCheck::runSet(const char *name, bool quickOnly, bool darkOnly) {
  passes = warns = fails = skips = 0;
  zPowered_ = false;
  drv_.allOff();
  LoadModel m = load_;
  out_.printf("\n===== Head self-check (%s) =====\n", name);
  out_.printf("Load: Vf %.2f V + %.2f ohm, supply %.2f V -> reachable %.3f A\n", m.vf, m.ohms, m.supplyV, maxReachableAmps());
  Result worst = Result::Pass;
  for (int i = 0; i < NUM_CHECKS; i++) {
    if (quickOnly && !CHECKS[i].quick) continue;
    if (darkOnly && CHECKS[i].energises) continue;
    Result r = runEntry(CHECKS[i]);
    if (r > worst) worst = r;
    if (i == 0 && r == Result::Fail) out_.println("  (driver board not found: LED current checks will be skipped)");
  }
  drv_.allOff();
  for (int ch = 0; ch < LED_CHANNELS; ch++) drv_.setCode(ch, 0);   // leave setpoints at zero
  out_.printf("\n===== %s: %d pass, %d warn, %d fail, %d skip =====\n", resultName(worst), passes, warns, fails, skips);
  return worst;
}

Result SelfCheck::runOne(const char *id) {
  passes = warns = fails = skips = 0;
  for (int i = 0; i < NUM_CHECKS; i++)
    if (!strcmp(id, CHECKS[i].id)) return runEntry(CHECKS[i]);
  out_.printf("no check called '%s' (type l for the list)\n", id);
  return Result::Skip;
}

void SelfCheck::sub(Result r, const char *fmt, ...) {
  char buf[160];
  va_list ap;
  va_start(ap, fmt);
  vsnprintf(buf, sizeof buf, fmt, ap);
  va_end(ap);
  out_.printf("  [%s] %s\n", resultName(r), buf);
  if (r > cur_) cur_ = r;
}

// ---------------- helpers ----------------
bool SelfCheck::i2cPing(uint8_t addr) {
  wire_.beginTransmission(addr);
  return wire_.endTransmission() == 0;
}

int SelfCheck::i2cRead8(uint8_t addr, uint8_t reg) {
  wire_.beginTransmission(addr);
  wire_.write(reg);
  if (wire_.endTransmission(false) != 0) return -1;
  if (wire_.requestFrom((int)addr, 1) != 1) return -1;
  return wire_.read();
}

bool SelfCheck::i2cWrite8(uint8_t addr, uint8_t reg, uint8_t v) {
  wire_.beginTransmission(addr);
  wire_.write(reg);
  wire_.write(v);
  return wire_.endTransmission() == 0;
}

bool SelfCheck::tmpReadC(float &c) {
  wire_.beginTransmission(i2caddr::TMP75);
  wire_.write(0x00);
  if (wire_.endTransmission(false) != 0) return false;
  if (wire_.requestFrom((int)i2caddr::TMP75, 2) != 2) return false;
  int16_t raw = (int16_t)((wire_.read() << 8) | wire_.read());
  c = raw / 256.0f;
  return true;
}

bool SelfCheck::tooHot() {
  float c;
  if (!tmpReadC(c)) return false;   // no LED board sensor: rely on the dummy loads being cool
  lastTempC = c;
  return c >= TEMP_ABORT_C;
}

float SelfCheck::pulse(int ch, uint32_t ms, bool en, bool gate, uint32_t coolMs) {
  if (ms > MAX_PULSE_MS) ms = MAX_PULSE_MS;
  drv_.enable(en);
  drv_.gate(ch, gate);
  delay(ms / 2);
  float a = drv_.senseAmps(ch, 48);
  delay(ms - ms / 2);
  drv_.allOff();
  delay(coolMs);
  return a;
}

// ---------------- checks ----------------
Result SelfCheck::chkPot() {
  bool ok = drv_.potPresent();
  value_ = ok;
  sub(ok ? Result::Pass : Result::Fail, "MCP4451 answers at 0x%02X%s", i2caddr::POT,
      ok ? "" : "  (J11 seated? driver board powered? SDA/SCL on pins 3/4)");
  return cur_;
}

Result SelfCheck::chkPotRW() {
  const uint16_t codes[] = {0, 1, 85, 170, 255, 256, 0};
  for (int ch = 0; ch < LED_CHANNELS; ch++) {
    int first = drv_.readCode(ch);
    bool ok = first >= 0;
    for (uint16_t c : codes) { drv_.setCode(ch, c); if (drv_.readCode(ch) != (int)c) ok = false; }
    sub(ok ? Result::Pass : Result::Fail, "W%d read-back 0..256 (was %d%s)", ch + 1, first,
        first == LedDriver::POWER_UP_CODE ? ", power-up mid-scale" : "");
  }
  return cur_;
}

Result SelfCheck::chkTmp75() {
  if (!i2cPing(i2caddr::TMP75)) {
    sub(Result::Warn, "no TMP75 at 0x48: LED board not on J10 (fine for dummy-load tests)");
    return cur_;
  }
  // 12-bit, comparator mode, ALERT active low. T_LOW 60 C, T_HIGH 70 C: ALERT (and so LED_EN) drops above 70 C
  bool ok = i2cWrite8(i2caddr::TMP75, 0x01, 0x60);
  wire_.beginTransmission(i2caddr::TMP75); wire_.write(0x02); wire_.write(60); wire_.write(0); ok &= wire_.endTransmission() == 0;
  wire_.beginTransmission(i2caddr::TMP75); wire_.write(0x03); wire_.write(70); wire_.write(0); ok &= wire_.endTransmission() == 0;
  sub(ok ? Result::Pass : Result::Fail, "configured 12-bit, limits 60 / 70 C");
  delay(250);   // one 12-bit conversion
  float c;
  if (!tmpReadC(c)) { sub(Result::Fail, "temperature read failed"); return cur_; }
  lastTempC = value_ = c;
  Result r = (c < 0 || c >= TEMP_ABORT_C) ? Result::Fail : (c >= TEMP_WARN_C ? Result::Warn : Result::Pass);
  sub(r, "LED board %.2f C", c);
  return cur_;
}

Result SelfCheck::chkEmc2101() {
  int id = i2cRead8(i2caddr::EMC2101, 0xFD), mfr = i2cRead8(i2caddr::EMC2101, 0xFE);
  value_ = id;
  bool ok = mfr == 0x5D && (id == 0x16 || id == 0x28);
  sub(ok ? Result::Pass : Result::Fail, "EMC2101 at 0x4C: product 0x%02X, maker 0x%02X (expect 0x16 or 0x28, 0x5D)", id & 0xFF, mfr & 0xFF);
  if (ok) {
    int t = i2cRead8(i2caddr::EMC2101, 0x00);   // internal temperature, whole degrees
    sub(Result::Pass, "head board %d C", (int8_t)t);
  }
  return cur_;
}

Result SelfCheck::chkAlertLine() {
  pinMode(pins::TMP_ALERT, INPUT);
  int v = digitalRead(pins::TMP_ALERT);
  value_ = v;
  sub(v ? Result::Pass : Result::Fail, "TMP_ALERT is %s%s", v ? "high" : "LOW",
      v ? "" : "  (LED board over 70 C, TMP75 misconfigured, or R17 missing) - LED_EN is being held off");
  return cur_;
}

Result SelfCheck::chkSenseZero() {
  drv_.allOff();
  delay(20);
  float worst = 0;
  for (int ch = 0; ch < LED_CHANNELS; ch++) {
    float a = drv_.senseAmps(ch, 64);
    if (a > worst) worst = a;
    sub(a < ZERO_MAX_A ? Result::Pass : Result::Fail, "CH%d off: %.3f A (%.0f mV)", ch + 1, a, a * LedDriver::SENSE_V_PER_A * 1000);
  }
  value_ = worst;
  return cur_;
}

Result SelfCheck::chkInterlock() {
  const uint16_t code = 64;                         // 0.25 A, short pulses
  const float expect = LedDriver::codeToAmps(code);
  for (int ch = 0; ch < LED_CHANNELS; ch++) drv_.setCode(ch, code);
  for (int ch = 0; ch < LED_CHANNELS; ch++) {
    float gOnly  = pulse(ch, 60, false, true, 100);
    float enOnly = pulse(ch, 60, true, false, 100);
    float both   = pulse(ch, 60, true, true, 200);
    sub(gOnly < ZERO_MAX_A && enOnly < ZERO_MAX_A ? Result::Pass : Result::Fail,
        "CH%d off unless both high: GATE only %.3f A, EN only %.3f A", ch + 1, gOnly, enOnly);
    Result r = both > expect * 0.7f ? Result::Pass : Result::Fail;
    sub(r, "CH%d on with both: %.3f A (set %.3f)%s", ch + 1, both, expect,
        r == Result::Pass ? "" : (both < ZERO_MAX_A ? "  -> open load / LED string or no LED supply" : "  -> low"));
    if (ch == 0) value_ = both;
  }
  return cur_;
}

Result SelfCheck::chkThermalKill() {
  drv_.setCode(0, 64);
  drv_.enable(true);
  drv_.gate(0, true);
  delay(30);
  float before = drv_.senseAmps(0, 32);
  pinMode(pins::TMP_ALERT, OUTPUT);                 // pretend to be the TMP75 asserting ALERT
  digitalWrite(pins::TMP_ALERT, LOW);
  delay(5);
  float during = drv_.senseAmps(0, 32);
  pinMode(pins::TMP_ALERT, INPUT);                  // release; R17 pulls it back up
  delay(10);
  float after = drv_.senseAmps(0, 32);
  drv_.allOff();
  value_ = during;
  if (before < 0.15f) { sub(Result::Fail, "CH1 did not turn on (%.3f A) - fix interlock first", before); return cur_; }
  sub(during < ZERO_MAX_A ? Result::Pass : Result::Fail,
      "ALERT low with firmware still enabling: %.3f A -> %.3f A%s", before, during,
      during < ZERO_MAX_A ? "" : "  (D3 BAT54 missing or reversed?)");
  sub(after > 0.15f ? Result::Pass : Result::Fail, "current returns when ALERT releases: %.3f A", after);
  return cur_;
}

Result SelfCheck::chkMapping() {
  for (int ch = 0; ch < LED_CHANNELS; ch++) {
    for (int k = 0; k < LED_CHANNELS; k++) drv_.setCode(k, 32);   // 0.125 A
    drv_.setCode(ch, 128);                                        // 0.5 A
    float a[LED_CHANNELS];
    for (int k = 0; k < LED_CHANNELS; k++) a[k] = pulse(k, 150, true, true, 250);
    bool ok = true;
    for (int k = 0; k < LED_CHANNELS; k++) if ((k == ch) != (a[k] > 0.3f)) ok = false;
    sub(ok ? Result::Pass : Result::Fail, "W%d high -> %.3f  %.3f  %.3f  %.3f A", ch + 1, a[0], a[1], a[2], a[3]);
  }
  return cur_;
}

Result SelfCheck::chkAccuracy() {
  // Expected current uses the pot-loading model; tolerance = 6 % + 30 mA, which covers the LM358's offset
  // (1 mV = 10 mA) and the ESP32 ADC's error near 0 V. Channel-to-channel match matters most for even
  // exposure, so that is checked separately and tighter: spread <= 5 % + 10 mA.
  const uint16_t codes[] = {32, 64, 128, 192, 224};
  float limit = maxReachableAmps() * 0.95f;
  float worstErr = 0, worstSpread = 0;
  bool fail = false, spreadFail = false;
  out_.println("  code   model    CH1     CH2     CH3     CH4    spread");
  for (uint16_t c : codes) {
    float want = LedDriver::modelAmps(c);
    if (want > limit) { out_.printf("  %4u  %.3f  skipped: above what this load can reach (%.3f A)\n", c, want, limit); continue; }
    drv_.setCode(0, c); drv_.setCode(1, c); drv_.setCode(2, c); drv_.setCode(3, c);
    float a[LED_CHANNELS], lo = 1e9f, hi = 0, sum = 0;
    for (int ch = 0; ch < LED_CHANNELS; ch++) {
      a[ch] = pulse(ch, 250);
      float err = fabsf(a[ch] - want);
      if (err > 0.06f * want + 0.03f) fail = true;
      if (err / want > worstErr) worstErr = err / want;
      lo = fminf(lo, a[ch]); hi = fmaxf(hi, a[ch]); sum += a[ch];
    }
    float mean = sum / LED_CHANNELS, spread = hi - lo;
    if (spread > 0.05f * mean + 0.01f) spreadFail = true;
    if (spread / mean > worstSpread) worstSpread = spread / mean;
    out_.printf("  %4u  %.3f  %.3f  %.3f  %.3f  %.3f  %.1f %%\n", c, want, a[0], a[1], a[2], a[3], spread / mean * 100);
  }
  value_ = worstSpread;
  sub(fail ? Result::Fail : Result::Pass, "every reading within 6 %% + 30 mA of the model (worst %.1f %%)", worstErr * 100);
  sub(spreadFail ? Result::Fail : Result::Pass, "channels match within 5 %% + 10 mA (worst spread %.1f %%)", worstSpread * 100);
  return cur_;
}

Result SelfCheck::chkCeiling() {
  float reach = maxReachableAmps();
  float expect = reach < 1.0f ? reach : 1.0f;
  bool loadLimited = reach < 1.0f;
  for (int ch = 0; ch < LED_CHANNELS; ch++) {
    drv_.setCode(ch, LedDriver::FULL_SCALE);
    float a = pulse(ch, 300, true, true, 900);
    if (ch == 0) value_ = a;
    Result r;
    if (a > CEILING_MAX_A) r = Result::Fail;
    else if (a >= expect * 0.92f) r = loadLimited ? Result::Warn : Result::Pass;
    else r = Result::Fail;
    sub(r, "CH%d full scale %.3f A (expect ~%.2f%s, max %.2f)", ch + 1, a, expect,
        loadLimited ? ", limited by load/supply" : "", CEILING_MAX_A);
  }
  return cur_;
}

Result SelfCheck::chkSwitching() {
  const int N = 160;
  static uint16_t mv[N];
  static uint32_t t[N];
  uint32_t worst = 0;
  for (int ch = 0; ch < LED_CHANNELS; ch++) {
    drv_.setCode(ch, 128);
    drv_.enable(true);
    delay(5);
    uint32_t t0 = micros();
    drv_.gate(ch, true);
    for (int i = 0; i < N; i++) { mv[i] = drv_.senseMv(ch); t[i] = micros() - t0; }
    delay(30);
    float settled = drv_.senseAmps(ch, 16) * LedDriver::SENSE_V_PER_A * 1000;
    uint32_t rise = 0;
    for (int i = 0; i < N; i++) if (mv[i] >= 0.9f * settled) { rise = t[i]; break; }
    t0 = micros();
    drv_.gate(ch, false);
    uint32_t fall = 0;
    for (int i = 0; i < N; i++) if (drv_.senseMv(ch) < 0.1f * settled) { fall = micros() - t0; break; }
    drv_.allOff();
    delay(300);
    if (rise > worst) worst = rise;
    if (fall > worst) worst = fall;
    bool ok = settled > 200 && rise > 0 && rise < 500 && fall > 0 && fall < 500;
    sub(ok ? Result::Pass : Result::Fail, "CH%d rise %lu us, fall %lu us (limit 500 us, ADC-limited ~20 us)",
        ch + 1, (unsigned long)rise, (unsigned long)fall);
  }
  value_ = worst;
  return cur_;
}

Result SelfCheck::chkTiming() {
  const uint32_t want[] = {20, 100, 500};
  const float thresholdMv = 0.3f * LedDriver::codeToAmps(128) * LedDriver::SENSE_V_PER_A * 1000;
  float worst = 0;
  drv_.setCode(0, 128);
  for (uint32_t ms : want) {
    drv_.enable(true);
    delay(5);
    uint32_t first = 0, last = 0;
    bool gateOn = true;
    uint32_t start = micros();
    drv_.gate(0, true);
    while (micros() - start < (ms + 5) * 1000UL) {
      uint32_t now = micros() - start;
      if (gateOn && now >= ms * 1000UL) { drv_.gate(0, false); gateOn = false; }
      if (drv_.senseMv(0) > thresholdMv) { if (!first) first = now; last = now; }
    }
    drv_.allOff();
    delay(300 + ms);
    float got = (last - first) / 1000.0f;
    float err = fabsf(got - ms);
    if (err > worst) worst = err;
    sub(err < 1.0f ? Result::Pass : Result::Fail, "CH1 asked %lu ms, current flowed %.2f ms", (unsigned long)ms, got);
  }
  value_ = worst;
  return cur_;
}

// ---------------- Z axis ----------------
bool SelfCheck::zReady(bool needPower) {
  if (!z_.found() && !z_.begin()) { sub(Result::Skip, "no TMC2209 answering (see tmc_uart)"); return false; }
  if (!needPower) return true;
  uint32_t gs = 0;
  if (!z_.readReg(tmc::GSTAT, gs)) { sub(Result::Fail, "GSTAT read failed"); return false; }
  if (gs & tmc::GSTAT_UV_CP) {
    z_.writeReg(tmc::GSTAT, 0x7);                       // clear and look again: uv_cp stays set while VM is missing
    delay(5);
    z_.readReg(tmc::GSTAT, gs);
  }
  zPowered_ = !(gs & tmc::GSTAT_UV_CP);
  if (!zPowered_) sub(Result::Skip, "no 24 V on the Z driver (see tmc_power)");
  return zPowered_;
}

int SelfCheck::mscnt() {
  uint32_t v;
  return z_.readReg(tmc::MSCNT, v) ? (int)(v & 0x3FF) : -1;
}

Result SelfCheck::chkTmcUart() {
  bool ok = z_.found() || z_.begin();
  value_ = ok ? z_.address() : -1;
  if (!ok) {
    int idle = gpio_get_level((gpio_num_t)pins::Z_UART);
    sub(idle ? Result::Pass : Result::Fail, "UART line idles %s%s", idle ? "high (pull-up wins)" : "LOW",
        idle ? "" : "  -> something on the StepStick pulls PDN_UART down harder than the ESP32's weak internal "
                    "pull-up: add 4.7k from GPIO 17 (R12's MCU end) to 3.3 V");
    sub(Result::Fail, "no reply at addresses 0-3 on GPIO %d. The TMC2209's logic runs from its own regulator fed by VM, "
        "so it needs 24 V on J2 before it will answer. With 24 V on: StepStick seated the right way round? R12 fitted?",
        pins::Z_UART);
    return cur_;
  }
  uint32_t ioin = 0;
  z_.readReg(tmc::IOIN, ioin);
  sub(Result::Pass, "TMC2209 at address %d, version 0x%02X, IOIN 0x%08lX", z_.address(), (unsigned)(ioin >> 24), (unsigned long)ioin);
  // IOIN bit 0 = ENN pin, bit 7 = STEP pin, bit 9 = DIR pin: a free check that EN/STEP/DIR reach the chip
  bool enn = ioin & 1;
  sub(enn ? Result::Pass : Result::Warn, "EN pin reads %s at the driver (expect high = disabled)", enn ? "high" : "LOW");
  return cur_;
}

Result SelfCheck::chkTmcWrite() {
  if (!zReady(false)) return cur_;
  uint32_t c0 = 0, c1 = 0, g = 0, ch = 0;
  bool ok = z_.readReg(tmc::IFCNT, c0);
  z_.configure();                                        // 3 writes
  ok &= z_.readReg(tmc::IFCNT, c1);
  uint8_t writes = (uint8_t)((c1 & 0xFF) - (c0 & 0xFF));
  value_ = writes;
  sub(ok && writes == 3 ? Result::Pass : Result::Fail, "write counter %lu -> %lu (expect +3)", (unsigned long)(c0 & 0xFF), (unsigned long)(c1 & 0xFF));
  z_.readReg(tmc::GCONF, g);
  z_.readReg(tmc::CHOPCONF, ch);
  sub((g & 0x3FF) == (z_.gconfValue() & 0x3FF) ? Result::Pass : Result::Fail, "GCONF 0x%03lX (wrote 0x%03lX)",
      (unsigned long)(g & 0x3FF), (unsigned long)(z_.gconfValue() & 0x3FF));
  sub(ch == z_.chopconfValue() ? Result::Pass : Result::Fail, "CHOPCONF 0x%08lX (wrote 0x%08lX), %u microsteps",
      (unsigned long)ch, (unsigned long)z_.chopconfValue(), z_.cfg.microsteps);
  return cur_;
}

Result SelfCheck::chkTmcPower() {
  if (!zReady(false)) return cur_;
  uint32_t gs = 0;
  z_.writeReg(tmc::GSTAT, 0x7);                          // clear latched flags
  delay(5);
  if (!z_.readReg(tmc::GSTAT, gs)) { sub(Result::Fail, "GSTAT read failed"); return cur_; }
  value_ = gs;
  zPowered_ = !(gs & tmc::GSTAT_UV_CP);
  sub(zPowered_ ? Result::Pass : Result::Fail, "charge pump %s", zPowered_ ? "OK: 24 V present" : "undervoltage: no 24 V on J2 (or below ~5.5 V)");
  sub(gs & tmc::GSTAT_DRV_ERR ? Result::Fail : Result::Pass, "driver error flag %s", gs & tmc::GSTAT_DRV_ERR ? "SET" : "clear");
  return cur_;
}

Result SelfCheck::chkTmcStandstill() {
  if (!zReady(true)) return cur_;
  z_.configure();
  z_.enable(true);
  delay(60);
  uint32_t ds = 0;
  bool ok = z_.readReg(tmc::DRV_STATUS, ds);
  z_.enable(false);
  value_ = ds;
  if (!ok) { sub(Result::Fail, "DRV_STATUS read failed"); return cur_; }
  bool shortA = ds & (tmc::DS_S2GA | tmc::DS_S2VSA), shortB = ds & (tmc::DS_S2GB | tmc::DS_S2VSB);
  sub(shortA || shortB ? Result::Fail : Result::Pass, "coil short flags: A %s, B %s", shortA ? "SHORT" : "ok", shortB ? "SHORT" : "ok");
  sub(ds & tmc::DS_OT ? Result::Fail : (ds & tmc::DS_OTPW ? Result::Warn : Result::Pass), "temperature %s",
      ds & tmc::DS_OT ? "OVER-TEMP shutdown" : (ds & tmc::DS_OTPW ? "pre-warning (>120 C)" : "ok"));
  return cur_;
}

Result SelfCheck::chkZStepDir() {
  if (!zReady(true)) return cur_;
  z_.configure();
  z_.enable(true);
  delay(20);
  const long oneFullStep = z_.cfg.microsteps;            // MSCNT moves 1024 per electrical cycle = 4 full steps
  // Prime: after power-up or a resolution change MSCNT sits off the 16-microstep grid, and the first step
  // snaps it back on (e.g. -252 instead of -256). One step out and back lines it up before measuring.
  z_.move(oneFullStep, 200);
  z_.move(-oneFullStep, 200);
  delay(5);
  int m0 = mscnt();
  z_.move(oneFullStep, 200);
  delay(5);
  int m1 = mscnt();
  z_.move(-oneFullStep, 200);
  delay(5);
  int m2 = mscnt();
  z_.enable(false);
  if (m0 < 0 || m1 < 0 || m2 < 0) { sub(Result::Fail, "MSCNT read failed"); return cur_; }
  int d = ((m1 - m0 + 512 + 1024) % 1024) - 512;          // signed, -512..511
  value_ = d;
  sub(abs(abs(d) - 256) <= 8 ? Result::Pass : Result::Fail, "STEP: MSCNT %d -> %d, moved %d (expect +/-256)%s", m0, m1, d,
      d == 0 ? "  -> STEP not reaching the driver" : "");
  sub(abs(((m2 - m0 + 512 + 1024) % 1024) - 512) <= 8 ? Result::Pass : Result::Fail, "DIR: back to %d (started %d)%s", m2, m0,
      (m2 != m0 && abs(((m2 - m0 + 512 + 1024) % 1024) - 512) == 512) ? "  -> DIR not reaching the driver" : "");
  out_.printf("  note: DIR high counts MSCNT %s\n", d > 0 ? "up" : "down");
  return cur_;
}

Result SelfCheck::chkZEndstop() {
  int level = digitalRead(pins::Z_MAX);
  bool hit = z_.endstopHit();
  value_ = level;
  sub(hit ? Result::Warn : Result::Pass, "Z-max reads %s = %s%s", level ? "high" : "low", hit ? "TRIGGERED" : "open",
      hit ? "  (head at the top, a normally-closed switch with the active-low setting, or nothing on J5 and R10 "
      "not pulling up)" : "");
  return cur_;
}

Result SelfCheck::chkZMotion() {
  if (!zReady(true)) return cur_;
  if (z_.endstopHit()) { sub(Result::Skip, "Z-max triggered: not moving"); return cur_; }
  bool sc = z_.cfg.spreadCycle;
  z_.cfg.spreadCycle = true;                              // open-load flags are only reliable in SpreadCycle
  z_.configure();
  z_.enable(true);
  delay(20);
  int m0 = mscnt();
  uint32_t flags = 0, ds = 0;
  int reads = 0;
  const long chunk = 64;
  long travel = zTestSteps;
  for (int dir = 1; dir >= -1; dir -= 2) {
    for (long done = 0; done < travel; done += chunk) {
      long n = travel - done < chunk ? travel - done : chunk;
      z_.move(dir * n, zTestSpeed, 1e9f, zTestSpeed);     // constant slow speed, no ramp needed
      if (z_.readReg(tmc::DRV_STATUS, ds)) { flags |= ds; reads++; }
      if (dir > 0 && z_.endstopHit()) { out_.println("  Z-max hit during the move: reversing early"); travel = done + n; break; }
    }
    delay(50);
  }
  int m1 = mscnt();
  z_.enable(false);
  z_.cfg.spreadCycle = sc;
  z_.configure();
  value_ = (float)(flags & 0xFF);
  sub(reads > 0 ? Result::Pass : Result::Fail, "%d status reads during %ld microsteps each way", reads, travel);
  bool olA = flags & tmc::DS_OLA, olB = flags & tmc::DS_OLB;
  sub(olA || olB ? Result::Fail : Result::Pass, "open-load: coil A %s, coil B %s%s", olA ? "OPEN" : "ok", olB ? "OPEN" : "ok",
      olA || olB ? "  -> motor unplugged or a broken coil wire on J6" : "");
  bool sh = flags & (tmc::DS_S2GA | tmc::DS_S2GB | tmc::DS_S2VSA | tmc::DS_S2VSB);
  sub(sh ? Result::Fail : Result::Pass, "short flags during motion %s", sh ? "SET" : "clear");
  sub(m1 == m0 ? Result::Pass : Result::Fail, "returned to start (MSCNT %d -> %d)", m0, m1);
  out_.println("  check by eye: the Z motor turned the same amount each way, smoothly, without skipping");
  return cur_;
}

// ---------------- CR Touch ----------------
Result SelfCheck::chkProbe() {
  if (!probe_) { sub(Result::Skip, "no probe configured"); return cur_; }
  probe_->command(CrTouch::ALARM_RELEASE);
  probe_->command(CrTouch::STOW);
  bool high = probe_->outputHigh();
  value_ = high;
  sub(high ? Result::Warn : Result::Pass, "probe output %s%s", high ? "HIGH" : "low (connected, idle)",
      high ? "  -> nothing on J4 (R8 pulls it up), the probe in alarm (blinking), or wired wrong" : "");
  return cur_;
}

Result SelfCheck::chkProbeCycle() {
  if (!probe_) { sub(Result::Skip, "no probe configured"); return cur_; }
  probe_->command(CrTouch::ALARM_RELEASE);
  probe_->command(CrTouch::STOW);
  if (probe_->outputHigh()) { sub(Result::Skip, "probe output high before starting (see probe)"); return cur_; }
  for (int i = 1; i <= 2; i++) {
    probe_->command(CrTouch::DEPLOY, 600);
    bool alarmDown = probe_->outputHigh();
    sub(alarmDown ? Result::Fail : Result::Pass, "deploy %d: %s", i,
        alarmDown ? "ALARM - pin did not drop (blocked, or probe too close to something)" : "pin down, no alarm");
    probe_->command(CrTouch::STOW, 600);
    bool alarmUp = probe_->outputHigh();
    sub(alarmUp ? Result::Fail : Result::Pass, "stow %d: %s", i, alarmUp ? "ALARM after stow" : "pin up, no alarm");
    if (alarmDown || alarmUp) { probe_->command(CrTouch::ALARM_RELEASE); break; }
  }
  value_ = cur_ == Result::Pass;
  out_.println("  check by eye: the pin dropped and retracted twice");
  return cur_;
}

// ---------------- Wi-Fi ----------------
Result SelfCheck::chkWifi() {
  if (!((WiFi.getMode() & WIFI_MODE_STA) && WiFi.status() == WL_CONNECTED)) {
    sub(Result::Skip, "on the CyanoHead access point: no router signal to measure (W <ssid> <password>, then reset)");
    return cur_;
  }
  long sum = 0;
  int n = 0, mn = 0, mx = -127;
  for (int i = 0; i < 10; i++) {            // 2 s of samples
    int r = WiFi.RSSI();
    if (r != 0) { sum += r; n++; if (n == 1 || r < mn) mn = r; if (r > mx) mx = r; }
    delay(200);
  }
  if (!n) { sub(Result::Fail, "no signal reading"); return cur_; }
  float avg = (float)sum / n;
  value_ = avg;
  // -67 dBm is the usual floor for a dependable link; below -80 expect dropouts
  Result r = avg >= -67 ? Result::Pass : avg >= -80 ? Result::Warn : Result::Fail;
  sub(r, "\"%s\" channel %d: avg %.0f dBm (min %d, max %d)", WiFi.SSID().c_str(), WiFi.channel(), avg, mn, mx);
  return cur_;
}
