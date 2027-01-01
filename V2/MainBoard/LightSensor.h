// LightSensor.h - AS7331 UV sensor under a pinhole in the bed, for measuring the LEDs. Uses its UVA channel (315-410 nm).
#pragma once
#include <Arduino.h>
#include <string>

namespace light {

constexpr const char *OVERDRIVEN = "too much light for the sensor: put a thicker diffuser under the pinhole";

constexpr uint32_t READ_MS = 128;                  // one reading. An LED is flashed inside it, so what counts is how long
                                                   // the head kept it on, not when it began

bool present();
std::string begin(int gain);                       // 1, 2, 4 ... 2048. Empty = ready
bool start();                                      // one reading
bool finished(bool &ok);                           // ask until true; ok = false: the sensor stopped answering
std::string value(float &uva);                     // in counts at gain 1. OVERDRIVEN is an answer too
int raw();                                         // of the last reading, 0-65535

}  // namespace light
