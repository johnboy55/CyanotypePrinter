// PC tests for the parts of the V2 firmware that do not touch hardware. Run with V2/tests/run.sh
#include <stdio.h>
#include <dirent.h>
#include <fstream>
#include <map>
#include <set>
#include <sstream>
#include "../MainBoard/LightScan.h"
#include "../MainBoard/Bmp.h"
#include "../MainBoard/HeadLink.h"
#include "../MainBoard/PrintPlan.h"
#include "../MainBoard/Settings.h"
#include "../MainBoard/StepProfile.h"
#include "../MainBoard/WifiWhy.h"

static int checks = 0, failed = 0;
#define CHECK(c) do { checks++; if (!(c)) { failed++; printf("FAIL %s:%d  %s\n", __FILE__, __LINE__, #c); } } while (0)
#define NEAR(a, b, tol) do { checks++; double x_ = (a), y_ = (b); if (fabs(x_ - y_) > (tol)) { failed++; \
  printf("FAIL %s:%d  %s = %g, expected %g\n", __FILE__, __LINE__, #a, x_, y_); } } while (0)

static std::string sd = "../../SDCard";
static std::string slurp(const std::string &p) { std::ifstream f(p, std::ios::binary); std::stringstream s; s << f.rdbuf(); return s.str(); }

// ---------------- link ----------------
using namespace headlink;
static std::vector<std::pair<int, std::string>> parse(Parser &p, const std::string &bytes) {
  std::vector<std::pair<int, std::string>> got;
  for (char c : bytes) { p.put((uint8_t)c); while (p.next()) got.push_back({p.type() << 8 | p.seq(), std::string((const char *)p.payload(), p.len())}); }
  return got;
}
static std::string frame(uint8_t seq, uint8_t type, const Buf &b) { uint8_t o[80]; size_t n = encodeFrame(o, seq, type, b); return std::string((char *)o, n); }

static void testLink() {
  CHECK(crc8((const uint8_t *)"123456789", 9) == 0xF4);
  Load l; l.zUm = -1234; l.us[0] = 1000000; l.us[2] = 7;
  Buf b; l.put(b);
  CHECK(b.n == 21);
  std::string f = frame(9, MSG_LOAD, b);
  Parser p;
  auto g = parse(p, "ESP-ROM:esp32s3\r\n\xA5" "garbage" + f + f);          // boot text, a stray sync byte, two frames
  while (p.pending()) { p.idle(); while (p.next()) g.push_back({p.type() << 8 | p.seq(), std::string((const char *)p.payload(), p.len())}); }
  CHECK(g.size() == 2 && g[0].first == (MSG_LOAD << 8 | 9));
  Load m;
  CHECK(!g.empty() && m.get((const uint8_t *)g[0].second.data(), g[0].second.size()) && m.zUm == -1234 && m.us[0] == 1000000 && m.us[1] == 0 && m.us[2] == 7);
  for (size_t i = 0; i < f.size() * 8; i++) {                               // any single flipped bit is caught
    std::string e = f; e[i / 8] ^= (char)(1 << (i % 8));
    Parser q; CHECK(parse(q, e).empty());
  }
  for (int noise = 0; noise < 64; noise++) {                                // a stray A5 with any plausible length never loses frames for good
    Parser q; std::string s = std::string("\xA5") + (char)noise + f + f + f;
    size_t n = parse(q, s).size();
    while (q.pending()) { q.idle(); while (q.next()) n++; }
    CHECK(n == 3);
  }
  Done d; d.status = ST_LED_FAULT; d.us[3] = 4000000; d.zUm = 2000; d.ledC100 = -550; d.mA[3] = 987;
  Buf db; d.put(db); Done e; CHECK(e.get(db.d, db.n) && e.status == ST_LED_FAULT && e.us[3] == 4000000 && e.ledC100 == -550 && e.mA[3] == 987);
  CHECK(!e.get(db.d, db.n - 1));
  Telemetry t; t.zUm = -5; t.headC = -3; Buf tb; t.put(tb); Telemetry u; CHECK(u.get(tb.d, tb.n) && u.zUm == -5 && u.headC == -3);
  Hello h; h.fw = 0x0100; Buf hb; h.put(hb); Hello old; old.proto = 9;
  CHECK(old.get(hb.d, hb.n - 1) && old.proto == 1);                        // the self-check firmware: no version byte = version 1

  Replay r;
  CHECK(r.check(5, MSG_FIRE) == Replay::NEW);
  r.start(5, MSG_FIRE); CHECK(r.check(5, MSG_FIRE) == Replay::RUNNING); CHECK(r.check(6, MSG_FIRE) == Replay::NEW);
  r.finish((const uint8_t *)f.data(), f.size()); CHECK(r.check(5, MSG_FIRE) == Replay::FINISHED && r.frameLen() == f.size());
  CHECK(r.check(5, MSG_LOAD) == Replay::NEW);
}

// ---------------- exposure tables ----------------
static void testLut() {
  DIR *d = opendir((sd + "/calibrations").c_str());
  int n = 0;
  while (dirent *e = readdir(d)) {
    if (e->d_name[0] == '.') continue;
    Lut l; std::string why;
    bool ok = parseLut(slurp(sd + "/calibrations/" + e->d_name), l, &why);
    if (!ok) printf("  %s: %s\n", e->d_name, why.c_str());
    CHECK(ok); n++;
  }
  closedir(d);
  CHECK(n >= 5);
  Lut l; std::string why;
  CHECK(parseLut("0,.1,.2,.3,.4,.5,.6,.7,.8,.9,1,1.1,1.2,1.3,1.4,1.5", l, &why));
  for (int v = 0; v < 256; v++) NEAR(l.at(v), v / 170.0, 1e-5);
  Lut keep = l;
  CHECK(!parseLut("0,1,2", l, &why) && l.s[15] == keep.s[15]);
  CHECK(!parseLut("0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,x", l, &why));
  CHECK(!parseLut("0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,13", l, &why));
  CHECK(!parseLut("0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,nan", l, &why));
  CHECK(!parseLut("0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0", l, &why));
}

// ---------------- planner ----------------
// Plays the plan on paper: every flash lands where the LED really is, and the dose adds up per pixel.
struct Paper { std::map<std::pair<int, int>, std::vector<std::pair<int, uint32_t>>> px; bool offGrid = false; float lo = 1e9, hi = -1e9; };
static Paper play(const PrintPlan &p, const PlanSettings &s) {
  Paper a; std::vector<Stop> st;
  for (int l = 0; l < p.lines(); l++) {
    p.line(l, st);
    float prev = 0;
    for (size_t i = 0; i < st.size(); i++) {
      if (i) CHECK(p.lineForward(l) ? st[i].xMm > prev : st[i].xMm < prev);
      prev = st[i].xMm; a.lo = std::min(a.lo, prev); a.hi = std::max(a.hi, prev);
      bool any = false;
      for (int k = 0; k < 4; k++) if (st[i].us[k]) {
        any = true;
        float c = (st[i].xMm + s.ledX[k]) / s.pitchMm, r = (p.lineY(l) + s.ledY[k]) / s.pitchMm;
        if (fabsf(c - roundf(c)) * s.pitchMm > 0.03f || fabsf(r - roundf(r)) * s.pitchMm > 0.1f) a.offGrid = true;
        a.px[{(int)lroundf(c), (int)lroundf(r)}].push_back({k, st[i].us[k]});
      }
      CHECK(any);
    }
  }
  return a;
}
static void checkPrint(const Image &img, const Lut &lut, const PlanSettings &s) {
  PrintPlan p; std::string why;
  bool ok = p.begin(img, lut, s, &why);
  if (!ok) printf("  %s\n", why.c_str());
  CHECK(ok); if (!ok) return;
  Paper a = play(p, s);
  CHECK(!a.offGrid);
  if (!a.px.empty()) CHECK(a.lo >= p.minX() - 1e-3 && a.hi <= p.maxX() + 1e-3);
  size_t want = 0; bool dosesOk = true, ledsOk = true;
  for (int r = 0; r < img.h; r++) for (int c = 0; c < img.w; c++) {
    uint8_t v = s.invert ? 255 - img.at(c, r) : img.at(c, r);
    auto it = a.px.find({c, r});
    if (v == 0 || lut.at(v) == 0) { if (it != a.px.end()) dosesOk = false; continue; }
    want++;
    if (it == a.px.end()) { dosesOk = false; continue; }
    std::set<int> leds; double sum = 0;
    for (auto &f : it->second) { leds.insert(f.first); sum += f.second / (double)s.ledTrim[f.first]; if (f.second > p.maxUs()) dosesOk = false; }
    if ((int)leds.size() != s.passes || it->second.size() != leds.size()) ledsOk = false;
    if (fabs(sum - lut.at(v) * 1e6) > 8) dosesOk = false;
  }
  CHECK(dosesOk); CHECK(ledsOk); CHECK(a.px.size() == want);               // nothing outside the picture, nothing missing
}

static void testPlan() {
  std::vector<uint8_t> px(13 * 9);
  for (size_t i = 0; i < px.size(); i++) px[i] = (uint8_t)(i * 37);
  px[5] = 255; px[6] = 0;
  Image img{13, 9, px.data()};
  Lut lut, fog; std::string why;
  parseLut("0,.1,.2,.3,.4,.5,.6,.7,.8,.9,1,1.1,1.2,1.3,1.4,1.5", lut, &why);
  parseLut(slurp(sd + "/calibrations/cal_049_to_243.txt"), fog, &why);     // first value is 0.49 s: blank must still stay dark
  for (int passes : {1, 2, 4}) for (bool inv : {false, true}) for (bool bi : {false, true}) {
    PlanSettings s; s.passes = passes; s.invert = inv; s.bidirectional = bi;
    s.ledTrim[0] = 1.25f; s.ledTrim[2] = 0.95f;
    checkPrint(img, lut, s); checkPrint(img, fog, s);
    std::swap(s.ledX[0], s.ledX[3]); std::swap(s.ledX[1], s.ledX[2]); checkPrint(img, lut, s);   // reversed connector
    for (float &y : s.ledY) y = -y;                                                              // head turned round
    checkPrint(img, lut, s);
  }
  PlanSettings v1; for (int k = 0; k < 4; k++) { v1.ledX[k] = 7.0f * k; v1.ledY[k] = -2.0f * k; }   // V1 head: spacing is 3.5 pixels
  checkPrint(img, lut, v1);
  PlanSettings s; PrintPlan p;
  CHECK(p.begin(img, lut, s, &why) && p.lines() == 3);
  NEAR(p.minX(), -24, 1e-4); NEAR(p.maxX(), 24, 1e-4); NEAR(p.minY(), -6, 1e-4); NEAR(p.maxY(), 10, 1e-4);
  CHECK(p.maxUs() == 1500000);
  std::vector<Stop> st; size_t stops = 0, fires = 0;
  std::vector<uint8_t> black(40 * 40, 0); Image solid{40, 40, black.data()};
  p.begin(solid, lut, s, &why);
  for (int l = 0; l < p.lines(); l++) { p.line(l, st); stops += st.size(); for (auto &x : st) for (uint32_t u : x.us) fires += u > 0; }
  CHECK(fires == 40 * 40); CHECK(stops <= 11 * 52);                        // one pass: every pixel once, all four LEDs share stops
  std::vector<uint8_t> white(40 * 40, 255); Image blank{40, 40, white.data()};
  p.begin(blank, fog, s, &why); for (int l = 0; l < p.lines(); l++) { p.line(l, st); CHECK(st.empty()); }
  s.passes = 3; CHECK(!p.begin(img, lut, s, &why));
  s = PlanSettings(); s.ledY[1] = 3; CHECK(!p.begin(img, lut, s, &why));
  s = PlanSettings(); s.passes = 1; s.ledY[3] = 2; CHECK(!p.begin(img, lut, s, &why));   // two LEDs on one row, one row missed
  CHECK(!p.begin(img, Lut(), PlanSettings(), &why));

  BedMap m; m.valid = true; m.x1 = 100; m.y1 = 50;
  for (int i = 0; i < 3; i++) for (int j = 0; j < 3; j++) m.um[i][j] = (int)(10 * m.pointX(i) + 4 * m.pointY(j));
  for (float x = 0; x <= 100; x += 12.5f) for (float y = 0; y <= 50; y += 12.5f) NEAR(m.at(x, y), 10 * x + 4 * y, 1.01);
  CHECK(m.at(-50, -50) == m.at(0, 0) && m.at(500, 500) == m.at(100, 50) && m.spread() == 1200);
  BedMap g; g.valid = true; g.x0 = 10; g.x1 = 810; g.y1 = 200; g.size(150);     // 800 mm wide: more points, never fewer than 3
  CHECK(g.nx == 7 && g.ny == 3);
  for (int i = 0; i < g.nx; i++) for (int j = 0; j < g.ny; j++) g.um[i][j] = (int)(g.pointX(i) - 2 * g.pointY(j));
  for (float x = 10; x <= 810; x += 50) for (float y = 0; y <= 200; y += 25) NEAR(g.at(x, y), x - 2 * y, 1.01);
  CHECK(g.spread() == 1200);
  g.size(20); CHECK(g.nx == 9 && g.ny == 9); g.y1 = g.x1 = 10; g.size(150); CHECK(g.nx == 3 && g.ny == 3);
}

// ---------------- pictures ----------------
struct Mem { std::string s; };
static bool rd(void *c, uint32_t at, void *dst, size_t n) { auto &m = *(Mem *)c; if (at + n > m.s.size()) return false; memcpy(dst, m.s.data() + at, n); return true; }
static void testBmp() {
  DIR *d = opendir((sd + "/prints").c_str());
  int n = 0;
  while (dirent *e = readdir(d)) {
    std::string name = e->d_name;
    if (name.size() < 4 || name.substr(name.size() - 4) != ".bmp") continue;
    Mem m{slurp(sd + "/prints/" + name)}; BmpInfo i; std::string why;
    bool ok = bmpOpen(rd, &m, m.s.size(), i, &why);
    if (!ok) printf("  %s: %s\n", name.c_str(), why.c_str());
    CHECK(ok); if (!ok) continue;
    std::vector<uint8_t> px(i.w * i.h), row(i.stride);
    CHECK(bmpDecode(rd, &m, i, px.data(), row.data(), &why)); n++;
    Mem cut{m.s.substr(0, m.s.size() - 30)}; CHECK(!bmpOpen(rd, &cut, cut.s.size(), i, &why));
  }
  closedir(d);
  CHECK(n >= 10);

  // The LED match picture is only worth something if each block really is printed by one LED.
  Mem m{slurp("../testprints/led_match.bmp")}; BmpInfo i; std::string why;
  CHECK(bmpOpen(rd, &m, m.s.size(), i, &why) && i.w == 52 && i.h == 36);
  std::vector<uint8_t> px(i.w * i.h), row(i.stride);
  CHECK(bmpDecode(rd, &m, i, px.data(), row.data(), &why));
  Lut lut; parseLut("0 1 2 3 4 5 6 7 8 9 10 11 12 13 14 15", lut, &why);
  PlanSettings s; PrintPlan p; Image img{i.w, i.h, px.data()};
  CHECK(p.begin(img, lut, s, &why));
  bool right = true; std::set<int> seen;
  for (auto &h : play(p, s).px) if (h.first.first < 40) { int k = h.first.first / 10; seen.insert(k); right &= h.second.size() == 1 && h.second[0].first == k; }
  CHECK(right && seen.size() == 4);
  Mem q{slurp("../testprints/squares.bmp")};
  CHECK(bmpOpen(rd, &q, q.s.size(), i, &why) && i.w == 40);
}

// ---------------- settings ----------------
static void testSettings() {
  for (const char *f : {"/config/uv.cfg", "/config/print.cfg"}) {
    Settings s; SettingsReport r;
    parseSettings(slurp(sd + f) + "\noffset_x_mm=-20\n", s, r);
    CHECK(r.fromV1); CHECK(s.plan.invert); CHECK(s.offsetX == 0);
    for (int k = 0; k < 4; k++) CHECK(s.plan.ledTrim[k] == 1 && s.plan.ledX[k] == 8 * k);   // V1's LED numbers stay in V1
    CHECK(r.warnings.find("led_scales") != std::string::npos);
  }
  Settings s; std::string why; SettingsReport r;
  CHECK(setSetting(s, "led_x_mm", "24, 16,8 ,0", &why) && s.plan.ledX[0] == 24 && s.plan.ledX[3] == 0);
  CHECK(setSetting(s, "wifi_pass", "a#b;c=d e", &why) && s.wifiPass == "a#b;c=d e");
  CHECK(setSetting(s, "travel_x_mm", "312.5", &why));
  CHECK(!setSetting(s, "passes", "3", &why) && s.plan.passes == 1);
  CHECK(!setSetting(s, "microsteps", "12", &why) && !setSetting(s, "led_x_mm", "1,2,3", &why) && !setSetting(s, "led_x_mm", "1,2,3,4,5", &why));
  CHECK(!setSetting(s, "motor_current_a", "1.5", &why) && !setSetting(s, "z_gap_um", "", &why) && !setSetting(s, "z_gap_um", "nan", &why) && !setSetting(s, "nope", "1", &why));
  CHECK(!setSetting(s, "led_current_ma", "1001,0,0,0", &why) && setSetting(s, "led_current_ma", "1000,990,0,870", &why));
  Settings t; parseSettings(formatSettings(s), t, r);
  CHECK(!r.fromV1 && r.warnings.empty());
  CHECK(formatSettings(t) == formatSettings(s));
  CHECK(formatSettings(s, true).find("a#b") == std::string::npos);
}

// ---------------- steps ----------------
static void testSteps() {
  struct { uint32_t n; float v, a; } cases[] = {{40000, 25600, 64000}, {3200, 32000, 320000}, {640, 6400, 64000}, {200000, 40000, 320000}, {1, 1000, 1000}, {2, 1000, 1000}, {7, 20000, 1000}, {5000, 100, 100000}};
  for (auto &c : cases) {
    StepProfile p; p.start(c.n, c.v, c.a);
    uint64_t total = 0; uint32_t steps = 0, t, first = 0, last = 0, fastest = 0xffffffff; double worst = 0;
    while ((t = p.next())) {
      if (!steps) first = t;
      else worst = std::max(worst, fabs((double)t - last) / std::min(t, last));
      last = t; fastest = std::min(fastest, t); total += t; steps++;
    }
    CHECK(steps == c.n);
    CHECK(fastest >= (uint32_t)(1e7 / c.v));
    double ramp = c.v * (double)c.v / (2 * c.a), want = c.n > 2 * ramp ? c.n / c.v + c.v / c.a : 2 * sqrt(c.n / (double)c.a);
    if (c.n > 100) { NEAR(total / 1e7 / want, 1, 0.03); NEAR((double)last / first, 1, 0.1); CHECK(worst < 0.7); }
  }
  StepProfile p; p.start(100000, 20000, 100000);                            // stopping from full speed takes the ramp, no more
  for (int i = 0; i < 10000; i++) p.next();
  p.stop(); uint32_t n = 0, t, last = 0; while ((t = p.next())) { n++; last = t; }
  NEAR(n, 2000, 60); CHECK(last > 20000);
  p.start(1000, 20000, 100000); for (int i = 0; i < 50; i++) p.next(); p.stop(); n = 0; while (p.next()) n++; NEAR(n, 50, 1);
  p.start(1000, 20000, 100000); p.next(); p.kill(); CHECK(p.next() == 0);
}

// ---------------- the light sensor's scan ----------------
// A square with soft edges, its middle at (ox, oy), brighter to the right by lean per mm and darker towards its corners.
static LightMap square(double amp, double size, double ox, double oy, double lean, double bow, double soft = .12) {
  LightMap m;
  auto edge = [&](double d) { return .5 * (1 + tanh((size / 2 - fabs(d)) / soft)); };
  for (int i = 0; i < m.N; i++) for (int j = 0; j < m.N; j++) {
    double x = m.at(i) - ox, y = m.at(j) - oy;
    m.v[i][j] = (float)(amp * edge(x) * edge(y) * (1 + lean * x) * (1 - bow * (x * x + y * y)));
  }
  return m;
}
static void testLight() {
  LightSquare q; float worst = 0;
  float ref = 0;
  CHECK(analyse(square(1000, 2, 0, 0, 0, 0), 2, q) == ""); ref = q.dose;
  NEAR(q.dose, 1000, 10); NEAR(q.width, 2, .02); NEAR(q.darkest, 1, .04); NEAR(q.leanX, 0, .001);
  for (double ox = -.3; ox <= .3; ox += .05) for (double oy = -.3; oy <= .3; oy += .075) {      // wherever it falls between the points
    CHECK(analyse(square(1000, 2, ox, oy, 0, 0), 2, q) == "");
    NEAR(q.offX, ox, .03); NEAR(q.offY, oy, .03); NEAR(q.width, 2, .06); NEAR(q.height, 2, .06);
    worst = std::max(worst, fabsf(q.dose / ref - 1));
  }
  CHECK(worst < .005f);
  CHECK(analyse(square(1000, 1.9, .1, 0, .1, .08), 2, q) == "");
  NEAR(q.leanX, .1, .01); NEAR(q.leanY, 0, .01); CHECK(q.darkest > .7f && q.darkest < .85f); NEAR(q.width, 1.9, .05);
  CHECK(analyse(square(1000, 2, .8, 0, 0, 0), 2, q).find("in X") != std::string::npos);
  CHECK(analyse(square(1000, 2, 0, -.8, 0, 0), 2, q).find("in Y") != std::string::npos);
  CHECK(analyse(LightMap(), 2, q) == "no light");
  float d[4] = {1000, 800, 1000, 1250}, t[4]; ref = 0;
  CHECK(matchTrims(d, 4, ref, t) == "" && ref == 800); NEAR(t[3], .64, 1e-5); NEAR(t[1], 1, 1e-6);
  for (int k = 0; k < 4; k++) NEAR(t[k] * d[k], 800, .01);
  ref = 900; CHECK(matchTrims(d, 4, ref, t) == "" && ref == 900); NEAR(t[1], 1.125, 1e-5);
  ref = 5000; CHECK(matchTrims(d, 4, ref, t) != ""); d[2] = 0; ref = 0; CHECK(matchTrims(d, 4, ref, t).find("LED 3") == 0);
}

static void testWifi() {
  using namespace wifiwhy;
  CHECK(std::string(meaning(15)).find("password") != std::string::npos && std::string(meaning(201)).find("not found") != std::string::npos);
  CHECK(settingsProblem("net", "12345678") == "" && settingsProblem("net", "") == "");
  CHECK(settingsProblem("", "") != "" && settingsProblem("net", "1234567") != "" && settingsProblem("net", "pass\xc3\xa9word") != "");
  CHECK(settingsProblem("net", "secret1").find("secret1") == std::string::npos);
  CHECK(lookAlike("My Net", "my-net") && !lookAlike("net", "net") && !lookAlike("net", "net2") && !lookAlike("--", "__"));
}

int main(int argc, char **argv) {
  if (argc > 1) sd = argv[1];
  testLink(); testLut(); testPlan(); testBmp(); testSettings(); testSteps(); testLight(); testWifi();
  printf("%d checks, %d failed\n", checks, failed);
  return failed ? 1 : 0;
}
