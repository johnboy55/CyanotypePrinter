// head_sim.cpp - a PC pretending to be the printhead board: the real HeadProtocol, ZAxis and LedDriver code, with a
// Z screw, a switch, a probe and four LEDs made of arithmetic.
#include "../../PrintHead/HeadProtocol.h"
#include <Preferences.h>
#include <esp_timer.h>
#include "world.h"

extern const bool IS_HEAD; const bool IS_HEAD = true;
TwoWire Wire;
LogTee con;
static int pin[64];
static std::atomic<double> zMotor{9}, zMm{9};          // aperture above the machine's own zero: by the motor, and really
static const double TOP_MM = 14, PROBE_MM = 3.0, STEPS = 3200;
static std::atomic<int64_t> onSince[4];

// LED k to the paper under it; the LEDs sit at 0,0  8,2  16,4  24,6 mm
static double gap(double k = 1.5) { return zMm - world->surface(world->x - 1 + 8 * k, world->y - 1 + 2 * k); }

static void ledsChanged() {
  int lit = 0;
  static double x0[4], y0[4], g0[4];
  for (int k = 0; k < 4; k++) if (pin[pins::LED_EN] && pin[pins::GATE[k]]) lit |= 1 << k;
  int was = world->lit.exchange(lit);
  for (int k = 0; k < 4; k++) {
    bool a = was & (1 << k), b = lit & (1 << k);
    if (!a && b) { onSince[k] = nowUs(); x0[k] = world->x; y0[k] = world->y; g0[k] = gap(k); }
    if (a && !b) {
      int i = world->flashes++;
      if (i < 20000) world->flash[i] = {x0[k] - 1, y0[k] - 1, g0[k], k, (uint32_t)(nowUs() - onSince[k]), world->x != x0[k] || world->y != y0[k]};
    }
  }
  if (was && !lit) world->darkAt = nowUs();
}

void pinMode(int, int) {}
void digitalWrite(int p, int v) {
  bool rise = v && !pin[p];
  pin[p] = v;
  if (p == pins::Z_STEP && rise && !pin[pins::Z_EN]) {
    zMotor = zMotor + (pin[pins::Z_DIR] ? 1 : -1) / STEPS;
    zMm = follow(zMm, zMotor, PLAY_Z);
    if (gap() < world->minGap) world->minGap = gap();
  }
  if (p == pins::HEAD_OK) world->headOk = v;
  if (p == pins::LED_EN || (p >= pins::GATE[0] && p <= pins::GATE[3])) ledsChanged();
}
int digitalRead(int p) {
  if (p == pins::Z_MAX) return zMm >= TOP_MM;          // normally closed: high when pressed
  if (p == pins::TMP_ALERT) return world->ledC < 70;
  return pin[p];
}
void analogReadResolution(int) {}
void analogSetPinAttenuation(int, int) {}
uint16_t analogReadMilliVolts(int p) {
  static const int W[4] = {0, 1, 6, 7};
  for (int k = 0; k < 4; k++) if (p == pins::SENSE[k]) return world->lit & (1 << k) ? (uint16_t)(LedDriver::modelAmps(Wire.wiper[W[k]]) * 780) : 0;
  return 0;
}
int TwoWire::endTransmission(bool) {
  if (addr == i2caddr::POT && tx.size() == 2) wiper[tx[0] >> 4] = (tx[0] & 1) << 8 | tx[1];
  return addr == i2caddr::POT || addr == i2caddr::TMP75 || addr == i2caddr::EMC2101 ? 0 : 2;
}
int TwoWire::requestFrom(int a, int n) {
  rx.assign(n, 30); at = 0;
  if (a == i2caddr::TMP75) { int v = (int)(world->ledC * 256); rx[0] = v >> 8; rx[1] = v & 255; }
  return n;
}

// ---- parts that are replaced, because they drive chips ----
bool TmcUart::begin(int, uint32_t) { return true; }
bool TmcUart::write(uint8_t, uint8_t, uint32_t) { return true; }
bool TmcUart::read(uint8_t a, uint8_t r, uint32_t &v) { v = r == tmc::IOIN ? 0x21000000u : 0; return a == 0; }
static bool armed, trig;
void CrTouch::begin() {}
void CrTouch::command(uint16_t us, uint32_t ms) { last_ = us; pin[pins::PROBE_IN] = 0; delay(ms / 20); }
void CrTouch::arm() { armed = true; trig = false; }
void CrTouch::disarm() { armed = false; }
bool CrTouch::latched() const {
  double under = world->surface(world->x - 1 + world->probeDx, world->y - 1 + world->probeDy);
  if (armed && deployed() && zMm - PROBE_MM <= under) trig = true;
  return trig;
}
const char *resultName(Result) { return "PASS"; }
SelfCheck::SelfCheck(LedDriver &d, ZAxis &z, TwoWire &w, Print &o) : drv_(d), z_(z), wire_(w), out_(o) {}
Result SelfCheck::runAll(bool) { passes = 5; return Result::Pass; }
Result SelfCheck::runDark() { passes = 4; return Result::Pass; }
size_t LogTee::write(uint8_t c) { return Serial.write(c); }
size_t LogTee::write(const uint8_t *b, size_t n) { return Serial.write(b, n); }
namespace web { void poll() {} void setBusy(bool, const String &) {} }

struct SimTimer { void (*f)(void *); std::atomic<int> gen{0}; };
int esp_timer_create(const esp_timer_create_args_t *a, esp_timer_handle_t *h) { *h = new SimTimer; (*h)->f = a->callback; return 0; }
int esp_timer_start_once(esp_timer_handle_t t, uint64_t us) {
  int g = ++t->gen;
  std::thread([=] { std::this_thread::sleep_for(std::chrono::microseconds(us)); if (t->gen == g) t->f(nullptr); }).detach();
  return 0;
}
int esp_timer_stop(esp_timer_handle_t t) { t->gen++; return 0; }

int main(int, char **v) {
  world = openWorld(v[1]);
  pin[pins::Z_EN] = 1;
  static LedDriver drv; static ZAxis z; static CrTouch probe; static SelfCheck sc(drv, z, Wire, con); static CheckSummary sum;
  drv.begin(Wire);
  z.cfg.endstopActiveLow = false;
  z.begin(); z.configure();
  headlink::begin(drv, z, probe, sc, sum, Wire);
  while (!world->over) {
    headlink::poll();
    if (world->rebootHead.exchange(0)) { headlink::unhome(); headlink::begin(drv, z, probe, sc, sum, Wire); }
    std::this_thread::sleep_for(std::chrono::microseconds(100));
  }
  _Exit(0);
}
