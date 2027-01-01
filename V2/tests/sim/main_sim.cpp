// main_sim.cpp - a PC pretending to be the main board: the real Printer, Motion, HeadClient and PrintPlan code, moving a
// gantry made of arithmetic. Runs one scenario and checks what reached the paper.
#include "../../MainBoard/Expander.h"
#include "../../MainBoard/HeadClient.h"
#include "../../MainBoard/MainBoard.h"
#include "../../MainBoard/Motion.h"
#include "../../MainBoard/Printer.h"
#include "../../MainBoard/Store.h"
#include "../../MainBoard/TmcBus.h"
#include <Wire.h>
#include <driver/gptimer.h>
#include <soc/gpio_struct.h>
#include <sys/wait.h>
#include <unistd.h>
#include <fcntl.h>
#include <sys/prctl.h>
#include <signal.h>
#include <new>
#include "world.h"

extern const bool IS_HEAD; const bool IS_HEAD = false;
SimGpio GPIO;
static int fails = 0;
#define CHECK(c, ...) do { if (!(c)) if (fails++ < 12) { printf("  FAIL line %d: %s  ", __LINE__, #c); printf(__VA_ARGS__); printf("\n"); } } while (0)

// ---- the gantry ----
static const double LEN_X = 75, LEN_Y = 60;
static std::atomic<int> pinv[64];
static std::atomic<long> motor[3];                          // steps from each motor's home switch
static bool yrStuck = false;
static Settings conf;
static double mm(int i) { return motor[i] / (double)(i ? conf.stepsPerMmY : conf.stepsPerMmX); }
static uint8_t homeNow() { return (mm(0) <= 0) | (mm(1) <= 0) << 1 | (!yrStuck && mm(2) <= 0) << 2; }
static uint8_t farNow() { return (mm(0) >= LEN_X) | (mm(1) >= LEN_Y) << 1 | (mm(2) >= LEN_Y) << 2; }

SimIn::operator uint32_t() const { return (uint32_t)homeNow() << pins::HOME_X | (uint32_t)(world->headOk && world->cable) << pins::HEAD_OK; }
decltype(SimIn1::val)::operator uint32_t() const { return (uint32_t)world->estop << (pins::ESTOP - 32); }
void SimOut::operator=(uint32_t bits) {
  static const int S[3] = {pins::X_STEP, pins::YL_STEP, pins::YR_STEP}, D[3] = {pins::X_DIR, pins::YL_DIR, pins::YR_DIR};
  if (!set || pinv[pins::DRV_EN]) return;
  for (int i = 0; i < 3; i++) if (bits & (1u << S[i])) motor[i] += pinv[D[i]] ? 1 : -1;
  world->x = follow(world->x, mm(0), PLAY_XY); world->y = follow(world->y, mm(1), PLAY_XY);
}
void pinMode(int, int) {}
void digitalWrite(int p, int v) { pinv[p] = v; }
int digitalRead(int p) {
  if (p >= pins::HOME_X && p <= pins::HOME_YR) return homeNow() >> (p - pins::HOME_X) & 1;
  if (p == pins::ESTOP) return world->estop;
  if (p == pins::HEAD_OK) return world->headOk && world->cable;
  return pinv[p];
}

struct gptimer_t { std::atomic<bool> on{false}; int64_t base = 0; std::atomic<uint64_t> alarm{0}; gptimer_event_callbacks_t cb; void *ctx; };
int gptimer_new_timer(const gptimer_config_t *, gptimer_handle_t *h) { *h = new gptimer_t; return 0; }
int gptimer_register_event_callbacks(gptimer_handle_t t, const gptimer_event_callbacks_t *c, void *x) { t->cb = *c; t->ctx = x; return 0; }
int gptimer_enable(gptimer_handle_t t) {
  std::thread([t] {
    while (true) {
      if (!t->on) { std::this_thread::sleep_for(std::chrono::microseconds(100)); continue; }
      int64_t left = t->base + (int64_t)(t->alarm / 10) - nowUs();
      if (left > 300) std::this_thread::sleep_for(std::chrono::microseconds(left - 200));
      if (left > 0) continue;
      uint64_t c = (uint64_t)(nowUs() - t->base) * 10;
      gptimer_alarm_event_data_t e = {c, t->alarm};
      t->cb.on_alarm(t, &e, t->ctx);
    }
  }).detach();
  return 0;
}
int gptimer_start(gptimer_handle_t t) { t->on = true; return 0; }
int gptimer_stop(gptimer_handle_t t) { t->on = false; return 0; }
int gptimer_set_raw_count(gptimer_handle_t t, uint64_t v) { t->base = nowUs() - (int64_t)(v / 10); return 0; }
int gptimer_set_alarm_action(gptimer_handle_t t, const gptimer_alarm_config_t *a) { t->alarm = a->alarm_count; return 0; }

