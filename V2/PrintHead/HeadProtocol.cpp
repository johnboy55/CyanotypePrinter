#include "HeadProtocol.h"
#include <Preferences.h>
#include <esp_timer.h>

namespace headlink {

static const uint16_t FW_VERSION = 0x0200;   // 2.0
static const uint32_t LINK_ACTIVE_MS = 1000;
static const uint32_t TELEMETRY_MS = 250;

static HardwareSerial &port = Serial0;       // UART0 on GPIO 43 (TX) / 44 (RX) -> MAX3490

static LedDriver *led;
static ZAxis *z;
static CrTouch *probe;
static SelfCheck *sc;
static CheckSummary *summary;
static TwoWire *wire;

static HeadStateId state = HS_IDLE;
static bool busy = false;                     // a blocking job is running
static volatile bool abortFlag = false;
static bool homedFlag = false;
static int32_t lowestUm = 0;                  // lowest surface found since HOME (the reference itself is 0)
static long zeroSteps = 0, topSteps = 0;      // step positions of z = 0 and of the Z-max switch
static uint32_t faultBits = 0;
static uint32_t lastRx = 0, lastHeartbeat = 0, lastTelemetry = 0;
static bool jobFromLink = false;
static uint8_t txSeq = 0;
static Parser parser;
static Replay replay;
static bool answering = false;                // the next reply belongs to a request: keep a copy of it

static Config cfg;
static const int32_t Z_ACCEL_UM_S2 = 100000;    // 0.1 m/s2: 5 mm/s is reached (and lost) in 0.13 mm
static const int32_t SEEK_MAX_UM_S = 6000;      // no faster towards a switch or the paper: 0.2 mm to slow down in
static const int32_t Z_TAKEUP_UM = 100;         // play in the Z screw and belt that is taken up before a height counts
static const int32_t PROBE_MARGIN_UM = 3000;    // once homed, how far below the reference a surface may be
static uint16_t currentMa[LED_CHANNELS] = {1000, 1000, 1000, 1000};
static struct { bool valid; int32_t zUm; uint32_t us[LED_CHANNELS]; } loaded = {false, 0, {0, 0, 0, 0}};

static const char *KEY_NAMES[K_KEY_COUNT] = {
  "", "usteps_per_mm", "probe_offset_um", "z_gap_um", "z_min_um", "probe_safe_um", "z_travel_um",
  "z_speed_um_s", "probe_speed_um_s", "therm_trip_c", "therm_clear_c", "max_exposure_ms"};
static const int32_t KEY_DEFAULTS[K_KEY_COUNT] = {
  0, 3200, 3000, 500, 300, 8000, 25000, 5000, 1000, 70, 60, 10000};

// ---------------- command log ----------------
static const int LOGN = 40;
static LogEntry logRing[LOGN];
static uint32_t logCount = 0;                 // total entries ever; entry i lives at i % LOGN

static void logAdd(char src, const String &cmd, const String &result, uint32_t took) {
  LogEntry &e = logRing[logCount % LOGN];
  e.ms = millis(); e.src = src; e.cmd = cmd; e.result = result; e.took = took;
  logCount++;
}

static String esc(const String &in) {
  String o;
  for (size_t i = 0; i < in.length(); i++) {
    char c = in[i];
    if (c == '"' || c == '\\') { o += '\\'; o += c; } else if (c == '\n') o += ' '; else o += c;
  }
  return o;
}

String logJson(uint32_t since) {
  String j = "{\"next\":" + String((unsigned long)logCount) + ",\"state\":\"" + stateName() + "\",\"homed\":" +
             (homedFlag ? "true" : "false") + ",\"z\":" + String((long)zUm()) + ",\"faults\":" +
             String((unsigned long)faultBits) + ",\"link\":" + (millis() - lastRx < LINK_ACTIVE_MS && lastRx ? "true" : "false") +
             ",\"rxGood\":" + String((unsigned long)parser.good) + ",\"rxBad\":" + String((unsigned long)parser.bad) + ",\"entries\":[";
  uint32_t first = logCount > LOGN ? logCount - LOGN : 0;
  if (since > first) first = since;
  for (uint32_t i = first; i < logCount; i++) {
    const LogEntry &e = logRing[i % LOGN];
    if (i > first) j += ',';
    j += "{\"t\":" + String((unsigned long)e.ms) + ",\"src\":\"" + String(e.src) + "\",\"cmd\":\"" + esc(e.cmd) +
         "\",\"res\":\"" + esc(e.result) + "\",\"ms\":" + String((unsigned long)e.took) + "}";
  }
  return j + "]}";
}

// ---------------- helpers ----------------
const char *stateName() { return headStateName(state); }
uint32_t faults() { return faultBits; }
bool homed() { return homedFlag; }

static float stepsPerUm() { return cfg.v[K_USTEPS_PER_MM] / 1000.0f; }
static long umToSteps(int32_t um) { return lroundf(um * stepsPerUm()); }
int32_t zUm() { return homedFlag ? (int32_t)lroundf((z->position - zeroSteps) / stepsPerUm()) : 0; }
static float umsToSteps(int32_t umPerS) { float s = umPerS * stepsPerUm(); return s < 20 ? 20 : s; }

static void updateHeadOk() { digitalWrite(pins::HEAD_OK, faultBits ? LOW : HIGH); }
static void setFault(uint32_t bits);

static uint16_t codeFor(uint16_t mA) {
  int best = 0;
  float bestErr = 1e9f;
  for (int c = 0; c <= (int)LedDriver::FULL_SCALE; c++) {
    float e = fabsf(LedDriver::modelAmps(c) * 1000.0f - mA);
    if (e < bestErr) { bestErr = e; best = c; }
  }
  return best;
}

static bool applyCurrents() {               // false: the pot did not take it, so the LED currents are unknown
  bool ok = true;
  for (int ch = 0; ch < LED_CHANNELS; ch++) ok &= led->setCode(ch, codeFor(currentMa[ch]));
  return ok;
}

// The LED driver must answer, and no current may flow while everything is off: a shorted MOSFET would fog the whole
// sheet. Dark, takes a few ms.
static void checkLedDriver() {
  led->allOff();
  bool ok = led->potPresent();
  for (int ch = 0; ch < LED_CHANNELS; ch++) ok &= led->senseAmps(ch) < 0.05f;
  if (!ok) setFault(F_LED_DRIVER);
}

static void loadStore() {
  Preferences p;
  p.begin("head", true);
  for (int k = 1; k < K_KEY_COUNT; k++) cfg.v[k] = p.getInt(KEY_NAMES[k], KEY_DEFAULTS[k]);
  for (int ch = 0; ch < LED_CHANNELS; ch++) currentMa[ch] = p.getUShort(("ma" + String(ch)).c_str(), 1000);
  p.end();
}

static void saveStore() {
  Preferences p;
  p.begin("head", false);
  for (int k = 1; k < K_KEY_COUNT; k++) p.putInt(KEY_NAMES[k], cfg.v[k]);
  for (int ch = 0; ch < LED_CHANNELS; ch++) p.putUShort(("ma" + String(ch)).c_str(), currentMa[ch]);
  p.end();
}

static void configureThermal() {
  // TMP75: 12-bit, comparator mode, ALERT active low; ALERT drops LED_EN in hardware via D3
  auto w16 = [](uint8_t reg, int c) {
    wire->beginTransmission(i2caddr::TMP75); wire->write(reg); wire->write((uint8_t)c); wire->write(0);
    return wire->endTransmission() == 0;
  };
  wire->beginTransmission(i2caddr::TMP75); wire->write(0x01); wire->write(0x60);
  bool ok = wire->endTransmission() == 0;
  ok &= w16(0x02, cfg.v[K_THERM_CLEAR_C]);
  ok &= w16(0x03, cfg.v[K_THERM_TRIP_C]);
  if (!ok) setFault(F_NO_TEMP_SENSOR);
}

static float ledTempC() {
  wire->beginTransmission(i2caddr::TMP75);
  wire->write(0x00);
  if (wire->endTransmission(false) != 0 || wire->requestFrom((int)i2caddr::TMP75, 2) != 2) return NAN;
  int16_t raw = (int16_t)((wire->read() << 8) | wire->read());
  return raw / 256.0f;
}

// ---------------- frames ----------------
static void sendFrame(uint8_t seq, uint8_t type, const Buf &p) {
  uint8_t f[MAX_PAYLOAD + 5];
  size_t n = encodeFrame(f, seq, type, p);
  if (answering && replay.is(seq)) { replay.finish(f, n); answering = false; }
  port.write(f, n);
}

template <class T> static void send(uint8_t seq, uint8_t type, const T &payload) { Buf b; payload.put(b); sendFrame(seq, type, b); }
static void sendAck(uint8_t seq, uint8_t type, Status s) { Ack a; a.type = type; a.status = s; send(seq, MSG_ACK, a); }

static void sendFault() {
  Buf b; b.u32(faultBits);
  sendFrame(txSeq++, MSG_FAULT, b);
}

static void setFault(uint32_t bits) {
  bool fresh = (faultBits & bits) != bits;
  faultBits |= bits;
  updateHeadOk();
  if (fresh && lastRx) sendFault();
}

static void sendHello(uint8_t seq) {
  Hello h;
  h.fw = FW_VERSION; h.leds = LED_CHANNELS; h.maxMa = 1000; h.homed = homedFlag; h.faults = faultBits; h.proto = PROTO_VERSION;
  send(seq, MSG_HELLO, h);
}

static int16_t c100(float t) { return isnan(t) ? NO_TEMP : (int16_t)lroundf(t * 100); }

static void sendTelemetry() {
  Telemetry t;
  t.state = state; t.homed = homedFlag; t.zUm = zUm(); t.faults = faultBits; t.ledC100 = c100(ledTempC());
  wire->beginTransmission(i2caddr::EMC2101); wire->write(0x00);
  if (wire->endTransmission(false) == 0 && wire->requestFrom((int)i2caddr::EMC2101, 1) == 1) t.headC = (int8_t)wire->read();
  for (int ch = 0; ch < LED_CHANNELS; ch++) t.mA[ch] = currentMa[ch];
  send(txSeq++, MSG_TELEMETRY, t);
}

// Shared by idle polling and by running jobs (which only accept HEARTBEAT, ABORT and repeats of their own request).
static void handleFrame(uint8_t seq, uint8_t type, const uint8_t *p, uint8_t n);

static void serviceLink() {
  static uint32_t lastByte = 0;
  while (port.available()) {
    parser.put(port.read());
    lastByte = millis();
    while (parser.next()) {
      lastRx = millis();
      uint8_t seq = parser.seq(), type = parser.type(), n = parser.len(), p[MAX_PAYLOAD];
      memcpy(p, parser.payload(), n);          // a job started here services the link itself, so the parser moves on
      handleFrame(seq, type, p, n);
    }
  }
  if (parser.pending() && millis() - lastByte > 5) parser.idle();
}

// ---------------- jobs ----------------
static bool stopCheck() {                   // called every few ms inside every blocking move
  serviceLink();
  if (jobFromLink) {
    // The main board has gone: stop rather than carry on alone. (The web page is not served during its jobs,
    // because a slow browser would stall the steps.)
    if (!abortFlag && millis() - lastHeartbeat > HEARTBEAT_TIMEOUT_MS) { setFault(F_WATCHDOG); abortFlag = true; }
  } else {
    web::poll();
  }
  return abortFlag;
}

enum StopOn : int { STOP_NEVER, STOP_TOP, STOP_PROBE };
static bool topHit() {                      // three reads in a row, so one spike on the cable is not a switch
  for (int i = 0; i < 3; i++) if (!z->endstopHit()) return false;
  return true;
}
static bool stopPred(void *ctx) {           // called before every step
  static uint32_t last = 0;
  if (abortFlag) return true;
  if (millis() - last >= 5) { last = millis(); if (stopCheck()) return true; }
  switch (*(StopOn *)ctx) {
    case STOP_TOP:   return topHit();
    case STOP_PROBE: return probe->latched();
    default:         return false;
  }
}

// One ramped move. Going up it always stops at Z-max. Returns true if the switch or probe ended it, and then
// trigger holds the exact position of that moment (the axis slows down over a fraction of a mm beyond it).
static bool seek(long steps, int32_t speedUmS, StopOn what, long &trigger) {
  if (what == STOP_PROBE || !homedFlag) speedUmS = min(speedUmS, SEEK_MAX_UM_S);
  return z->seek(steps, umsToSteps(speedUmS), umToSteps(Z_ACCEL_UM_S2), stopPred, &what, trigger);
}

static Status zReady() {
  if (!z->found() && !z->begin()) return ST_NO_DRIVER;
  uint32_t gs = 0, ds = 0;
  if (z->readReg(tmc::GSTAT, gs) && (gs & (tmc::GSTAT_UV_CP | tmc::GSTAT_DRV_ERR))) { setFault(F_Z_DRIVER); return ST_NO_DRIVER; }
  if (z->readReg(tmc::DRV_STATUS, ds) && (ds & (tmc::DS_OT | tmc::DS_S2GA | tmc::DS_S2GB | tmc::DS_S2VSA | tmc::DS_S2VSB))) {
    setFault(F_Z_DRIVER); return ST_NO_DRIVER;
  }
  z->configure();
  z->enable(true);
  return ST_OK;
}

static Status moveSteps(long steps, int32_t speedUmS) {
  if (stopCheck()) return ST_ABORTED;
  long at;
  bool hit = seek(steps, speedUmS, steps > 0 ? STOP_TOP : STOP_NEVER, at);
  if (abortFlag) return ST_ABORTED;
  return hit ? ST_Z_LIMIT : ST_OK;
}

static Status moveToUm(int32_t target) {
  if (!homedFlag) return ST_NOT_HOMED;
  // Measured from the lowest paper found: with a gap under 1 mm, a fixed limit above the reference would refuse every
  // spot where the paper lies a little lower. Keeping clear of the high spots is the main board's job: it has the map.
  if (target < lowestUm + cfg.v[K_Z_MIN_UM]) return ST_Z_LIMIT;
  long targetSteps = zeroSteps + umToSteps(target);
  if (targetSteps > topSteps - umToSteps(500)) return ST_Z_LIMIT;   // keep 0.5 mm off the Z-max switch
  if (probe->deployed()) probe->command(CrTouch::STOW, 300);
  // Always arrive going up: the nut then rests on the same side of its thread, and the same height gives the same gap
  // whether the head came from above or below. Going down overshoots a little first.
  if (targetSteps < z->position) {
    Status s = moveSteps(targetSteps - umToSteps(Z_TAKEUP_UM) - z->position, cfg.v[K_Z_SPEED_UM_S]);
    if (s) return s;
  }
  return moveSteps(targetSteps - z->position, cfg.v[K_Z_SPEED_UM_S]);
}

// One probe touch: fast approach, back off 1 mm, slow second touch. Returns the slow trigger position.
static Status touch(long &trigSteps, long &spread) {
  probe->command(CrTouch::ALARM_RELEASE, 200);
  probe->command(CrTouch::DEPLOY);
  if (probe->outputHigh()) { probe->command(CrTouch::ALARM_RELEASE, 200); setFault(F_PROBE_ALARM); return ST_PROBE_ALARM; }
  // Not homed: search up to z_travel_um. Homed: the surface is where it was, give or take a few mm, so a missed
  // trigger cannot drive the LEDs into the bed. (V1's Z search had no limit at all.)
  long travel = umToSteps(cfg.v[K_Z_TRAVEL_UM]), fast = 0;
  if (homedFlag) travel = z->position - (zeroSteps + umToSteps(cfg.v[K_PROBE_OFFSET_UM] - PROBE_MARGIN_UM));
  if (travel <= 0) return ST_Z_LIMIT;
  probe->arm();
  seek(-travel, cfg.v[K_Z_SPEED_UM_S] / 2, STOP_PROBE, fast);
  bool hit = probe->latched();
  probe->disarm();
  if (abortFlag) return ST_ABORTED;
  if (!hit) { probe->command(CrTouch::STOW); return ST_PROBE_NO_TRIGGER; }
  Status s = moveSteps(fast + umToSteps(1000) - z->position, cfg.v[K_Z_SPEED_UM_S]);
  if (s) return s;
  probe->command(CrTouch::ALARM_RELEASE, 200);
  probe->command(CrTouch::DEPLOY);
  probe->arm();
  seek(-umToSteps(2000), cfg.v[K_PROBE_SPEED_UM_S], STOP_PROBE, trigSteps);
  hit = probe->latched();
  probe->disarm();
  if (abortFlag) return ST_ABORTED;
  if (!hit) { probe->command(CrTouch::STOW); return ST_PROBE_NO_TRIGGER; }
  spread = labs(trigSteps - fast);
  return ST_OK;
}

static Status doHome(int32_t &surfaceBelowTopUm) {
  Status s = zReady();
  if (s) return s;
  if (probe->deployed()) probe->command(CrTouch::STOW, 300);
  homedFlag = false;                          // from here the old reference no longer counts, whatever happens
  long at;
  if (!topHit()) seek(umToSteps(cfg.v[K_Z_TRAVEL_UM]), cfg.v[K_Z_SPEED_UM_S], STOP_TOP, at);
  if (abortFlag) return ST_ABORTED;
  if (!topHit()) return ST_ZMAX_NOT_FOUND;
  s = moveSteps(-umToSteps(1500), cfg.v[K_Z_SPEED_UM_S]);
  if (s) return s;
  if (topHit()) return ST_ZMAX_NOT_FOUND;     // still open 1.5 mm lower: unplugged or broken, not pressed
  bool found = seek(umToSteps(2000), cfg.v[K_PROBE_SPEED_UM_S], STOP_TOP, at);
  if (abortFlag) return ST_ABORTED;
  if (!found) return ST_ZMAX_NOT_FOUND;
  topSteps = at;
  s = moveSteps(-umToSteps(1000), cfg.v[K_Z_SPEED_UM_S]);
  if (s) return s;
  long trig, spread;
  s = touch(trig, spread);
  if (s) return s;
  zeroSteps = trig - umToSteps(cfg.v[K_PROBE_OFFSET_UM]);   // aperture is probe_offset above the surface here
  homedFlag = true;
  lowestUm = 0;
  surfaceBelowTopUm = (int32_t)lroundf((topSteps - zeroSteps) / stepsPerUm());
  probe->command(CrTouch::STOW, 300);
  return moveToUm(cfg.v[K_PROBE_SAFE_UM]);
}

static Status doProbe(int32_t &heightUm, int32_t &spreadUm) {
  if (!homedFlag) return ST_NOT_HOMED;
  Status s = zReady();
  if (s) return s;
  if (zUm() < cfg.v[K_PROBE_SAFE_UM]) { s = moveToUm(cfg.v[K_PROBE_SAFE_UM]); if (s) return s; }
  long trig, spread;
  s = touch(trig, spread);
  if (s) return s;
  heightUm = (int32_t)lroundf((trig - zeroSteps) / stepsPerUm()) - cfg.v[K_PROBE_OFFSET_UM];
  if (heightUm < lowestUm) lowestUm = heightUm;
  spreadUm = (int32_t)lroundf(spread / stepsPerUm());
  probe->command(CrTouch::STOW, 300);
  return moveToUm(cfg.v[K_PROBE_SAFE_UM]);
}

static Status doPark() {
  Status s = zReady();
  if (s) return s;
  if (probe->deployed()) probe->command(CrTouch::STOW, 300);
  if (!homedFlag) {                           // not homed: just rise to the switch
    long at;
    bool hit = topHit() || seek(umToSteps(cfg.v[K_Z_TRAVEL_UM]), cfg.v[K_Z_SPEED_UM_S], STOP_TOP, at);
    if (abortFlag) return ST_ABORTED;
    if (!hit) return ST_ZMAX_NOT_FOUND;
    return moveSteps(-umToSteps(500), cfg.v[K_Z_SPEED_UM_S]);
  }
  return moveSteps(topSteps - umToSteps(1000) - z->position, cfg.v[K_Z_SPEED_UM_S]);
}

// Backstop for the exposure loop below: whatever that loop is stuck in, this timer puts every LED out.
static esp_timer_handle_t offTimer = nullptr;
static volatile bool timerCut = false;
static void hardOff(void *) {
  for (int pin : pins::GATE) digitalWrite(pin, LOW);
  digitalWrite(pins::LED_EN, LOW);
  timerCut = true;
}

struct FireResult { uint32_t us[LED_CHANNELS]; float amps[LED_CHANNELS]; };

// Fire every channel with us[ch] > 0 together; each turns off at its own time. Samples each channel's current
// around the middle of its pulse, only when no other channel is due to switch off within 0.6 ms (keeps timing exact).
static Status fire(const uint32_t us[LED_CHANNELS], FireResult &r) {
  if (faultBits & (F_OVERTEMP | F_NO_TEMP_SENSOR)) return faultBits & F_OVERTEMP ? ST_OVERTEMP : ST_FAULTED;
  if (!digitalRead(pins::TMP_ALERT)) { setFault(F_OVERTEMP); return ST_OVERTEMP; }
  bool on[LED_CHANNELS], measured[LED_CHANNELS];
  for (int ch = 0; ch < LED_CHANNELS; ch++) { r.us[ch] = 0; r.amps[ch] = 0; on[ch] = us[ch] > 0; measured[ch] = !on[ch]; }
  uint32_t longest = 0;
  for (int ch = 0; ch < LED_CHANNELS; ch++) if (us[ch] > longest) longest = us[ch];
  if (!longest) return ST_OK;
  timerCut = false;
  if (esp_timer_start_once(offTimer, (uint64_t)longest + 50000) != ESP_OK) { setFault(F_LED_DRIVER); return ST_LED_FAULT; }
  led->enable(true);
  uint32_t t0 = micros();
  for (int ch = 0; ch < LED_CHANNELS; ch++) if (on[ch]) led->gate(ch, true);
  Status s = ST_OK;
  uint32_t lastService = millis();
  while (true) {
    uint32_t now = micros() - t0;
    bool any = false;
    uint32_t nextOff = UINT32_MAX;
    for (int ch = 0; ch < LED_CHANNELS; ch++) {
      if (!on[ch]) continue;
      if (now >= us[ch]) { led->gate(ch, false); on[ch] = false; r.us[ch] = micros() - t0; continue; }
      any = true;
      if (us[ch] - now < nextOff) nextOff = us[ch] - now;
    }
    if (!any) break;
    if (nextOff > 600) {
      for (int ch = 0; ch < LED_CHANNELS; ch++)
        if (on[ch] && !measured[ch] && now >= us[ch] / 2) { r.amps[ch] = led->senseAmps(ch, 4); measured[ch] = true; break; }
      if (millis() - lastService >= 5) {
        lastService = millis();
        serviceLink();
        if (abortFlag) { s = ST_ABORTED; break; }
        if (jobFromLink && millis() - lastHeartbeat > HEARTBEAT_TIMEOUT_MS) { setFault(F_WATCHDOG); s = ST_FAULTED; break; }
      }
    }
  }
  uint32_t end = micros() - t0;
  led->allOff();
  esp_timer_stop(offTimer);
  if (timerCut) { setFault(F_LED_DRIVER); if (!s) s = ST_LED_FAULT; }
  for (int ch = 0; ch < LED_CHANNELS; ch++) if (on[ch]) r.us[ch] = end;      // cut short by abort / watchdog
  if (!digitalRead(pins::TMP_ALERT)) { setFault(F_OVERTEMP); if (!s) s = ST_OVERTEMP; }
  if (s) return s;
  for (int ch = 0; ch < LED_CHANNELS; ch++) {
    if (us[ch] < 2000 || r.amps[ch] == 0) continue;             // too short to measure
    float want = currentMa[ch] / 1000.0f;
    if (r.amps[ch] < want * 0.5f || r.amps[ch] > want + 0.15f) { setFault(F_LED_CURRENT); s = ST_LED_FAULT; }
  }
  return s;
}

// ---------------- request handling (shared by link and text) ----------------
struct Reply { Status s = ST_OK; String text; };

static void beginJob(HeadStateId st, bool fromLink) { busy = true; state = st; abortFlag = false; jobFromLink = fromLink; lastHeartbeat = millis(); }
static void endJob(HeadStateId st) { busy = false; jobFromLink = false; state = st; z->enable(homedFlag); }   // keep Z holding once homed

static Reply rqHome(bool fromLink) {
  beginJob(HS_HOMING, fromLink);
  int32_t below = 0;
  Reply r; r.s = doHome(below);
  if (r.s) homedFlag = false;
  loaded.valid = false;
  endJob(HS_IDLE);
  r.text = r.s ? "" : "reference set; Z-max is " + String((long)below) + " um above the surface, now at z=" + String((long)zUm());
  return r;
}

static Reply rqProbe(bool fromLink, int32_t &h, int32_t &spread) {
  beginJob(HS_PROBING, fromLink);
  Reply r; r.s = doProbe(h, spread);
  endJob(HS_IDLE);
  if (!r.s) r.text = "height " + String((long)h) + " um (spread " + String((long)spread) + " um)";
  return r;
}

static Reply rqMove(bool fromLink, int32_t target) {
  beginJob(HS_MOVING, fromLink);
  Reply r; r.s = moveToUm(target);
  endJob(loaded.valid ? HS_LOADED : HS_IDLE);
  r.text = "z=" + String((long)zUm()) + " um";
  return r;
}

static Reply rqPark(bool fromLink) {
  beginJob(HS_MOVING, fromLink);
  Reply r; r.s = doPark();
  loaded.valid = false;
  endJob(HS_IDLE);
  r.text = homedFlag ? "parked at z=" + String((long)zUm()) + " um" : "parked at the top (not homed)";
  return r;
}

static Reply rqLoad(bool fromLink, int32_t zTarget, const uint32_t us[LED_CHANNELS]) {
  Reply r;
  for (int ch = 0; ch < LED_CHANNELS; ch++)
    if (us[ch] > (uint32_t)cfg.v[K_MAX_EXPOSURE_MS] * 1000u) { r.s = ST_BAD_ARG; r.text = "exposure over max_exposure_ms"; return r; }
  if (faultBits) { r.s = ST_FAULTED; return r; }
  beginJob(HS_MOVING, fromLink);
  r.s = zTarget == NO_Z ? ST_OK : moveToUm(zTarget);
  loaded.valid = r.s == ST_OK;
  loaded.zUm = zTarget;
  for (int ch = 0; ch < LED_CHANNELS; ch++) loaded.us[ch] = us[ch];
  endJob(loaded.valid ? HS_LOADED : HS_IDLE);
  return r;
}

static Reply rqFire(bool fromLink, FireResult &fr) {
  Reply r;
  if (!loaded.valid) { r.s = ST_NOT_LOADED; return r; }
  beginJob(HS_FIRING, fromLink);
  if (!applyCurrents()) { setFault(F_LED_DRIVER); r.s = ST_LED_FAULT; }
  else r.s = fire(loaded.us, fr);
  loaded.valid = false;
  endJob(HS_IDLE);
  r.text = "z=" + String((long)zUm());
  for (int ch = 0; ch < LED_CHANNELS; ch++)
    r.text += "  CH" + String(ch + 1) + " " + String((unsigned long)fr.us[ch]) + " us " + String(fr.amps[ch], 3) + " A";
  return r;
}

static Reply rqConfig(int key, int32_t value) {
  Reply r;
  // Only reject what can never be right; the sensible range of the rest depends on the machine.
  bool ok = key > 0 && key < K_KEY_COUNT;
  if (key == K_USTEPS_PER_MM) ok &= value >= 50 && value <= 12800;
  else if (key == K_THERM_TRIP_C) ok &= value >= 40 && value <= 80;
  else if (key == K_THERM_CLEAR_C) ok &= value >= 30 && value < cfg.v[K_THERM_TRIP_C];
  else if (key == K_MAX_EXPOSURE_MS) ok &= value >= 1 && value <= 600000;
  else if (key == K_Z_SPEED_UM_S || key == K_PROBE_SPEED_UM_S) ok &= value >= 50 && value <= 20000;
  else if (key == K_Z_TRAVEL_UM) ok &= value >= 1000 && value <= 100000;
  if (!ok) { r.s = ST_BAD_ARG; r.text = "out of range"; return r; }
  cfg.v[key] = value;
  if (key == K_USTEPS_PER_MM || key == K_PROBE_OFFSET_UM) homedFlag = false;     // old positions mean nothing now
  saveStore();
  if (key == K_THERM_TRIP_C || key == K_THERM_CLEAR_C) configureThermal();
  r.text = String(KEY_NAMES[key]) + " = " + String((long)value) + ", saved";
  return r;
}

static Reply rqSetCurrent(int ch, int mA) {
  Reply r;
  if (ch < 0 || ch >= LED_CHANNELS || mA < 0 || mA > 1000) { r.s = ST_BAD_ARG; return r; }
  currentMa[ch] = mA;
  saveStore();
  applyCurrents();
  r.text = "CH" + String(ch + 1) + " " + String(mA) + " mA (code " + String(codeFor(mA)) + "), saved";
  return r;
}

static Reply rqCalFire(bool fromLink, int ch, int mA, uint32_t us, float &amps, uint32_t &actual) {
  Reply r;
  if (ch < 0 || ch >= LED_CHANNELS || mA > 1000 || us == 0 || us > (uint32_t)cfg.v[K_MAX_EXPOSURE_MS] * 1000u) { r.s = ST_BAD_ARG; return r; }
  beginJob(HS_CAL, fromLink);
  bool set = applyCurrents();
  if (mA > 0) set &= led->setCode(ch, codeFor(mA));
  uint32_t t[LED_CHANNELS] = {0, 0, 0, 0};
  t[ch] = us;
  FireResult fr = {};
  if (set) r.s = fire(t, fr);
  else { setFault(F_LED_DRIVER); r.s = ST_LED_FAULT; }
  applyCurrents();
  endJob(loaded.valid ? HS_LOADED : HS_IDLE);
  amps = fr.amps[ch]; actual = fr.us[ch];
  r.text = "CH" + String(ch + 1) + " at " + String(mA ? mA : currentMa[ch]) + " mA for " + String((unsigned long)actual) +
           " us, measured " + String(amps, 3) + " A";
  return r;
}

enum TestKind : uint8_t { TEST_FULL, TEST_QUICK, TEST_DARK };
static Reply rqSelfTest(bool fromLink, TestKind kind) {
  beginJob(HS_SELFTEST, fromLink);
  Result worst = kind == TEST_DARK ? sc->runDark() : sc->runAll(kind == TEST_QUICK);
  summary->pass = sc->passes; summary->warn = sc->warns; summary->fail = sc->fails; summary->skip = sc->skips;
  summary->worst = resultName(worst);
  summary->when = String(kind == TEST_DARK ? "dark" : kind == TEST_QUICK ? "quick" : "full") + " check at " + String((unsigned long)(millis() / 1000)) + " s uptime";
  applyCurrents();
  homedFlag = false;                          // the checks step Z and switch its driver off
  loaded.valid = false;
  endJob(HS_IDLE);
  Reply r;
  r.text = summary->worst + ": " + String(sc->passes) + " pass, " + String(sc->warns) + " warn, " + String(sc->fails) +
           " fail, " + String(sc->skips) + " skip";
  return r;
}

static String faultText(uint32_t f) {
  if (!f) return "none";
  String s;
  for (int i = 0; i < FAULT_BITS; i++) if (f & (1u << i)) { if (s.length()) s += ','; s += faultName(i); }
  return s;
}

static Reply rqClear() {
  faultBits = 0;
  if (!digitalRead(pins::TMP_ALERT)) faultBits |= F_OVERTEMP;    // still hot: stays set
  configureThermal();
  if (!busy) checkLedDriver();
  updateHeadOk();
  Reply r; r.s = faultBits ? ST_FAULTED : ST_OK;
  r.text = faultBits ? "still active: " + faultText(faultBits) : "faults cleared, HEAD_OK high";
  return r;
}

// ---------------- link front-end ----------------
static void handleFrame(uint8_t seq, uint8_t type, const uint8_t *p, uint8_t n) {
  if (type == MSG_HEARTBEAT) { lastHeartbeat = millis(); return; }
  if (type == MSG_ABORT) {
    abortFlag = true;
    if (!busy) { led->allOff(); loaded.valid = false; }
    sendAck(seq, type, ST_OK);
    logAdd('L', "ABORT", "OK", 0);
    return;
  }
  if (type == MSG_GET_INFO) {                 // starts a session, so the main board's numbering starts again too
    if (!busy) replay.clear();
    sendHello(seq);
    return;
  }
  switch (replay.check(seq, type)) {
    case Replay::RUNNING:  return;                                                   // still on it
    case Replay::FINISHED: port.write(replay.frame(), replay.frameLen()); return;    // the answer got lost: same again
    default: break;
  }
  if (busy) { sendAck(seq, type, ST_BUSY); return; }
  replay.start(seq, type);
  answering = true;
  uint32_t t0 = millis();
  struct BusyGuard {                         // web page shows "running" and stops reading hardware during the job
    BusyGuard() { web::setBusy(true, "link command"); }
    ~BusyGuard() { web::setBusy(false); }
  } guard;
  Reply r;
  String cmd;
  ZResult zr;
  switch (type) {
    case MSG_Z_HOME:
      cmd = "Z_HOME";
      r = rqHome(true);
      zr.kind = 1; zr.status = r.s; zr.um = zUm(); send(seq, MSG_Z_RESULT, zr);
      break;
    case MSG_Z_PROBE:
      cmd = "Z_PROBE";
      r = rqProbe(true, zr.um, zr.spreadUm);
      zr.kind = 2; zr.status = r.s; send(seq, MSG_Z_RESULT, zr);
      break;
    case MSG_Z_MOVE: {
      Reader rd(p, n);
      int32_t target = rd.i32();
      if (!rd.ok) { sendAck(seq, type, ST_BAD_ARG); return; }
      cmd = "Z_MOVE " + String((long)target);
      r = rqMove(true, target);
      zr.kind = 3; zr.status = r.s; zr.um = zUm(); send(seq, MSG_Z_RESULT, zr);
      break;
    }
    case MSG_Z_PARK:
      cmd = "Z_PARK";
      r = rqPark(true);
      zr.kind = 4; zr.status = r.s; zr.um = zUm(); send(seq, MSG_Z_RESULT, zr);
      break;
    case MSG_CLEAR_FAULTS: cmd = "CLEAR_FAULTS"; r = rqClear(); sendAck(seq, type, r.s); break;
    case MSG_LOAD: {
      Load l;
      if (!l.get(p, n)) { sendAck(seq, type, ST_BAD_ARG); return; }
      cmd = "LOAD z=" + (l.zUm == NO_Z ? String("-") : String((long)l.zUm)) + " t=" + String((unsigned long)l.us[0]) + "," +
            String((unsigned long)l.us[1]) + "," + String((unsigned long)l.us[2]) + "," + String((unsigned long)l.us[3]);
      r = rqLoad(true, l.zUm, l.us);
      sendAck(seq, type, r.s);
      break;
    }
    case MSG_FIRE: {
      cmd = "FIRE";
      FireResult fr = {};
      r = rqFire(true, fr);
      if (r.s == ST_NOT_LOADED) { sendAck(seq, type, r.s); break; }
      Done d;
      d.status = r.s; d.zUm = zUm(); d.ledC100 = c100(ledTempC());
      for (int ch = 0; ch < LED_CHANNELS; ch++) { d.us[ch] = fr.us[ch]; d.mA[ch] = (uint16_t)lroundf(fr.amps[ch] * 1000); }
      send(seq, MSG_DONE, d);
      break;
    }
    case MSG_SET_CURRENT: {
      SetCurrent c;
      if (!c.get(p, n)) { sendAck(seq, type, ST_BAD_ARG); return; }
      cmd = "SET_CURRENT CH" + String(c.ch + 1) + " " + String(c.mA) + " mA";
      r = rqSetCurrent(c.ch, c.mA);
      sendAck(seq, type, r.s);
      break;
    }
    case MSG_CAL_FIRE: {
      CalFire c;
      if (!c.get(p, n)) { sendAck(seq, type, ST_BAD_ARG); return; }
      cmd = "CAL_FIRE CH" + String(c.ch + 1) + " " + String(c.mA) + " mA " + String((unsigned long)c.us) + " us";
      float amps = 0;
      CalDone d;
      r = rqCalFire(true, c.ch, c.mA, c.us, amps, d.us);
      d.ch = c.ch; d.status = r.s; d.setMa = c.mA ? c.mA : currentMa[c.ch & 3]; d.mA = (uint16_t)lroundf(amps * 1000);
      send(seq, MSG_CAL_DONE, d);
      break;
    }
    case MSG_GET_CAL: {
      Buf b;
      for (int ch = 0; ch < LED_CHANNELS; ch++) b.u16(currentMa[ch]);
      for (int ch = 0; ch < LED_CHANNELS; ch++) b.u8((uint8_t)(codeFor(currentMa[ch]) > 255 ? 255 : codeFor(currentMa[ch])));
      sendFrame(seq, MSG_CAL_INFO, b);
      return;
    }
    case MSG_CONFIG: {
      KeyValue kv;
      if (!kv.get(p, n)) { sendAck(seq, type, ST_BAD_ARG); return; }
      cmd = String("CONFIG ") + String(kv.key) + "=" + String((long)kv.value);
      r = rqConfig(kv.key, kv.value);
      sendAck(seq, type, r.s);
      break;
    }
    case MSG_GET_CONFIG: {
      KeyValue kv;
      kv.key = n ? p[0] : 0;
      if (kv.key == 0 || kv.key >= K_KEY_COUNT) { sendAck(seq, type, ST_BAD_ARG); return; }
      kv.value = cfg.v[kv.key];
      send(seq, MSG_CONFIG_VALUE, kv);
      return;
    }
    case MSG_SELFTEST: {                      // payload: 0 full, 1 quick, 2 dark (no LED lights)
      TestKind k = n && p[0] <= TEST_DARK ? (TestKind)p[0] : TEST_DARK;
      cmd = k == TEST_DARK ? "SELFTEST dark" : k == TEST_QUICK ? "SELFTEST quick" : "SELFTEST full";
      r = rqSelfTest(true, k);
      TestResult t;
      t.pass = sc->passes; t.warn = sc->warns; t.fail = sc->fails; t.skip = sc->skips;
      send(seq, MSG_SELFTEST_RESULT, t);
      break;
    }
    default: sendAck(seq, type, ST_NOT_IMPLEMENTED); return;
  }
  logAdd('L', cmd, String(statusName(r.s)) + (r.text.length() ? " " + r.text : ""), millis() - t0);
  if (type != MSG_LOAD && type != MSG_FIRE) con.printf("[link] %s -> %s %s\n", cmd.c_str(), statusName(r.s), r.text.c_str());
}

// ---------------- text front-end ----------------
static const char *WORDS[] = {"HELP", "HELLO", "STATUS", "HOME", "PROBE", "MOVE", "PARK", "LOAD", "FIRE", "PRINT",
                              "CURRENT", "CAL", "CALINFO", "CONFIG", "SELFTEST", "CLEAR", "ABORT"};

bool isWord(const String &line) {
  int sp = line.indexOf(' ');
  String w = sp < 0 ? line : line.substring(0, sp);
  for (const char *k : WORDS) if (w == k) return true;
  return false;
}

static void help(Print &out) {
  out.println("Head commands (the main board sends the same over the link as binary frames):");
  out.println("  HOME                    Z-max, then probe here: this spot becomes the reference surface (z=0)");
  out.println("  PROBE                   surface height here vs the reference, in um (+ = higher) - one map point");
  out.println("  MOVE <z_um>             aperture to z_um above the reference;  PARK  rise to the top for paper loading");
  out.println("  LOAD <z_um> <us1> <us2> <us3> <us4>   move Z and hold four exposure times (0 = off); FIRE fires them");
  out.println("  PRINT <z_um> <us1> <us2> <us3> <us4>  LOAD then FIRE; z_um = map height + z_gap_um, or - to stay put");
  out.println("  CURRENT <ch> <mA>       set and save a channel's LED current;  CURRENT  lists them");
  out.println("  CAL <ch> <mA> <us>      fire one LED for the main board's light sensor (mA 0 = its saved current)");
  out.println("  CALINFO                 saved currents and pot codes");
  out.println("  CONFIG [<key> <value>]  list or set (and save) Z, probe and thermal settings");
  out.println("  SELFTEST [q|a]          self-check: dark (default), q quick and a full both LIGHT THE LEDS;  STATUS  state, faults, settings");
  out.println("  CLEAR                   clear latched faults (HEAD_OK back high);  ABORT  stop and LEDs off");
}

void text(const String &line, Print &out, char src) {
  String a[8];
  int na = 0, from = 0;
  while (na < 8 && from < (int)line.length()) {
    int sp = line.indexOf(' ', from);
    String t = sp < 0 ? line.substring(from) : line.substring(from, sp);
    t.trim();
    if (t.length()) a[na++] = t;
    if (sp < 0) break;
    from = sp + 1;
  }
  if (!na) return;
  String w = a[0];
  uint32_t t0 = millis();
  Reply r;
  bool logIt = true;
  if (w == "HELP") { help(out); return; }
  else if (w == "HELLO") {
    r.text = "head fw " + String(FW_VERSION >> 8) + "." + String(FW_VERSION & 0xFF) + ", " + String(LED_CHANNELS) +
             " LEDs, max 1000 mA, " + (homedFlag ? "homed" : "not homed") + ", faults " + faultText(faultBits);
    logIt = false;
  } else if (w == "STATUS") {
    out.printf("state %s, %s, z=%ld um, faults: %s, HEAD_OK %s\n", stateName(), homedFlag ? "homed" : "NOT homed",
               (long)zUm(), faultText(faultBits).c_str(), digitalRead(pins::HEAD_OK) ? "high" : "LOW");
    out.printf("link: %s, %lu good / %lu bad frames\n", lastRx && millis() - lastRx < LINK_ACTIVE_MS ? "active" : "idle",
               (unsigned long)parser.good, (unsigned long)parser.bad);
    out.printf("currents: %u %u %u %u mA\n", currentMa[0], currentMa[1], currentMa[2], currentMa[3]);
    if (loaded.valid) out.printf("loaded: z=%ld t=%lu,%lu,%lu,%lu us\n", (long)loaded.zUm, (unsigned long)loaded.us[0],
                                 (unsigned long)loaded.us[1], (unsigned long)loaded.us[2], (unsigned long)loaded.us[3]);
    return;
  } else if (w == "HOME") r = rqHome(false);
  else if (w == "PROBE") { int32_t h, s; r = rqProbe(false, h, s); }
  else if (w == "MOVE") { if (na < 2) { r.s = ST_BAD_ARG; r.text = "MOVE <z_um>"; } else r = rqMove(false, a[1].toInt()); }
  else if (w == "PARK") r = rqPark(false);
  else if (w == "LOAD" || w == "PRINT") {
    if (na < 6) { r.s = ST_BAD_ARG; r.text = w + " <z_um> <us1> <us2> <us3> <us4>"; }
    else {
      uint32_t us[LED_CHANNELS];
      for (int ch = 0; ch < LED_CHANNELS; ch++) us[ch] = (uint32_t)a[2 + ch].toInt();
      r = rqLoad(false, a[1] == "-" ? NO_Z : a[1].toInt(), us);
      if (w == "PRINT" && !r.s) { FireResult fr = {}; r = rqFire(false, fr); }
    }
  } else if (w == "FIRE") { FireResult fr = {}; r = rqFire(false, fr); }
  else if (w == "CURRENT") {
    if (na < 3) { out.printf("currents: %u %u %u %u mA\n", currentMa[0], currentMa[1], currentMa[2], currentMa[3]); return; }
    r = rqSetCurrent(a[1].toInt() - 1, a[2].toInt());
  } else if (w == "CAL") {
    if (na < 4) { r.s = ST_BAD_ARG; r.text = "CAL <ch> <mA> <us>"; }
    else { float amps; uint32_t act; r = rqCalFire(false, a[1].toInt() - 1, a[2].toInt(), (uint32_t)a[3].toInt(), amps, act); }
  } else if (w == "CALINFO") {
    for (int ch = 0; ch < LED_CHANNELS; ch++)
      out.printf("CH%d %u mA, pot code %u (model %.3f A)\n", ch + 1, currentMa[ch], codeFor(currentMa[ch]),
                 LedDriver::modelAmps(codeFor(currentMa[ch])));
    return;
  } else if (w == "CONFIG") {
    if (na >= 3) {
      int k = 0;
      for (int i = 1; i < K_KEY_COUNT; i++) if (a[1] == KEY_NAMES[i]) k = i;
      if (!k) { r.s = ST_BAD_ARG; r.text = "unknown key " + a[1]; }
      else r = rqConfig(k, a[2].toInt());
    } else {
      for (int i = 1; i < K_KEY_COUNT; i++) out.printf("  %-18s %ld\n", KEY_NAMES[i], (long)cfg.v[i]);
      return;
    }
  } else if (w == "SELFTEST") r = rqSelfTest(false, na < 2 ? TEST_DARK : a[1] == "a" ? TEST_FULL : a[1] == "q" ? TEST_QUICK : TEST_DARK);
  else if (w == "CLEAR") r = rqClear();
  else if (w == "ABORT") { requestAbort(); led->allOff(); loaded.valid = false; r.text = "LEDs off"; }
  out.printf("%s %s%s%s\n", r.s ? "ERR" : "OK", r.s ? statusName(r.s) : w.c_str(), r.text.length() ? " " : "", r.text.c_str());
  if (logIt) logAdd(src, line, String(statusName(r.s)) + (r.text.length() ? " " + r.text : ""), millis() - t0);
}

// Also latches a fault when the main board is running things, or it would just carry on with the next exposure.
void requestAbort() {
  abortFlag = true;
  if (lastRx && millis() - lastRx < LINK_ACTIVE_MS) setFault(F_STOPPED);
}

void unhome() { homedFlag = false; loaded.valid = false; }

// ---------------- setup / loop ----------------
void begin(LedDriver &l, ZAxis &zz, CrTouch &p, SelfCheck &s, CheckSummary &sum, TwoWire &w) {
  led = &l; z = &zz; probe = &p; sc = &s; summary = &sum; wire = &w;
  pinMode(pins::HEAD_OK, OUTPUT);
  digitalWrite(pins::HEAD_OK, LOW);
  loadStore();
  applyCurrents();
  configureThermal();
  checkLedDriver();
  esp_timer_create_args_t ta = {};
  ta.callback = hardOff; ta.name = "led_off";
  if (esp_timer_create(&ta, &offTimer) != ESP_OK) setFault(F_LED_DRIVER);
  port.setRxBufferSize(2048);
  port.begin(LINK_BAUD, SERIAL_8N1, pins::LINK_RX, pins::LINK_TX);
  delay(20);
  while (port.available()) port.read();      // drop boot-ROM noise
  updateHeadOk();
  sendHello(txSeq++);
  con.printf("Head link: RS-485 on GPIO 43/44 at 1 Mbaud, HEAD_OK %s. Type HELP for head commands.\n",
             faultBits ? "LOW" : "high");
}

void poll() {
  serviceLink();
  if (!digitalRead(pins::TMP_ALERT)) setFault(F_OVERTEMP);
  if (lastRx && millis() - lastRx < LINK_ACTIVE_MS && millis() - lastTelemetry >= TELEMETRY_MS) {
    lastTelemetry = millis();
    sendTelemetry();
  }
}

}  // namespace headlink
