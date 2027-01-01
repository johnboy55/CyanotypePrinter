#include "PrintPlan.h"
#include <math.h>
#include <stdlib.h>
#include <algorithm>

// ---------------- exposure table ----------------
float Lut::at(uint8_t v) const {
  int i = v / 17;
  if (i >= 15) return s[15];
  return s[i] + (v - i * 17) / 17.0f * (s[i + 1] - s[i]);
}

float Lut::maxSeconds() const {
  float m = 0;
  for (float v : s) m = std::max(m, v);
  return m;
}

bool parseLut(const std::string &text, Lut &out, std::string *why) {
  auto fail = [&](const std::string &m) { if (why) *why = m; return false; };
  Lut l;
  int n = 0;
  const char *p = text.c_str();
  while (true) {
    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' || *p == ',') p++;
    if (!*p) break;
    char *end;
    float v = strtof(p, &end);
    if (end == p) return fail("not a number: " + std::string(p).substr(0, 10));
    if (n == 16) return fail("more than 16 values");
    if (!(v >= 0) || v > 600) return fail("value " + std::to_string(n + 1) + " is outside 0-600 s");
    if (n && v < l.s[n - 1]) return fail("value " + std::to_string(n + 1) + " is lower than the one before");
    l.s[n++] = v;
    p = end;
  }
  if (n != 16) return fail("has " + std::to_string(n) + " values, needs 16");
  if (l.s[15] <= 0) return fail("all values are 0");
  l.valid = true;
  out = l;
  return true;
}

// ---------------- planner ----------------
bool PrintPlan::begin(const Image &img, const Lut &lut, const PlanSettings &s, std::string *why) {
  auto fail = [&](const std::string &m) { if (why) *why = m; lines_ = 0; return false; };
  if (!img.px || img.w < 1 || img.h < 1) return fail("no image");
  if (!lut.valid) return fail("no exposure table loaded");
  if (!(s.pitchMm >= 0.1f && s.pitchMm <= 20)) return fail("mm_per_pixel out of range");
  if (s.passes < 1 || LED_COUNT % s.passes) return fail("passes must be 1, 2 or 4");
  img_ = img; lut_ = lut; s_ = s;
  rowsPerLine_ = LED_COUNT / s.passes;

  int lo = 0, hi = 0;
  for (int k = 0; k < LED_COUNT; k++) {
    float rows = s.ledY[k] / s.pitchMm;
    rowOff_[k] = (int)lroundf(rows);
    if (fabsf(rows - rowOff_[k]) * s.pitchMm > 0.1f)
      return fail("led_y_mm of LED " + std::to_string(k + 1) + " is not a whole number of pixels");
    lo = k ? std::min(lo, rowOff_[k]) : rowOff_[k];
    hi = k ? std::max(hi, rowOff_[k]) : rowOff_[k];
    if (!(s.ledTrim[k] > 0 && s.ledTrim[k] <= 4)) return fail("led_trim out of range");
  }
  // Every row must be passed by exactly `passes` LEDs. The head moves rowsPerLine rows per line, so sort the LEDs by
  // which rows they can reach and count.
  for (int m = 0; m < rowsPerLine_; m++) {
    int n = 0;
    for (int k = 0; k < LED_COUNT; k++) if (((rowOff_[k] - lo) % rowsPerLine_) == m) n++;
    if (n != s.passes) return fail("led_y_mm does not cover every row with passes=" + std::to_string(s.passes));
  }
  firstRow_ = -hi;                                        // the LED furthest ahead starts on row 0
  int lastRow = img.h - 1 - lo;
  lines_ = (lastRow - firstRow_) / rowsPerLine_ + 1;      // enough lines for the LED furthest behind to finish

  float xlo = s.ledX[0], xhi = s.ledX[0], ylo = s.ledY[0], yhi = s.ledY[0];
  for (int k = 1; k < LED_COUNT; k++) {
    xlo = std::min(xlo, s.ledX[k]); xhi = std::max(xhi, s.ledX[k]);
    ylo = std::min(ylo, s.ledY[k]); yhi = std::max(yhi, s.ledY[k]);
  }
  minX_ = -xhi;
  maxX_ = (img.w - 1) * s.pitchMm - xlo;
  cx_ = (xlo + xhi) / 2; cy_ = (ylo + yhi) / 2;
  double longest = 0;
  for (int k = 0; k < LED_COUNT; k++) longest = std::max(longest, (double)lut.maxSeconds() * s.ledTrim[k] / s.passes);
  if (longest > 600) return fail("exposure too long");
  maxUs_ = (uint32_t)(longest * 1e6 + 0.5);
  return true;
}

