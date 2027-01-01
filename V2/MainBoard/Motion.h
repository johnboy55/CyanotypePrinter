// Motion.h - X and Y: step generation, switches, emergency stop, homing. Distances in mm from the home switches.
//
// Each axis has its own hardware timer; its interrupt makes one step and, before every step, looks at the home
// switches, the emergency stop and the head's HEAD_OK line. So a stop takes effect within one step, whatever the
// rest of the program is doing. Nothing here runs unless the axis was homed first: V1 took its zero from wherever
// the head happened to be at power-up.
#pragma once
#include <Arduino.h>
#include <string>
#include "Settings.h"

namespace motion {

enum Axis : uint8_t { X = 0, Y = 1, AXES = 2 };
enum : uint8_t { M_X = 1, M_YL = 2, M_YR = 4 };             // motors, also the bits of homeSwitches()

// Returns a reason to stop, or nullptr. Asked every ms or so while waiting for a move.
typedef const char *(*Check)();

void begin();                                               // call from setup(); all drivers stay off
void configure(const Settings &s);                          // steps, speeds, directions, travel. Unhomes if they changed
void enable(bool on);                                       // motor drivers; switching off forgets the position
bool enabled();
bool homed(Axis a);
void unhome();
float position(Axis a);
float travel(Axis a);                                       // 0 = not measured

uint8_t homeSwitches();                                     // pressed (or unplugged) right now
bool estop();
bool headOk();                                              // the HEAD_OK wire
void watchHead(bool on);                                    // also stop when HEAD_OK drops
void farSwitches(uint8_t motors);                           // told by the expander task, which motors' far ends are pressed
void poll();                                                // told by the expander task, every few ms: e-stop while idle

// Starts a move and returns. Empty string = started (or already there).
std::string start(Axis a, float mm, float speed = 0);
bool moving(Axis a);
// Waits until both axes stand still. Empty = arrived. If check gives a reason, both axes slow down and stop first.
std::string wait(Check check);
std::string moveTo(Axis a, float mm, Check check, float speed = 0);

std::string home(Axis a, Check check);                      // both Y motors find their own switch, which squares the gantry
std::string measure(Axis a, float &mm, Check check);        // home first; runs to the far switch

}  // namespace motion
