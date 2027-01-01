#include "Printer.h"
#include "Expander.h"
#include "HeadClient.h"
#include "LightScan.h"
#include "LightSensor.h"
#include "MainBoard.h"
#include "Motion.h"
#include "Store.h"
#include "TmcBus.h"

using namespace headlink;
using motion::X;
using motion::Y;

namespace printer {

static const float BACKLASH_MM = 0.5f;           // approach the first stop of a line from this far before it
static const int32_t Z_STEP_UM = 5;              // leave Z alone for height changes smaller than this
static const int32_t MAX_BED_SPREAD_UM = 2000;   // a surface less flat than this is a mistake, not a sheet of paper
static const int COOL_MARGIN_C = 6, COOL_BACK_C = 14;     // pause this far below the head's cut-off, go on this far below
static const uint32_t IDLE_OFF_MS = 5 * 60000;   // motors off after this long without a job

static SemaphoreHandle_t lock;
struct Lock { Lock() { xSemaphoreTake(lock, portMAX_DELAY); } ~Lock() { xSemaphoreGive(lock); } };
static TaskHandle_t task;
static Status st;
static Job job;
static bool pending = false;
static std::string stagedFile;
static volatile bool cancelFlag = false;
static bool useHead = false;                     // the running job needs the head healthy
static Settings cfg;                             // copy for the running job

static void doing(const std::string &s) { Lock l; st.doing = s; }

// Asked about every ms while anything is going on.
static const char *trouble() {
  if (cancelFlag) return "cancelled";
  if (motion::estop()) return "EMERGENCY STOP";
  if (!expander::boardOk()) return "the input/relay chip stopped answering";
  if (useHead) {
    static std::string p;
    p = head::problem();
    if (p.size()) return p.c_str();
  }
  return nullptr;
}

static std::string pause(uint32_t ms) {
  uint32_t t0 = millis();
  while (millis() - t0 < ms) { if (const char *w = trouble()) return w; vTaskDelay(1); }
  return "";
}

// ---------------- head requests ----------------
static std::string headError(const char *what, uint8_t s) {
  std::string p = head::problem();
  return std::string("head ") + what + ": " + statusName(s) + (p.size() ? " (" + p + ")" : "");
}

static std::string headWait(const char *what) {
  while (!head::done()) { if (const char *w = trouble()) return w; vTaskDelay(1); }
  uint8_t s = head::status();
  return s == ST_OK ? "" : headError(what, s);
}

static std::string headDo(const char *what, uint8_t type, const Buf &b, uint32_t timeoutMs) {
  if (!head::start(type, b, timeoutMs)) return headError(what, ST_TIMEOUT);
  return headWait(what);
}
static std::string headDo(const char *what, uint8_t type, uint32_t timeoutMs) { return headDo(what, type, Buf(), timeoutMs); }

static std::string headConfig(uint8_t key, int32_t &v) {
  Buf b; b.u8(key);
  std::string e = headDo("settings", MSG_GET_CONFIG, b, 1000);
  KeyValue kv;
  if (e.empty() && !head::reply(kv)) e = "head settings: bad reply";
  v = kv.value;
  return e;
}

// ---------------- steps shared by the jobs ----------------
static std::string driversOn() {
  if (const char *w = trouble()) return w;
  if (!expander::boardOk()) return "the input/relay chip does not answer: no far-end switches";
  motion::configure(cfg);
  static int microsteps = 0;
  static float amps = 0, hold = 0;
  if (microsteps != cfg.microsteps || amps != cfg.motorA || hold != cfg.holdPct) motion::enable(false);    // new settings: start afresh
  microsteps = cfg.microsteps; amps = cfg.motorA; hold = cfg.holdPct;
  if (!motion::enabled()) {
    std::string e = tmcbus::configure(cfg.microsteps, cfg.motorA, cfg.holdPct);
    if (e.size()) return e;
    expander::driverFan(true);
    motion::enable(true);
  }
  return tmcbus::check();
}

// The head must be up before X or Y move: with Z low, a clamp or a curled sheet would meet the LEDs.
static std::string headUp() {
  if (cfg.benchNoHead && !head::state().online) return "";
  head::newSession();
  doing("raising the head");
  return headDo("Z_PARK", MSG_Z_PARK, 60000);
}

static std::string homeXY() {
  doing("homing X and Y");
  std::string e = motion::home(X, trouble);
  return e.size() ? e : motion::home(Y, trouble);
}

static std::string needHomed() { return motion::homed(X) && motion::homed(Y) ? "" : homeXY(); }

static std::string goXY(float x, float y) {
  std::string e = motion::start(Y, y);
  if (e.empty()) e = motion::start(X, x);
  std::string w = motion::wait(e.size() ? [](void) -> const char * { return "stopped"; } : (motion::Check)trouble);
  return e.size() ? e : w;
}

// ---------------- printing ----------------
struct Print {
  store::Picture pic;
  PrintPlan plan;
  Lut lut;
  BedMap map;
  float seconds = 0;
  ~Print() { store::freeImage(pic); }
  // carriage position for a position of the plan: the print's corner nearest home sits at the offset
  float cx(float planX) const { return cfgOffX + planX - plan.minX(); }
  float cy(float planY) const { return cfgOffY + planY - plan.minY(); }
  float cfgOffX = 0, cfgOffY = 0;
};

static uint32_t longest(const Stop &s) { uint32_t m = 0; for (uint32_t t : s.us) m = max(m, t); return m; }

static std::string prepare(const std::string &file, const Settings &s, Print &p) {
  std::string e = store::loadImage(file, p.pic);
  if (e.size()) return e;
  p.lut = store::lut();
  // Every line is approached from the same side, also the one nearest the switches: keep room for that.
  p.cfgOffX = max(s.offsetX, BACKLASH_MM); p.cfgOffY = max(s.offsetY, BACKLASH_MM);
  Image img;
  img.w = p.pic.w; img.h = p.pic.h; img.px = p.pic.px;
  if (!p.plan.begin(img, p.lut, s.plan, &e)) return e;
  if (s.travelX <= 0 || s.travelY <= 0) return "travel not measured yet: run Measure travel";
  char b[96];
  float ex = p.cx(p.plan.maxX()), ey = p.cy(p.plan.maxY());
  if (ex > s.travelX) { snprintf(b, sizeof b, "print is %.0f mm too wide for the bed", ex - s.travelX); return b; }
  if (ey > s.travelY) { snprintf(b, sizeof b, "print is %.0f mm too long for the bed", ey - s.travelY); return b; }
  std::vector<Stop> stops;
  float pitchTime = 2 * sqrtf(s.plan.pitchMm / s.accelX) + s.settleMs / 1000 + 0.02f;      // about, per stop
  for (int i = 0; i < p.plan.lines(); i++) {
    p.plan.line(i, stops);
    for (const Stop &t : stops) p.seconds += longest(t) / 1e6f + pitchTime;
    if (stops.size()) p.seconds += 1;
  }
  return p.seconds > 0 ? "" : "the picture is blank: nothing to print";
}

Preview preview(const std::string &file) {
  Preview v;
  v.file = file;
  Settings s = store::settings();
  Print p;
  v.error = prepare(file, s, p);
  v.widthMm = p.pic.w * s.plan.pitchMm; v.heightMm = p.pic.h * s.plan.pitchMm;
  v.seconds = (uint32_t)p.seconds;
  if (v.error.empty()) v.error = head::problem();
  if (v.error.empty() && motion::estop()) v.error = "EMERGENCY STOP is pressed (or unplugged)";
  return v;
}

// Reference and, if wanted, the height map. Probe positions are kept within the travel; the map covers what it covers
// and is flat beyond its edge.
static std::string probeBed(Print &p) {
  float cX = p.plan.centreLedX(), cY = p.plan.centreLedY();
  auto inX = [](float v) { return constrain(v, 0.0f, cfg.travelX); };
  auto inY = [](float v) { return constrain(v, 0.0f, cfg.travelY); };
  float x0 = inX(p.cx(p.plan.minX()) + cX - cfg.probeDx), x1 = inX(p.cx(p.plan.maxX()) + cX - cfg.probeDx);
  float y0 = inY(p.cy(p.plan.minY()) + cY - cfg.probeDy), y1 = inY(p.cy(p.plan.maxY()) + cY - cfg.probeDy);
  doing("finding the paper height");
  std::string e = goXY((x0 + x1) / 2, (y0 + y1) / 2);
  if (e.empty()) e = headDo("Z_HOME", MSG_Z_HOME, 90000);
  if (e.size() || !cfg.bedMap) return e;
  p.map.x0 = x0 + cfg.probeDx; p.map.x1 = x1 + cfg.probeDx;
  p.map.y0 = y0 + cfg.probeDy; p.map.y1 = y1 + cfg.probeDy;
  p.map.size(cfg.mapSpacing);
  for (int j = 0; j < p.map.ny; j++)
    for (int n = 0; n < p.map.nx; n++) {
      int i = j & 1 ? p.map.nx - 1 - n : n;
      doing("measuring the paper, point " + std::to_string(j * p.map.nx + n + 1) + " of " + std::to_string(p.map.nx * p.map.ny));
      e = goXY(p.map.pointX(i) - cfg.probeDx, p.map.pointY(j) - cfg.probeDy);
      if (e.empty()) e = headDo("Z_PROBE", MSG_Z_PROBE, 60000);
      ZResult z;
      if (e.empty() && !head::reply(z)) e = "head Z_PROBE: bad reply";
      if (e.size()) return e;
      p.map.um[i][j] = z.um;
    }
  p.map.valid = true;
  if (p.map.spread() > MAX_BED_SPREAD_UM)
    return "paper height varies by " + std::string(String(p.map.spread() / 1000.0f, 1).c_str()) + " mm: check that it lies flat";
  return "";
}

static std::string coolDown(float ledC, int32_t tripC) {
  if (ledC < tripC - COOL_MARGIN_C) return "";
  doing("pausing: LEDs too warm");
  while (true) {
    if (const char *w = trouble()) return w;
    int16_t t = head::state().tele.ledC100;              // comes in 4 times a second while the head is idle
    if (t != NO_TEMP && t / 100.0f < tripC - COOL_BACK_C) break;
    vTaskDelay(pdMS_TO_TICKS(100));
  }
  doing("printing");
  return "";
}

static std::string printLines(Print &p, int32_t tripC) {
  std::vector<Stop> stops;
  int32_t lastZ = NO_Z;
  float doneS = 0;
  uint32_t t0 = millis();
  doing("printing");
  bool first = true;
  for (int i = 0; i < p.plan.lines(); i++) {
    { Lock l; st.line = i + 1; st.lines = p.plan.lines(); }
    p.plan.line(i, stops);
    if (stops.empty()) continue;
    std::string e = tmcbus::check();                       // a driver that lost power for a moment has lost steps
    if (e.size()) return e;
    float y = p.cy(p.plan.lineY(i)), x = p.cx(stops[0].xMm), before = p.plan.lineForward(i) ? x - BACKLASH_MM : x + BACKLASH_MM;
    if (first) { e = goXY(motion::position(X), max(0.0f, y - BACKLASH_MM)); first = false; }
    if (e.empty()) e = goXY(constrain(before, 0.0f, cfg.travelX), y);
    if (e.size()) return e;
    for (const Stop &s : stops) {
      x = p.cx(s.xMm);
      Load l;
      int32_t z = p.map.at(x + p.plan.centreLedX(), y + p.plan.centreLedY()) + (int32_t)cfg.gapUm;
      if (lastZ == NO_Z || abs(z - lastZ) >= Z_STEP_UM) { l.zUm = z; lastZ = z; }
      memcpy(l.us, s.us, sizeof l.us);
      Buf b; l.put(b);
      if (!head::start(MSG_LOAD, b, 15000)) return headError("LOAD", ST_TIMEOUT);      // Z moves while X does
      e = motion::start(X, x);
      if (e.empty()) e = motion::wait(trouble);
      if (e.empty()) e = headWait("LOAD");
      if (e.empty()) e = pause((uint32_t)cfg.settleMs);
      if (e.size()) return e;
      uint32_t ms = longest(s) / 1000;
      if (!head::start(MSG_FIRE, Buf(), ms + 1000, ms + 100)) return headError("FIRE", ST_TIMEOUT);
      if ((e = headWait("FIRE")).size()) return e;
      Done d;
      if (!head::reply(d)) return "head FIRE: bad reply";
      for (int k = 0; k < LEDS; k++)                       // the head times each LED itself: check what it says it did
        if (labs((long)d.us[k] - (long)s.us[k]) > 2000 + (long)(s.us[k] / 100)) return "LED " + std::to_string(k + 1) + " was on for the wrong time";
      doneS += longest(s) / 1e6f + 2 * sqrtf(cfg.plan.pitchMm / cfg.accelX) + cfg.settleMs / 1000 + 0.02f;
      float f = min(doneS / p.seconds, 1.0f), run = (millis() - t0) / 1000.0f;
      {
        Lock l;
        st.fraction = f;
        st.secondsLeft = (uint32_t)(f > 0.02f ? run * (1 - f) / f : p.seconds - doneS);
      }
      if (d.ledC100 != NO_TEMP && (e = coolDown(d.ledC100 / 100.0f, tripC)).size()) return e;
    }
    doneS = min(doneS + 1, p.seconds);
  }
  return "";
}

static std::string headCurrents() {
  std::string e;
  for (int k = 0; k < LEDS && e.empty(); k++)
    if (cfg.ledMa[k]) { SetCurrent c; c.ch = k; c.mA = cfg.ledMa[k]; if (c.mA != head::state().tele.mA[k]) { Buf b; c.put(b); e = headDo("LED current", MSG_SET_CURRENT, b, 2000); } }
  return e;
}

// The end of every job that lights LEDs. what = the word for a job that went well.
static std::string finish(std::string e, const char *what) {
  // All of this happens whatever the outcome. V1 left the LEDs on when a print was cancelled mid-exposure.
  motion::watchHead(false);
  bool tried = cancelFlag;
  cancelFlag = false;
  bool dark = e.empty() || head::abort();
  if (!dark) e += ". The head did not confirm that its LEDs are off: look, and switch off the LED supply if in doubt";
  useHead = false;
  doing(e.size() ? (tried ? "cancelling" : "stopping") : "finishing");
  if (!motion::estop() && head::state().online) {
    head::newSession();
    std::string up = headDo("Z_PARK", MSG_Z_PARK, 60000);
    if (up.empty() && motion::homed(X) && motion::homed(Y)) up = goXY(0, min(cfg.parkY, cfg.travelY));
    if (up.size()) e += (e.empty() ? std::string(what) + ", but parking failed: " : ". Parking failed too: ") + up;
  }
  expander::relays(expander::relayState() & (uint8_t)~cfg.vacuum);
  return e;
}

static std::string runPrint(const std::string &file) {
  Print p;
  useHead = true;
  head::newSession();
  doing("checking");
  std::string e = prepare(file, cfg, p);
  if (e.empty()) if (const char *w = trouble()) e = w;
  if (e.empty() && cfg.benchNoHead) e = "bench_no_head is on: printing is switched off";
  int32_t maxMs = 0, tripC = 70;
  if (e.empty()) e = headConfig(K_MAX_EXPOSURE_MS, maxMs);
  if (e.empty()) e = headConfig(K_THERM_TRIP_C, tripC);
  if (e.empty() && p.plan.maxUs() > (uint64_t)maxMs * 1000)
    e = "exposure of " + std::string(String(p.plan.maxUs() / 1e6f, 1).c_str()) + " s per LED is over the head's limit: more passes, or raise max_exposure_ms";
  if (e.empty()) e = headCurrents();
  if (e.size()) return e;                                  // nothing has moved or switched on so far

  motion::watchHead(true);
  e = driversOn();
  if (e.empty()) e = headUp();
  if (e.empty()) e = homeXY();                             // always: cheap, and nothing is assumed about the last job
  if (e.empty()) {
    expander::relays(expander::relayState() | (uint8_t)cfg.vacuum);
    doing("vacuum on");
    e = pause(2000);
  }
  if (e.empty()) e = probeBed(p);
  if (e.empty()) e = printLines(p, tripC);

  return finish(e, "printed");
}

// ---------------- measuring the LEDs over the light sensor in the bed ----------------
// The pinhole is moved through an LED's square point by point. At each point the sensor collects light for a fixed time
// and the LED is flashed inside that time, so what it reports is the dose of one flash, whatever the link's delays.
static const char *const LIGHT_MAP = "/light.csv";
static const uint32_t FLASH_US = 25000;          // short: the LEDs must not warm up while they are measured
static const int FIND_MM = 4;                    // look for the square this far around where it should be
static const float REPEAT_LIMIT = 0.015f;        // two rounds must agree this well before anything is changed

struct LightJob {
  int gain = 1;
  float cx = 0, cy = 0;                          // where the squares really are, compared with the settings
  float trim[LEDS] = {1, 1, 1, 1};
  float dark = 0;
  int brightest = 0;
  // carriage position that puts point (px, py) of LED k's square over the pinhole
  float x(int k, float px) const { return cfg.sensorX - cfg.plan.ledX[k] - cx - px; }
  float y(int k, float py) const { return cfg.sensorY - cfg.plan.ledY[k] - cy - py; }
};

static std::string lightRead(LightJob &q, int k, float &v) {      // k < 0: no flash
  for (int tries = 0; tries < 3; tries++) {
    if (!light::start()) return "the light sensor stopped answering";
    uint32_t t0 = millis();
    float was = 1;                                         // the flash as it was, compared with what was asked for
    if (k >= 0) {
      CalFire c;
      c.ch = k; c.us = (uint32_t)lroundf(FLASH_US * q.trim[k]);
      Buf b; c.put(b);
      std::string e = headDo("CAL_FIRE", MSG_CAL_FIRE, b, 2000);
      CalDone d;
      if (e.empty() && (!head::reply(d) || d.ch != k)) e = "head CAL_FIRE: bad reply";
      if (e.empty() && labs((long)d.us - (long)c.us) > 2000) e = "LED " + std::to_string(k + 1) + " was on for the wrong time";
      if (e.size()) return e;
      was = (float)d.us / c.us;
    }
    bool inTime = millis() - t0 < light::READ_MS * 9 / 10, ok = true;     // else the flash may have outlasted the reading
    while (!light::finished(ok)) {
      if (const char *w = trouble()) return w;
      if (millis() - t0 > light::READ_MS * 2) ok = false;
      if (!ok) break;
      vTaskDelay(1);
    }
    if (!ok) return "the light sensor stopped answering";
    if (!inTime) continue;
    std::string e = light::value(v);
    q.brightest = max(q.brightest, light::raw());
    if (k >= 0) v = (v - q.dark) / was; else q.dark = v;
    return e;
  }
  return "the printhead answers too slowly to measure its LEDs";
}

// Rough search, for a pinhole position that was only measured with a ruler.
static std::string lightFind(LightJob &q, int k) {
  const int N = 2 * FIND_MM + 1;
  float v[N][N], top = 0, sx = 0, sy = 0, sum = 0;
  doing("looking for LED " + std::to_string(k + 1));
  q.brightest = 0;
  std::string e = lightRead(q, -1, v[0][0]);
  for (int j = N - 1; j >= 0; j--)
    for (int i = N - 1; i >= 0; i--) {
      if (e.empty()) e = goXY(q.x(k, i - FIND_MM), q.y(k, j - FIND_MM));
      if (e.empty()) e = pause((uint32_t)cfg.settleMs);
      if (e.empty()) e = lightRead(q, k, v[i][j]);
      if (e.size()) return e;
      top = max(top, v[i][j]);
    }
  if (q.brightest < 30 || top * q.gain < 20) return "no light from LED " + std::to_string(k + 1) + " at the sensor: is the pinhole covered, and are sensor_x_mm and sensor_y_mm right?";
  for (int i = 0; i < N; i++) for (int j = 0; j < N; j++) if (v[i][j] > top / 5) { sum += v[i][j]; sx += v[i][j] * (i - FIND_MM); sy += v[i][j] * (j - FIND_MM); }
  q.cx += sx / sum; q.cy += sy / sum;
  return "";
}

static std::string lightMap(LightJob &q, int k, LightMap &m) {
  for (int j = LightMap::N - 1; j >= 0; j--) {             // every point is approached from the same side, like in a print
    std::string e = goXY(q.x(k, m.at(LightMap::N - 1)) - BACKLASH_MM, q.y(k, m.at(j)));
    float v;
    if (e.empty()) e = lightRead(q, -1, v);
    for (int i = LightMap::N - 1; i >= 0 && e.empty(); i--) {
      e = goXY(q.x(k, m.at(i)), q.y(k, m.at(j)));
      if (e.empty()) e = pause((uint32_t)cfg.settleMs);
      if (e.empty()) e = lightRead(q, k, m.v[i][j]);
    }
    if (e.size()) return e;
  }
  return "";
}

// One LED, measured and judged. offX and offY come back relative to the settings.
static std::string lightLed(LightJob &q, int k, int round, int rounds, LightMap &m, LightSquare &s) {
  doing("LED " + std::to_string(k + 1) + (rounds > 1 ? ", round " + std::to_string(round + 1) + " of " + std::to_string(rounds) : ""));
  std::string e = lightMap(q, k, m);
  if (e.size()) return e;
  e = analyse(m, cfg.plan.pitchMm, s);
  if (e.size()) return "LED " + std::to_string(k + 1) + ": " + e;
  s.offX += q.cx; s.offY += q.cy;
  Serial.printf("  LED %d: dose %.1f, square %.2f x %.2f mm, off by %+.2f %+.2f mm, darkest spot %.0f %%, leans %+.0f %+.0f %%/mm\n", k + 1, s.dose, s.width, s.height,
                s.offX, s.offY, s.darkest * 100, s.leanX * 100, s.leanY * 100);
  return "";
}

static std::string measureLight(bool match, float gapMm, std::string &note) {
  const int rounds = match ? 2 : 1;
  LightJob q;
  useHead = true;
  head::newSession();
  doing("checking");
  if (const char *w = trouble()) return w;
  if (cfg.sensorX <= 0 || cfg.sensorY <= 0) return "set sensor_x_mm and sensor_y_mm first: where the light sensor's pinhole is";
  if (cfg.travelX <= 0 || cfg.travelY <= 0) return "travel not measured yet: run Measure travel";
  float probeX = cfg.sensorX + cfg.sensorProbeDx - cfg.probeDx, probeY = cfg.sensorY - cfg.probeDy, edge = FIND_MM + 2.5f;
  float x0 = probeX, x1 = probeX, y0 = probeY, y1 = probeY;
  for (int k = 0; k < LEDS; k++) {
    x0 = min(x0, q.x(k, edge)); x1 = max(x1, q.x(k, -edge)); y0 = min(y0, q.y(k, edge)); y1 = max(y1, q.y(k, -edge));
    if (!match) q.trim[k] = cfg.plan.ledTrim[k];
  }
  if (x0 < 0 || y0 < 0 || x1 > cfg.travelX || y1 > cfg.travelY) return "the head cannot bring every LED and the probe over the light sensor there";
  std::string e = light::begin(1);
  if (e.empty()) e = headCurrents();
  if (e.size()) return e;                                  // nothing has moved or switched on so far

  motion::watchHead(true);
  e = driversOn();
  if (e.empty()) e = headUp();
  if (e.empty()) e = homeXY();
  doing("finding the sensor's height");
  if (e.empty()) e = goXY(probeX, probeY);
  if (e.empty()) e = headDo("Z_HOME", MSG_Z_HOME, 90000);
  if (e.empty()) e = goXY(q.x(0, FIND_MM) - BACKLASH_MM, q.y(0, FIND_MM) - BACKLASH_MM);
  Buf z; z.i32((int32_t)lroundf(gapMm > 0 ? gapMm * 1000 : cfg.gapUm));
  if (e.empty()) e = headDo("Z_MOVE", MSG_Z_MOVE, z, 30000);
  for (q.gain = 64; e.empty(); q.gain /= 8) {              // unknown brightness: start sensitive
    e = light::begin(q.gain);
    if (e.empty()) e = lightFind(q, 0);
    if (e != light::OVERDRIVEN || q.gain == 1) break;
    e.clear();
  }

  // All LEDs with one sensitivity, because the steps between the sensor's ranges are not exact. Its converter is full
  // when a flash collects 131072 x (flash / reading) counts: aim for well under half, other LEDs may be brighter.
  LightMap map[LEDS];
  LightSquare sq[rounds][LEDS];
  const float full = 131072.0f * FLASH_US / 1000 / light::READ_MS;
  if (e.empty()) {
    float one = (float)q.brightest / q.gain;
    q.gain = 1;
    while (q.gain < 2048 && one * q.gain * 2 < full * 0.4f) q.gain *= 2;
  }
  while (e.empty()) {
    e = light::begin(q.gain);
    Serial.printf("  sensor gain %d\n", q.gain);
    for (int r = 0; r < rounds && e.empty(); r++)          // there and back: a slow drift then hits every LED alike
      for (int n = 0; n < LEDS && e.empty(); n++) { int k = r & 1 ? LEDS - 1 - n : n; e = lightLed(q, k, r, rounds, map[k], sq[r][k]); }
    if (e != light::OVERDRIVEN || q.gain == 1) break;
    e.clear();
    q.gain /= 2;
  }
  e = finish(e, "measured");
  if (e.size()) return e;

  std::string csv = "led,x_mm,y_mm,light\n";
  for (int k = 0; k < LEDS; k++) for (int i = 0; i < LightMap::N; i++) for (int j = 0; j < LightMap::N; j++) {
    char b[48];
    snprintf(b, sizeof b, "%d,%.2f,%.2f,%.2f\n", k + 1, LightMap::at(i), LightMap::at(j), map[k].v[i][j]);
    csv += b;
  }
  std::string noCard = store::writeText(LIGHT_MAP, csv) ? "" : " (map not saved: SD card)";
  float dose[LEDS], lo = 1e30f, hi = 0, midX = 0, midY = 0, dark = 1;
  for (int k = 0; k < LEDS; k++) {
    dose[k] = 0;
    for (int r = 0; r < rounds; r++) { dose[k] += sq[r][k].dose / rounds; midX += sq[r][k].offX / rounds / LEDS; midY += sq[r][k].offY / rounds / LEDS; }
    lo = min(lo, dose[k]); hi = max(hi, dose[k]); dark = min(dark, sq[0][k].darkest);
  }
  for (int k = 0; k < LEDS; k++)
    Serial.printf("  LED %d sits %+.2f %+.2f mm from its place among the four\n", k + 1, sq[0][k].offX - midX, sq[0][k].offY - midY);
  char b[120];
  if (!match) {
    snprintf(b, sizeof b, "LEDs differ by %.1f %%, darkest spot in a square %.0f %%", (hi / lo - 1) * 100, dark * 100);
    note = b + noCard;
    return "";
  }
  float worst = 0, drift = 0;
  for (int k = 0; k < LEDS; k++) drift += sq[1][k].dose / sq[0][k].dose / LEDS;
  for (int k = 0; k < LEDS; k++) worst = max(worst, fabsf(sq[1][k].dose / sq[0][k].dose / drift - 1));
  if (worst > REPEAT_LIMIT) {
    snprintf(b, sizeof b, "two measurements of the same LED differ by %.1f %%: nothing changed. Look for stray light or a loose sensor", worst * 100);
    return b;
  }
  float ref = cfg.lightRef, t[LEDS];
  e = matchTrims(dose, LEDS, ref, t);
  if (e.size()) return e;
  snprintf(b, sizeof b, "%.4f,%.4f,%.4f,%.4f", t[0], t[1], t[2], t[3]);
  e = store::set("led_trim", b);
  if (e.empty()) e = store::set("light_ref", std::to_string(ref));
  if (e.empty()) e = store::set("sensor_x_mm", std::to_string(cfg.sensorX - midX));
  if (e.empty()) e = store::set("sensor_y_mm", std::to_string(cfg.sensorY - midY));
  if (e.size()) return e;
  snprintf(b, sizeof b, "LEDs matched, times x %.3f %.3f %.3f %.3f. They differed by %.1f %%, repeat %.1f %%", t[0], t[1], t[2], t[3], (hi / lo - 1) * 100, worst * 100);
  note = b + noCard;
  return "";
}

// ---------------- the other jobs ----------------
static std::string runJob(const Job &j, std::string &note) {
  std::string e;
  if (j.type == PRINT) { e = runPrint(j.file); if (e.empty()) note = j.file + " printed"; return e; }
  if (j.type == LIGHT_SCAN || j.type == LIGHT_MATCH) return measureLight(j.type == LIGHT_MATCH, j.mm, note);
  if (j.type == HEAD_TEST || j.type == HEAD_CLEAR) {       // must work with a faulty head
    doing(j.type == HEAD_TEST ? "head self-check" : "clearing head faults");
    head::newSession();
    if (j.type == HEAD_CLEAR) { e = headDo("CLEAR", MSG_CLEAR_FAULTS, 3000); if (e.empty()) note = "head faults cleared"; return e; }
    Buf b; b.u8(2);                                        // dark: lights no LED
    e = headDo("self-check", MSG_SELFTEST, b, 60000);
    TestResult t;
    if (e.empty() && head::reply(t)) {
      char s[64];
      snprintf(s, sizeof s, "head: %u pass, %u warn, %u fail, %u skip", t.pass, t.warn, t.fail, t.skip);
      if (t.fail) e = s; else note = s;
    }
    return e;
  }
  if (j.type == HEAD_UP) { head::newSession(); doing("raising the head"); return headDo("Z_PARK", MSG_Z_PARK, 60000); }

  e = driversOn();
  if (e.empty()) e = headUp();
  if (e.size()) return e;
  switch (j.type) {
    case HOME: return homeXY();
    case PARK:
      e = needHomed();
      doing("parking");
      return e.size() ? e : goXY(0, cfg.travelY > 0 ? min(cfg.parkY, cfg.travelY) : cfg.parkY);
    case JOG: {
      e = needHomed();
      if (e.size()) return e;
      doing("moving");
      motion::Axis a = (motion::Axis)j.axis;
      float to = max(0.0f, motion::position(a) + j.mm), far = motion::travel(a);
      return motion::moveTo(a, far > 0 ? min(to, far) : to, trouble);
    }
    case MEASURE: {
      e = homeXY();
      float x = 0, y = 0;
      doing("measuring X travel");
      if (e.empty()) e = motion::measure(X, x, trouble);
      if (e.empty()) e = motion::moveTo(X, 0, trouble);
      doing("measuring Y travel");
      if (e.empty()) e = motion::measure(Y, y, trouble);
      if (e.empty()) e = store::set("travel_x_mm", std::to_string((int)x));
      if (e.empty()) e = store::set("travel_y_mm", std::to_string((int)y));
      if (e.empty()) note = "travel: X " + std::to_string((int)x) + " mm, Y " + std::to_string((int)y) + " mm";
      return e;
    }
    case BED_PROBE: {                                      // bench: reference here, then one probe of the same spot
      e = headDo("Z_HOME", MSG_Z_HOME, 90000);
      if (e.empty()) e = headDo("Z_PROBE", MSG_Z_PROBE, 60000);
      ZResult z;
      if (e.empty() && head::reply(z)) note = "same spot again: " + std::to_string(z.um) + " um (spread " + std::to_string(z.spreadUm) + ")";
      return e;
    }
    default: return "unknown job";
  }
}

static void run(void *) {
  uint32_t lastJob = millis();
  while (true) {
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(1000));
    Job j;
    bool have;
    { Lock l; have = pending; if (have) { j = job; pending = false; } }
    if (!have) {
      if (motion::enabled() && millis() - lastJob > IDLE_OFF_MS) { motion::enable(false); expander::driverFan(false); }
      continue;
    }
    cfg = store::settings();
    useHead = false;
    std::string note, e = runJob(j, note);
    motion::watchHead(false);
    if (e.size()) {
      // A cancelled head move or test must not run on by itself.
      if (j.type != PRINT && !head::done()) head::abort();
      if (!motion::enabled()) expander::driverFan(false);
    }
    Serial.printf("[job] %s\n", e.size() ? e.c_str() : note.size() ? note.c_str() : "ok");
    lastJob = millis();
    Lock l;
    st.busy = st.printing = st.cancelling = false;
    st.error = e; st.note = note; st.doing = "";
    st.finished++;
  }
}

// ---------------- front door ----------------
void begin() {
  lock = xSemaphoreCreateMutex();
  xTaskCreatePinnedToCore(run, "printer", 16384, nullptr, 3, &task, 1);
}

std::string submit(const Job &j) {
  {
    Lock l;
    if (st.busy) return "busy: " + st.doing;
    st = Status{true, j.type == PRINT, false, "starting", j.file, 0, 0, 0, 0, "", "", st.finished};
    job = j;
    pending = true;
    cancelFlag = false;
    stagedFile.clear();
  }
  xTaskNotifyGive(task);
  return "";
}

void cancel() { Lock l; if (st.busy) { st.cancelling = true; cancelFlag = true; } }
Status status() { Lock l; return st; }
void clearError() { Lock l; if (!st.busy) { st.error.clear(); st.note.clear(); } }
void stage(const std::string &file) { Lock l; stagedFile = file; }
std::string staged() { Lock l; return stagedFile; }

}  // namespace printer
