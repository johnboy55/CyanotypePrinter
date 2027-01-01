// Expander.h - the two MCP23017 port expanders: relays, driver fan, far-end switches, card detect, panel buttons.
#pragma once
#include <Arduino.h>

namespace expander {

enum : uint8_t { B_UP = 1, B_DOWN = 2, B_LEFT = 4, B_RIGHT = 8, B_ENTER = 16, B_BACK = 32 };

void begin();                          // after Wire.begin(): relays off, starts the task that watches the inputs
bool boardOk();                        // the expander with the relays and far-end switches answers
bool panelOk();
void relay(int n, bool on);            // 1-8
void relays(uint8_t mask);             // all at once, bit 0 = relay 1
uint8_t relayState();
void driverFan(bool on);
uint8_t farSwitches();                 // motion::M_X | M_YL | M_YR, as last read
bool cardIn();
uint8_t held();                        // buttons down right now, debounced
uint8_t pressed();                     // buttons pressed since the last call; the arrows repeat while held
void flushKeys();

}  // namespace expander