// ---- parts that are replaced, because they drive chips ----
static std::atomic<int> relaysOn{0};
static std::atomic<bool> chipOk{true};
namespace expander {
void begin() {} bool boardOk() { return chipOk; }
void relays(uint8_t m) { relaysOn = m; } uint8_t relayState() { return relaysOn; } void driverFan(bool) {}
}
namespace tmcbus { std::string configure(int, float, float) { return ""; } std::string check() { return ""; } }
static const int W = 5, H = 7;
static uint8_t picture[W * H];
static Lut table;
namespace store {
Settings settings() { return conf; } Lut lut() { return table; }
std::string set(const std::string &k, const std::string &v) { std::string w; setSetting(conf, k, v, &w); return w; }
std::string loadImage(const std::string &, Picture &p) { p.w = W; p.h = H; p.px = (uint8_t *)malloc(W * H); memcpy(p.px, picture, W * H); return ""; }
void freeImage(Picture &p) { free(p.px); p.px = nullptr; }
}

// ---- the light sensor: an AS7331 under a 0.3 mm pinhole, at register level ----
static const double PIN_X = 40.3, PIN_Y = 25.4;             // where it really is; the settings are told something else
static const double AMP[4] = {1, .87, 1.12, .95}, OFF_X[4] = {0, .12, -.08, .05}, OFF_Y[4] = {.05, 0, -.1, .07}, LEAN[4] = {.1, 0, -.15, .05};
static std::atomic<double> brightness{3000};                // uW/cm2 at the sensor
static std::atomic<bool> covered{false};
TwoWire Wire;
static uint8_t osr = 0x42, creg1 = 0xA6, creg2 = 0x40, creg3 = 0x40, reg;
static int firstFlash; static int64_t started; static uint16_t counts; static bool over;
static double light(const Flash &f) {                       // at the pinhole, 1 = the middle of an average LED's square
  double x = PIN_X - (f.x + conf.plan.ledX[f.led] + OFF_X[f.led]), y = PIN_Y - (f.y + conf.plan.ledY[f.led] + OFF_Y[f.led]);
  auto edge = [&](double d) { return .5 * (1 + tanh((1 - fabs(d)) / (.1 + .2 * f.gap))); };
  return AMP[f.led] * edge(x) * edge(y) * (1 + LEAN[f.led] * x) * (1 - .1 * (x * x + y * y));
}
int TwoWire::endTransmission(bool) {
  if (addr != i2caddr::LIGHT) return 2;
  if (tx.empty()) return 0;
  reg = tx[0];
  if (tx.size() < 2) return 0;
  bool config = (osr & 7) == 2;
  if (reg == 0) { osr = tx[1]; if (osr == 0x83) { firstFlash = world->flashes; started = nowUs(); CHECK(!world->lit, "reading started in a flash"); } }
  else if (config) (reg == 6 ? creg1 : reg == 7 ? creg2 : creg3) = tx[1];
  else CHECK(false, "register %d written while measuring", reg);
  return 0;
}
int TwoWire::requestFrom(int, int n) {
  rx.assign(n, 0); at = 0;
  if ((osr & 7) == 2) { rx[0] = reg == 2 ? 0x21 : 0; return n; }
  if (reg == 0) {                                           // status. To save time a reading ends soon after its flash
    bool seen = world->flashes > firstFlash && !world->lit && nowUs() - world->darkAt > 2000;
    if (!seen && nowUs() - started < 128000) { rx[1] = 4; return n; }
    CHECK((creg1 & 15) == 7 && !(creg2 & 8) && (creg3 >> 6) == 1, "wrong mode");
    static unsigned seed = 7;
    double gain = 1 << (11 - (creg1 >> 4)), c = 20 * gain / 64;     // stray light
    over = false;
    for (int i = firstFlash; i < world->flashes && !covered; i++) {
      double p = brightness * light(world->flash[i]) * gain;
      over |= p > 348160;
      c += p * .376 * world->flash[i].us / 128000;
    }
    c *= 1 + .002 * (rand_r(&seed) / (double)RAND_MAX - .5);
    over |= c > 65535;
    counts = (uint16_t)min(c, 65535.0);
    rx[0] = osr; rx[1] = 8 | (over ? 32 : 0);
  } else if (reg == 2) { rx[0] = counts & 255; rx[1] = counts >> 8; }
  return n;
}
static std::string lightCsv;
bool store::writeText(const char *, const std::string &t) { lightCsv = t; return true; }