float PrintPlan::lineY(int line) const { return (firstRow_ + line * rowsPerLine_) * s_.pitchMm; }

uint32_t PrintPlan::dose(int led, uint8_t v) const {
  if (s_.invert) v = 255 - v;
  if (v == 0) return 0;      // blank is always dark, even with tables whose first value is not 0 (V1 PR 5)
  return (uint32_t)((double)lut_.at(v) * s_.ledTrim[led] / s_.passes * 1e6 + 0.5);
}

void PrintPlan::line(int line, std::vector<Stop> &out) const {
  out.clear();
  if (line < 0 || line >= lines_) return;
  struct Hit { int32_t x; uint8_t led; uint32_t us; };     // x in um, so equal positions compare equal
  std::vector<Hit> hits;
  for (int k = 0; k < LED_COUNT; k++) {
    int r = firstRow_ + line * rowsPerLine_ + rowOff_[k];
    if (r < 0 || r >= img_.h) continue;
    for (int c = 0; c < img_.w; c++) {
      uint32_t us = dose(k, img_.at(c, r));
      if (us) hits.push_back({(int32_t)lroundf((c * s_.pitchMm - s_.ledX[k]) * 1000), (uint8_t)k, us});
    }
  }
  std::sort(hits.begin(), hits.end(), [](const Hit &a, const Hit &b) { return a.x < b.x; });
  // LEDs due within 0.02 mm of each other share a stop. When LED spacing is a whole number of pixels that is all of them.
  int32_t at = 0;
  for (const Hit &h : hits) {
    if (out.empty() || h.x - at > 20 || out.back().us[h.led]) {
      Stop st = {};
      st.xMm = h.x / 1000.0f;
      at = h.x;
      out.push_back(st);
    }
    out.back().us[h.led] = h.us;
  }
  if (!lineForward(line)) std::reverse(out.begin(), out.end());
}

// ---------------- bed map ----------------
void BedMap::size(float spacingMm) {
  auto points = [&](float mm) { return std::min(std::max((int)ceilf(mm / spacingMm - 0.001f) + 1, 3), MAX); };
  nx = points(x1 - x0); ny = points(y1 - y0);
}

int32_t BedMap::at(float x, float y) const {
  if (!valid) return 0;
  auto cell = [](float v, float a, float b, int n, int &i) {
    float t = b > a ? (v - a) / (b - a) * (n - 1) : 0;
    t = std::min(std::max(t, 0.0f), (float)(n - 1));
    i = std::min((int)t, n - 2);
    return t - i;
  };
  int i, j;
  float tx = cell(x, x0, x1, nx, i), ty = cell(y, y0, y1, ny, j);
  float v = (1 - tx) * (1 - ty) * um[i][j] + tx * (1 - ty) * um[i + 1][j] + (1 - tx) * ty * um[i][j + 1] + tx * ty * um[i + 1][j + 1];
  return (int32_t)lroundf(v);
}

int32_t BedMap::spread() const {
  int32_t lo = um[0][0], hi = um[0][0];
  for (int i = 0; i < nx; i++) for (int j = 0; j < ny; j++) { lo = std::min(lo, um[i][j]); hi = std::max(hi, um[i][j]); }
  return hi - lo;
}
