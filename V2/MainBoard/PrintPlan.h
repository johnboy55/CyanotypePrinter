// PrintPlan.h - turns a grayscale image into head stops and LED on-times. Plain C++, no Arduino.
//
// Coordinates: paper (0,0) is the centre of the image's top-left pixel; column c is at c * pitch in X, row r at
// r * pitch in Y. LED k sits at (ledX[k], ledY[k]) relative to the head, in the same directions as machine X and Y.
// With the carriage at C, LED k is over paper point C + led[k] (the print offset is added later, by the engine).
//
// Nothing here assumes 2 mm pixels, 7 mm spacing or which LED leads: the V1 code did, and a changed head or a
// reversed connector silently shifted the print. LED positions are plain numbers in the config.
#pragma once
#include <stdint.h>
#include <string>
#include <vector>

constexpr int LED_COUNT = 4;

struct Image {
  int w = 0, h = 0;
  const uint8_t *px = nullptr;                    // 0 = black, 255 = white, row 0 at the top
  uint8_t at(int c, int r) const { return px[(size_t)r * w + c]; }
};

// The 16-entry exposure table, seconds for gray levels 0, 17, 34 ... 255. Same files as V1.
struct Lut {
  float s[16] = {};
  bool valid = false;
  float at(uint8_t v) const;                      // linear between entries
  float maxSeconds() const;
};
// Needs exactly 16 numbers, none negative, never decreasing, at most 600 s. On error *why says what is wrong and the
// table in out is left alone.
bool parseLut(const std::string &text, Lut &out, std::string *why);

struct PlanSettings {
  float pitchMm = 2.0f;
  int passes = 1;                                 // each pixel gets its dose in this many parts, from different LEDs
  bool invert = true;                             // true: black in the picture = most exposure
  bool bidirectional = false;                     // false: every line runs in the same direction (hides X backlash)
  float ledX[LED_COUNT] = {0, 8, 16, 24};
  float ledY[LED_COUNT] = {0, 2, 4, 6};
  float ledTrim[LED_COUNT] = {1, 1, 1, 1};        // exposure time multiplier per LED
};

struct Stop {
  float xMm;                                      // carriage X
  uint32_t us[LED_COUNT];                         // 0 = LED stays off
};

class PrintPlan {
public:
  // Checks the settings against the head geometry. False = cannot print like this, *why says what to change.
  bool begin(const Image &img, const Lut &lut, const PlanSettings &s, std::string *why);

  int lines() const { return lines_; }
  float lineY(int line) const;                    // carriage Y
  bool lineForward(int line) const { return !s_.bidirectional || !(line & 1); }
  // Stops of one line in travel order; stops where no LED fires are left out (empty result = skip the line).
  void line(int line, std::vector<Stop> &out) const;

  float minX() const { return minX_; }            // carriage travel the print needs
  float maxX() const { return maxX_; }
  float minY() const { return lineY(0); }
  float maxY() const { return lineY(lines_ - 1); }
  float centreLedX() const { return cx_; }        // middle of the LED group, for looking up the bed map
  float centreLedY() const { return cy_; }
  uint32_t maxUs() const { return maxUs_; }       // longest single on-time any pixel can ask for

private:
  uint32_t dose(int led, uint8_t v) const;
  Image img_;
  Lut lut_;
  PlanSettings s_;
  int rowOff_[LED_COUNT] = {};
  int firstRow_ = 0, rowsPerLine_ = 1, lines_ = 0;
  float minX_ = 0, maxX_ = 0, cx_ = 0, cy_ = 0;
  uint32_t maxUs_ = 0;
};

// Map of surface heights, in um relative to the head's reference, bilinear in between. The number of points follows
// the size of the print: a fixed 3 x 3 would leave 400 mm between points on an 800 mm print.
struct BedMap {
  static constexpr int MAX = 9;
  int nx = 3, ny = 3;                             // points in X and Y, 3 to MAX
  bool valid = false;
  float x0 = 0, y0 = 0, x1 = 0, y1 = 0;           // paper area covered, mm
  int32_t um[MAX][MAX] = {};                        // [column][row]
  void size(float spacingMm);                     // sets nx, ny for the area so that points are at most this far apart
  float pointX(int i) const { return x0 + (x1 - x0) * i / (nx - 1); }
  float pointY(int j) const { return y0 + (y1 - y0) * j / (ny - 1); }
  int32_t at(float x, float y) const;             // clamped to the edge outside the area
  int32_t spread() const;                         // highest minus lowest
};