// ---- scenarios ----
static void waitMs(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
template <class F> static bool until(F f, int ms) { for (int i = 0; i < ms; i++) { if (f()) return true; waitMs(1); } return false; }
static std::string runJob(printer::JobType t, int ms = 40000) {
  printer::Job j; j.type = t; j.file = "test.bmp";
  std::string e = printer::submit(j);
  if (e.size()) return e;
  if (!until([] { return !printer::status().busy; }, ms)) return "HUNG in: " + printer::status().doing;
  return printer::status().error;
}
static bool startPrint() { printer::Job j; j.type = printer::PRINT; j.file = "test.bmp"; return printer::submit(j).empty(); }
static bool idle() { return !printer::status().busy; }

// Adds up what each pixel received and compares it with the exposure table.
static void checkPaper() {
  double got[H][W] = {};
  PrintPlan plan; Image img; img.w = W; img.h = H; img.px = picture;
  std::string why;
  CHECK(plan.begin(img, table, conf.plan, &why), "%s", why.c_str());
  int n = world->flashes;
  double lo[4] = {9, 9, 9, 9}, hi[4] = {}, x0 = 9, x1 = -9, y0 = 9, y1 = -9;
  for (int i = 0; i < n; i++) {
    const Flash &f = world->flash[i];
    double px = (f.x + PLAY_XY - conf.offsetX + plan.minX() + conf.plan.ledX[f.led]) / 2, py = (f.y + PLAY_XY - conf.offsetY + plan.minY() + conf.plan.ledY[f.led]) / 2;
    int c = (int)lround(px), r = (int)lround(py);
    CHECK(!f.moved, "flash %d moved", i);
    CHECK(fabs(px - c) < .02 && fabs(py - r) < .02 && c >= 0 && c < W && r >= 0 && r < H, "flash %d at pixel %.2f, %.2f", i, px, py);
    CHECK(fabs(f.gap + PLAY_Z - conf.gapUm / 1000) < .1, "flash %d gap %.3f mm", i, f.gap);
    if (c >= 0 && c < W && r >= 0 && r < H) got[r][c] += f.us / 1e6;
    lo[f.led] = min(lo[f.led], f.gap); hi[f.led] = max(hi[f.led], f.gap);
    x0 = min(x0, px - c); x1 = max(x1, px - c); y0 = min(y0, py - r); y1 = max(y1, py - r);
  }
  double dz = 0;                                            // every square the same size and in step, in spite of the play
  for (int k = 0; k < 4; k++) dz = max(dz, hi[k] - lo[k]);
  if (conf.bedMap) CHECK(dz < .02, "gap varies by %.3f mm", dz);
  CHECK((x1 - x0) * 2 < .01 && (y1 - y0) * 2 < .01, "squares shift by %.3f, %.3f mm", (x1 - x0) * 2, (y1 - y0) * 2);
  printf("  gap varies by %.3f mm, position by %.3f x %.3f mm, with %.2f mm play in X and Y and %.2f in Z\n", dz, (x1 - x0) * 2, (y1 - y0) * 2, PLAY_XY, PLAY_Z);
  double worst = 0;
  for (int r = 0; r < H; r++) for (int c = 0; c < W; c++) {
    double want = picture[r * W + c] == 255 ? 0 : table.at(255 - picture[r * W + c]);
    worst = max(worst, fabs(got[r][c] - want));
    CHECK(fabs(got[r][c] - want) <= .008 + want * .02, "pixel %d,%d got %.4f s, want %.4f", c, r, got[r][c], want);
  }
  printf("  %d flashes, largest dose error %.2f ms, closest approach %.2f mm\n", n, worst * 1000, (double)world->minGap);
}
static void checkSafe(const char *what) {                   // true after every job, however it ended
  CHECK(world->lit == 0, "%s: LEDs on", what);
  CHECK(!(relaysOn & conf.vacuum), "%s: vacuum left on", what);
  CHECK(world->minGap > .25, "%s: LEDs came within %.2f mm of the paper", what, (double)world->minGap);
}
static void slowExposure() { for (int i = 0; i < 16; i++) table.s[i] = i * .4f; }          // up to 6 s

static void scenario(const std::string &s) {
  std::string e;
  if (s == "print" || s == "noise") {
    if (s == "noise") world->noisePerMillion = 3000;        // one byte in 300
    e = runJob(printer::PRINT, 55000);
    CHECK(e.empty(), "%s", e.c_str());
    checkPaper(); checkSafe("print");
    CHECK(fabs(motion::position(motion::X)) < .01 && fabs(motion::position(motion::Y) - conf.parkY) < .01, "not parked");
    if (s == "noise") { head::State h = head::state(); printf("  %u repeats, %u bad frames\n", h.repeats, h.bad); CHECK(h.repeats > 0, "no noise?"); }
  } else if (s == "cancel" || s == "cut" || s == "estop-lit" || s == "reboot") {
    slowExposure();
    if (s == "reboot") for (float &v : table.s) v /= 4;     // the simulated head notices a restart only between exposures
    conf.bedMap = false;
    CHECK(startPrint(), "refused");
    CHECK(until([] { return world->lit != 0; }, 25000), "never lit: %s", printer::status().error.c_str());
    waitMs(150);
    CHECK(world->lit != 0, "already dark");
    int64_t t = nowUs();
    if (s == "cancel") printer::cancel();
    if (s == "cut") world->cable = 0;
    if (s == "estop-lit") world->estop = 1;
    if (s == "reboot") world->rebootHead = 1;
    CHECK(until([] { return world->lit == 0; }, 3000), "LEDs stayed on");
    int off = (int)((world->darkAt - t) / 1000), limit = s == "cut" ? 320 : s == "reboot" ? 2000 : 60;
    printf("  LEDs off after %d ms\n", off);
    CHECK(off <= limit, "too slow");
    CHECK(until(idle, 15000), "HUNG in %s", printer::status().doing.c_str());
    e = printer::status().error;
    printf("  reported: %s\n", e.c_str());
    CHECK(e.find(s == "cancel" ? "cancelled" : s == "cut" ? "head" : s == "reboot" ? "the printhead" : "EMERGENCY STOP") != std::string::npos, "wrong message");
    checkSafe(s.c_str());
    if (s == "cancel" || s == "reboot") CHECK(fabs(motion::position(motion::X)) < .01, "not parked");
    if (s == "estop-lit") { CHECK(!motion::homed(motion::X), "position trusted after an emergency stop"); CHECK(runJob(printer::HOME).size(), "moved with the emergency stop pressed"); }
    if (s == "cut") { world->cable = 1; waitMs(1500); e = runJob(printer::PRINT); CHECK(e.find("watchdog") != std::string::npos, "%s", e.c_str());
      e = runJob(printer::HEAD_CLEAR); CHECK(e.empty(), "%s", e.c_str()); CHECK(head::problem().empty(), "%s", head::problem().c_str()); }
  } else if (s == "home") {
    e = runJob(printer::HOME);
    CHECK(e.empty(), "%s", e.c_str());
    CHECK(fabs(mm(0) - 1) < .02 && fabs(mm(1) - 1) < .02 && fabs(mm(2) - 1) < .02, "at %.3f %.3f %.3f", mm(0), mm(1), mm(2));
    motor[0] = -20; motor[2] = -10;                         // and again from on top of the switches
    e = runJob(printer::HOME);
    CHECK(e.empty() && fabs(mm(0) - 1) < .02 && fabs(mm(1) - mm(2)) < .02, "%s", e.c_str());
    conf.travelX = conf.travelY = 0;
    CHECK(runJob(printer::PRINT).find("travel not measured") != std::string::npos, "printed without limits");
    e = runJob(printer::MEASURE);
    CHECK(e.empty(), "%s", e.c_str());
    printf("  travel X %.0f Y %.0f\n", conf.travelX, conf.travelY);
    CHECK(conf.travelX > 65 && conf.travelX <= LEN_X - 2 && conf.travelY > 50 && conf.travelY <= LEN_Y - 2, "wrong travel");
  } else if (s == "stuck") {                                // one Y switch never opens
    yrStuck = true;
    e = runJob(printer::HOME);
    printf("  reported: %s\n", e.c_str());
    CHECK(e.find("YR home switch not found") != std::string::npos, "wrong message");
    CHECK(fabs(mm(1) - mm(2)) < 7, "gantry twisted by %.1f mm", fabs(mm(1) - mm(2)));
    CHECK(!motion::homed(motion::Y), "counted as homed");
  } else if (s == "estop-move") {
    e = runJob(printer::HOME);
    CHECK(e.empty(), "%s", e.c_str());
    printer::Job j; j.type = printer::JOG; j.axis = motion::X; j.mm = 60;
    printer::submit(j);
    CHECK(until([] { return motion::moving(motion::X) && mm(0) > 10; }, 8000), "did not move: %s", printer::status().error.c_str());
    world->estop = 1;
    waitMs(3);
    long at = motor[0];
    waitMs(200);
    CHECK(motor[0] == at, "still moving");
    CHECK(until(idle, 3000), "hung");
    CHECK(!motion::enabled() && !motion::homed(motion::X), "motors still on");
    world->estop = 0;
    e = runJob(printer::HOME);
    CHECK(e.empty(), "does not recover: %s", e.c_str());
  } else if (s == "hot") {
    conf.bedMap = false;
    CHECK(startPrint(), "refused");
    CHECK(until([] { return world->flashes > 5; }, 25000), "never lit");
    world->ledC = 66;
    CHECK(until([] { return printer::status().doing.find("warm") != std::string::npos; }, 3000), "no pause");
    int n = world->flashes; waitMs(700);
    CHECK(world->flashes == n, "went on while warm");
    world->ledC = 40;
    CHECK(until(idle, 40000), "hung");
    e = printer::status().error;
    CHECK(e.empty(), "%s", e.c_str());
    checkPaper();
  } else if (s == "refuse") {                               // nothing may move or switch on
    table.s[15] = 60;
    e = runJob(printer::PRINT); CHECK(e.find("over the head's limit") != std::string::npos, "%s", e.c_str());
    table.s[15] = .2f; conf.offsetX = 60;
    e = runJob(printer::PRINT); CHECK(e.find("too wide") != std::string::npos, "%s", e.c_str());
    conf.offsetX = 5; memset(picture, 255, sizeof picture);
    e = runJob(printer::PRINT); CHECK(e.find("blank") != std::string::npos, "%s", e.c_str());
    CHECK(!motion::enabled() && !relaysOn && !world->flashes, "something happened");
  } else if (s == "match" || s == "dim") {                  // the LEDs differ, and the pinhole is not where the settings say
    conf.sensorX = PIN_X + 1.3; conf.sensorY = PIN_Y - .9; conf.accelX = conf.accelY = 4000; conf.settleMs = 2;
    if (s == "dim") brightness = 40;
    std::string trim0 = getSetting(conf, "led_trim");
    e = runJob(s == "dim" ? printer::LIGHT_SCAN : printer::LIGHT_MATCH, 130000);
    CHECK(e.empty(), "%s", e.c_str());
    printf("  %s\n", printer::status().note.c_str());
    CHECK(lightCsv.size() > 4 * 169 * 10, "no map");
    if (s == "match") {
      for (int k = 0; k < 4; k++) { double t = conf.plan.ledTrim[k] * AMP[k] / AMP[1]; CHECK(fabs(t - 1) < .01, "LED %d: trim %.4f leaves it %.1f %% off", k + 1, conf.plan.ledTrim[k], (t - 1) * 100); }
      CHECK(fabs(conf.sensorX - PIN_X - PLAY_XY - .02) < .06 && fabs(conf.sensorY - PIN_Y - PLAY_XY) < .06, "pinhole found at %.2f %.2f", conf.sensorX, conf.sensorY);
    } else CHECK(getSetting(conf, "led_trim") == trim0 && printer::status().note.find("differ by") != std::string::npos, "a scan changed something");
    checkSafe(s.c_str());
  } else if (s == "nolight") {                              // refusals, and a sheet of paper left on the pinhole
    CHECK(runJob(printer::LIGHT_MATCH).find("sensor_x_mm") != std::string::npos, "no position, yet it ran");
    conf.sensorX = 20; conf.sensorY = PIN_Y;
    CHECK(runJob(printer::LIGHT_MATCH).find("cannot bring every LED") != std::string::npos, "out of reach, yet it ran");
    CHECK(!world->flashes && !motion::enabled(), "something happened");
    conf.sensorX = PIN_X; covered = true;
    e = runJob(printer::LIGHT_MATCH, 40000);
    CHECK(e.find("is the pinhole covered") != std::string::npos, "%s", e.c_str());
    covered = false;
    printer::Job j; j.type = printer::LIGHT_MATCH;
    CHECK(printer::submit(j).empty(), "refused");
    int n = world->flashes;
    CHECK(until([&] { return world->flashes > n + 5; }, 30000), "never lit");
    printer::cancel();
    CHECK(until(idle, 15000), "hung");
    CHECK(printer::status().error.find("cancelled") != std::string::npos, "%s", printer::status().error.c_str());
    CHECK(getSetting(conf, "led_trim") == "1,1,1,1", "trims changed");
    checkSafe(s.c_str());
  } else { CHECK(false, "unknown scenario"); }
}

int main(int, char **v) {
  std::string name = v[2], path = "/tmp/uvsim_" + name + "_" + std::to_string(getpid());
  int fd = open(path.c_str(), O_RDWR | O_CREAT | O_EXCL, 0600);
  if (fd < 0 || ftruncate(fd, sizeof(World))) return 2;
  world = openWorld(path.c_str());
  new (world) World();
  conf.stepsPerMmX = 200; conf.stepsPerMmY = 160; conf.travelX = 70; conf.travelY = 55;
  conf.parkY = 40; conf.offsetX = 5; conf.offsetY = 4; conf.speedX = conf.speedY = 60; conf.accelX = conf.accelY = 600; conf.homeSpeed = 15; conf.settleMs = 5;
  conf.probeDx = 12; conf.probeDy = -6;
  world->probeDx = conf.probeDx; world->probeDy = conf.probeDy;
  for (int i = 0; i < W * H; i++) picture[i] = (uint8_t)((i * 37) % 256);
  picture[3] = picture[17] = 255; picture[0] = 0;
  for (int i = 0; i < 16; i++) table.s[i] = .02f + i * .012f;
  table.valid = true;
  motor[0] = lround(12 * conf.stepsPerMmX); motor[1] = lround(20 * conf.stepsPerMmY); motor[2] = lround(21 * conf.stepsPerMmY);
  pid_t head = fork();
  if (!head) { prctl(PR_SET_PDEATHSIG, SIGKILL); execl(v[1], v[1], path.c_str(), (char *)nullptr); _exit(3); }
  motion::begin();
  motion::configure(conf);
  std::thread([] { while (true) { motion::poll(); motion::farSwitches(farNow()); waitMs(5); } }).detach();
  head::begin();
  printer::begin();
  CHECK(until([] { return head::state().online; }, 5000), "no link");
  head::newSession();
  waitMs(300);
  printf("%s\n", name.c_str());
  scenario(name);
  printf("%s: %s\n", name.c_str(), fails ? "FAILED" : "ok");
  fflush(stdout);
  world->over = 1;
  int st; waitpid(head, &st, 0);
  unlink(path.c_str());
  _Exit(fails ? 1 : 0);
}
