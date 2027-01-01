// LightScan.h - what the bed light sensor saw while an LED's square was moved across the pinhole, and what follows from
// it. Plain C++, tested on a PC. Positions in mm relative to where the middle of the square was expected.
#pragma once
#include <math.h>
#include <algorithm>
#include <string>
#include <vector>

struct LightMap {
  static constexpr int N = 13;                    // 13 x 13 points, 0.25 mm apart: 3 x 3 mm
  static constexpr float STEP = 0.25f;
  float v[N][N] = {};                             // [x][y], the sensor's own units, dark light taken off
  static float at(int i) { return (i - (N - 1) / 2) * STEP; }
};

struct LightSquare {
  float dose = 0;                                 // all light in the square, as an average over one pixel
  float level = 0;                                // average of the middle 1 mm
  float offX = 0, offY = 0;                       // middle of the square, from its edges
  float width = 0, height = 0;                    // between the points at half the middle level
  float darkest = 0;                              // darkest over brightest point, in the middle 1.5 mm
  float leanX = 0, leanY = 0;                     // (right half - left half) / average: not 0 = LED beside its aperture
};

// Where a row of readings passes half of level, from the outside in. False = an edge lies outside the row.
inline bool halfEdges(const std::vector<float> &pos, const std::vector<float> &val, float level, float &lo, float &hi) {
  const float half = level / 2;
  const int n = (int)val.size();
  if (n < 3 || !(level > 0) || val[0] >= half || val[n - 1] >= half) return false;
  int a = 1, b = n - 2;
  while (a < n && val[a] < half) a++;
  while (b >= 0 && val[b] < half) b--;
  if (a >= n || b < 0) return false;
  lo = pos[a - 1] + (half - val[a - 1]) / (val[a] - val[a - 1]) * (pos[a] - pos[a - 1]);
  hi = pos[b] + (val[b] - half) / (val[b] - val[b + 1]) * (pos[b + 1] - pos[b]);
  return hi > lo;
}

// Empty = fine, otherwise why the map cannot be used.
inline std::string analyse(const LightMap &m, float pitchMm, LightSquare &q) {
  const int N = LightMap::N;
  q = LightSquare();
  float sum = 0;
  int n = 0;
  for (int i = 0; i < N; i++) for (int j = 0; j < N; j++) {
    sum += m.v[i][j];
    if (fabsf(m.at(i)) < 0.51f && fabsf(m.at(j)) < 0.51f) { q.level += m.v[i][j]; n++; }
  }
  q.level /= n;
  if (!(q.level > 0)) return "no light";
  q.dose = sum * m.STEP * m.STEP / (pitchMm * pitchMm);
  // edges from the average of the middle rows, so one odd reading does not move them
  std::vector<float> pos(N), px(N), py(N);
  for (int i = 0; i < N; i++) {
    pos[i] = m.at(i);
    int c = 0;
    for (int j = 0; j < N; j++) if (fabsf(m.at(j)) < 0.51f) { px[i] += m.v[i][j]; py[i] += m.v[j][i]; c++; }
    px[i] /= c; py[i] /= c;
  }
  float a, b;
  if (!halfEdges(pos, px, q.level, a, b)) return "the square does not fit in the scan in X";
  q.offX = (a + b) / 2; q.width = b - a;
  if (!halfEdges(pos, py, q.level, a, b)) return "the square does not fit in the scan in Y";
  q.offY = (a + b) / 2; q.height = b - a;
  float lo = 1e30f, hi = 0, mean = 0, lx = 0, ly = 0, wx = 0, wy = 0;
  n = 0;
  for (int i = 0; i < N; i++) for (int j = 0; j < N; j++) {
    float x = m.at(i) - q.offX, y = m.at(j) - q.offY, v = m.v[i][j];
    if (fabsf(x) > 0.76f || fabsf(y) > 0.76f) continue;
    lo = std::min(lo, v); hi = std::max(hi, v); mean += v; n++;
  }
  mean /= n;
  q.darkest = lo / hi;
  for (int i = 0; i < N; i++) for (int j = 0; j < N; j++) {     // a fitted slope, so it does not matter how the points fall
    float x = m.at(i) - q.offX, y = m.at(j) - q.offY, v = m.v[i][j];
    if (fabsf(x) > 0.76f || fabsf(y) > 0.76f) continue;
    lx += x * (v - mean); wx += x * x; ly += y * (v - mean); wy += y * y;
  }
  q.leanX = lx / wx / mean; q.leanY = ly / wy / mean;           // change per mm = difference between halves 1 mm apart
  return "";
}

// Exposure times that give every LED's square the same dose. ref = dose to match, 0 = the weakest LED (then returned).
inline std::string matchTrims(const float *dose, int n, float &ref, float *trim) {
  float weakest = dose[0];
  for (int k = 0; k < n; k++) { if (!(dose[k] > 0)) return "LED " + std::to_string(k + 1) + " gives no light"; weakest = std::min(weakest, dose[k]); }
  if (!(ref > 0)) ref = weakest;
  for (int k = 0; k < n; k++) {
    trim[k] = ref / dose[k];
    if (trim[k] < 0.5f || trim[k] > 2) return "LED " + std::to_string(k + 1) + " would need " + std::to_string(trim[k]).substr(0, 4) + " times the exposure: look for a fault, or set light_ref 0 after changing the sensor, the LEDs or the aperture";
  }
  return "";
}
