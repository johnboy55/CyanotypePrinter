// Panel.h - the front panel: OLED, six buttons, buzzer and the status light.
#pragma once
#include <Arduino.h>

namespace panel {
void begin();       // after Wire, expander and store
void poll();        // from loop(), as often as possible
bool oledOk();
}
