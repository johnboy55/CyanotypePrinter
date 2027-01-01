// HeadProtocol.h - what the main board (printer) asks of the head, with the internals hidden.
//
// Two front-ends reach the same handlers:
//   - the RS-485 link (UART0, GPIO 43/44, 1 Mbaud): binary frames  A5 len seq type payload crc8
//   - the console (USB serial and the web page): text, e.g.  HOME  PROBE  PRINT 3000 900000 880000 910000 905000
// Every request and its result go into a command log that the web page shows.
//
// Coordinates: z_um is the height of the LED aperture above the reference surface (the spot probed by HOME).
// PROBE reports the surface height at the current X/Y relative to that reference (+ = surface higher), so the
// main board builds its map straight from PROBE results and sends LOAD/PRINT with
//   z_um = surface height under the pixel (from the map) + z_gap_um.
#pragma once
#include <Arduino.h>
#include "HeadLink.h"     // message numbers, payload layouts, status codes, fault bits, CONFIG keys
#include "LedDriver.h"
#include "ZAxis.h"
#include "CrTouch.h"
#include "SelfCheck.h"
#include "WebConsole.h"

namespace headlink {

struct Config { int32_t v[K_KEY_COUNT]; };

struct LogEntry { uint32_t ms; char src; String cmd, result; uint32_t took; };

void begin(LedDriver &led, ZAxis &z, CrTouch &probe, SelfCheck &sc, CheckSummary &sum, TwoWire &wire);
void poll();                                   // call from loop(): link frames, heartbeat watchdog, telemetry
bool isWord(const String &line);              // true if the line is a protocol command (multi-letter, upper case)
void text(const String &line, Print &out, char src);   // run a protocol command typed on the console / web
void requestAbort();                          // safe from anywhere (web /abort, link frame during a long job)
String logJson(uint32_t since);               // command log for the web page
uint32_t faults();
const char *stateName();
int32_t zUm();
bool homed();
void unhome();                                // a bench command moved or released Z: HOME is needed again

}  // namespace headlink
