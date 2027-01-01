// Settings.h - /config/uv.cfg: key=value lines, # or ; comments. Plain C++, no Arduino.
#pragma once
#include <stdint.h>
#include <string>
#include "PrintPlan.h"

struct Settings {
  // image
  PlanSettings plan;
  std::string lut;                 // file in /calibrations loaded at boot; the process (Cyanotype, Van Dyke) is its table
  // where the print goes: distance of the print's corner from the nearest spot all LEDs can reach
  float offsetX = 0, offsetY = 0;
  // X and Y mechanics
  float stepsPerMmX = 1600;        // Tr8x2 screw, 200 steps, 16 microsteps
  float stepsPerMmY = 320;         // V1 value
  bool invertX = false, invertYL = false, invertYR = false;
  float travelX = 0, travelY = 0;  // usable travel from the home switch; 0 = not measured yet, printing refused
  float speedX = 20, accelX = 200, speedY = 20, accelY = 200;     // mm/s, mm/s^2
  float homeSpeed = 5;             // mm/s towards the switches
  float parkY = 80;                // where the bed is clear for loading paper
  float settleMs = 20;             // wait after X/Y stops before firing
  // X/Y motor drivers
  int microsteps = 16;
  float motorA = 0.8f;             // RMS per phase
  float holdPct = 40;
  // head
  float gapUm = 500;               // aperture to paper while printing
  bool bedMap = true;              // measure the paper height before each print
  float mapSpacing = 150;          // mm between those points, at most (3 to 9 points each way)
  float probeDx = 0, probeDy = 0;  // probe pin relative to the head's zero point (the one led_x_mm is measured from)
  int ledMa[LED_COUNT] = {0, 0, 0, 0};   // 0 = leave the head's own stored value
  // light sensor in the bed: where its pinhole is, measured like a pixel on the paper (see README); 0 = none
  float sensorX = 0, sensorY = 0;
  float sensorProbeDx = 8;         // the probe touches the plate this far beside the pinhole, in X
  float lightRef = 0;              // dose every LED is matched to; 0 = take the weakest LED's at the next matching
  // extras
  int vacuum = 3;                  // relays to switch on while printing: bit 0 = relay 1 ... (V1 used 1 and 2)
  bool benchNoHead = false;        // allow X/Y moves with no head connected; printing stays refused
  std::string wifiSsid, wifiPass, webPass;

  int hw = 2;
};

struct SettingsReport {
  bool fromV1 = false;             // the file was written for the V1 printer
  std::string warnings;            // one per line
};

// Reads text over the values already in s. Values that are out of range keep their old value and give a warning.
void parseSettings(const std::string &text, Settings &s, SettingsReport &rep);
// Sets one key; false with *why if the key or value is no good.
bool setSetting(Settings &s, const std::string &key, const std::string &value, std::string *why);
std::string getSetting(const Settings &s, const std::string &key);      // as text; passwords come back as stars
std::string formatSettings(const Settings &s, bool hideSecrets = false);
