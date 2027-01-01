/*
  MainBoard - V2 main board firmware (UV printer): X/Y motion, SD card, panel, web page, and the printhead's boss
  Board: ESP32S3 Dev Module, Flash 8MB, Partition "8M with spiffs", PSRAM "QSPI PSRAM" (N8R2), USB CDC On Boot: Enabled.
  Arduino-ESP32 core 3.3.8. Library: U8g2. Serial Monitor 115200, line ending "Newline"; type help.

  Motion.cpp      steps, switches, emergency stop, homing       Printer.cpp   the print job and every other job
  TmcBus.cpp      motor driver settings and health              HeadClient.cpp  link to the printhead
  Expander.cpp    relays, far-end switches, buttons             Store.cpp     SD card and settings
  Panel.cpp       OLED menus, buzzer, light                     Web.cpp       web page
  LightSensor.cpp UV sensor in the bed
  PrintPlan, Settings, Bmp, LightScan, StepProfile, HeadLink: plain C++, tested on a PC by V2/tests/run.sh

  Core 1 runs everything that matters for a print; Wi-Fi and the web page stay on core 0.
  See V2/README.md for the first power-up, and V2/LESSONS.md for what V1 taught.
*/
#include <Wire.h>
#include "Expander.h"
#include "HeadClient.h"
#include "LightSensor.h"
#include "MainBoard.h"
#include "Motion.h"
#include "Panel.h"
#include "Printer.h"
#include "Store.h"
#include "TmcBus.h"
#include "Web.h"

SET_LOOP_TASK_STACK_SIZE(16 * 1024);         // the panel reads pictures from here

static int good, bad;
static void check(bool ok, const char *what, const std::string &more = "") {
  Serial.printf("  [%s] %s%s%s\n", ok ? "PASS" : "FAIL", what, more.size() ? ": " : "", more.c_str());
  ok ? good++ : bad++;
}

// Everything that can be checked without moving or lighting anything.
static void selfCheck() {
  good = bad = 0;
  Serial.println("Main board self-check");
  check(expander::boardOk(), "relay and switch chip (0x20)");
  check(expander::panelOk(), "panel chip (0x21)");
  check(panel::oledOk(), "display (0x3C)");
  check(store::cardOk(), "SD card");
  check(psramFound(), "PSRAM");
  check(!motion::estop(), "emergency stop released");
  uint8_t h = motion::homeSwitches(), f = expander::farSwitches();
  Serial.printf("  home switches pressed: %s%s%s%s   far-end: %s%s%s%s\n", h & 1 ? "X " : "", h & 2 ? "YL " : "", h & 4 ? "YR " : "", h ? "" : "none",
                f & 1 ? "X " : "", f & 2 ? "YL " : "", f & 4 ? "YR " : "", f ? "" : "none");
  if (!printer::status().busy) {
    Settings s = store::settings();
    std::string e = motion::enabled() ? tmcbus::check() : tmcbus::configure(s.microsteps, s.motorA, s.holdPct);
    check(e.empty(), "motor drivers and 24 V", e);
  }
  std::string p = head::problem();
  check(p.empty(), "printhead", p);
  check(store::lutName().size(), "exposure table", store::lutName());
  Serial.printf("  light sensor (0x74): %s\n", light::present() ? "found" : "none");
  std::string w = store::warnings();
  if (w.size()) Serial.printf("  settings:\n%s", w.c_str());
  Serial.printf("%d pass, %d fail\n", good, bad);
}

static void showStatus() {
  printer::Status s = printer::status();
  head::State h = head::state();
  Serial.printf("%s%s%s\n", s.busy ? s.doing.c_str() : "idle", s.error.size() ? ", last job: " : "", s.error.c_str());
  Serial.printf("X %.2f mm%s, Y %.2f mm%s, motors %s, e-stop %s\n", motion::position(motion::X), motion::homed(motion::X) ? "" : " (not homed)",
                motion::position(motion::Y), motion::homed(motion::Y) ? "" : " (not homed)", motion::enabled() ? "on" : "off", motion::estop() ? "PRESSED" : "released");
  std::string p = head::problem();
  Serial.printf("head: %s, %s, z %ld um%s, firmware %u.%u, link %lu good %lu bad %lu repeated\n", p.size() ? p.c_str() : "ok",
                headlink::headStateName(h.tele.state), (long)h.tele.zUm, h.tele.homed ? "" : " (not homed)", h.hello.fw >> 8, h.hello.fw & 255,
                (unsigned long)h.good, (unsigned long)h.bad, (unsigned long)h.repeats);
  Serial.printf("relays %02X, web page http://%s\n", expander::relayState(), web::address().c_str());
}

static void help() {
  Serial.println(
      "check                   self-check, moves nothing\n"
      "status | drivers | i2c  what is going on; motor driver registers; bus scan\n"
      "wifi                    signal and address, or why it did not connect\n"
      "home | park | headup    jobs (clear the bed first)\n"
      "jog x|y <mm>            move that far\n"
      "measure                 find the far-end switches and store the travel\n"
      "zprobe                  find the surface here twice and show the difference\n"
      "light [gap mm]          measure every LED over the light sensor in the bed, change nothing\n"
      "lightmatch              the same twice, then set led_trim so that all four give the same dose\n"
      "headtest | headclear    the head's dark self-check; clear its faults\n"
      "relay <1-8> <0|1>\n"
      "files | tables          what is on the card\n"
      "table <name.txt>        choose the exposure table\n"
      "print <name.bmp>        offer a print: confirm it on the panel\n"
      "cancel                  stop the running job\n"
      "config                  all settings;  set <key> <value>  changes and saves one");
}

static void submit(printer::JobType t, uint8_t axis = 0, float mm = 0) {
  printer::Job j;
  j.type = t; j.axis = axis; j.mm = mm;
  std::string e = printer::submit(j);
  if (e.size()) Serial.println(e.c_str());
}

static void command(String line) {
  line.trim();
  int sp = line.indexOf(' ');
  String w = sp < 0 ? line : line.substring(0, sp), a = sp < 0 ? "" : line.substring(sp + 1);
  w.toLowerCase(); a.trim();
  if (!w.length()) return;
  auto say = [](const std::string &e) { Serial.println(e.empty() ? "ok" : e.c_str()); };
  if (w == "help" || w == "?") help();
  else if (w == "check") selfCheck();
  else if (w == "status") showStatus();
  else if (w == "wifi") web::wifiReport(Serial);
  else if (w == "drivers") tmcbus::report(Serial);
  else if (w == "i2c") { for (int i = 8; i < 120; i++) { Wire.beginTransmission(i); if (!Wire.endTransmission()) Serial.printf("  0x%02X\n", i); } }
  else if (w == "home") submit(printer::HOME);
  else if (w == "park") submit(printer::PARK);
  else if (w == "headup") submit(printer::HEAD_UP);
  else if (w == "measure") submit(printer::MEASURE);
  else if (w == "zprobe") submit(printer::BED_PROBE);
  else if (w == "light") submit(printer::LIGHT_SCAN, 0, a.toFloat());
  else if (w == "lightmatch") submit(printer::LIGHT_MATCH);
  else if (w == "headtest") submit(printer::HEAD_TEST);
  else if (w == "headclear") submit(printer::HEAD_CLEAR);
  else if (w == "jog" && a.length() > 2) submit(printer::JOG, tolower(a[0]) == 'y' ? motion::Y : motion::X, a.substring(2).toFloat());
  else if (w == "relay" && a.length() > 2) { expander::relay(a.toInt(), a.substring(2).toInt()); say(""); }
  else if (w == "files") { for (auto &n : store::list(store::PRINTS, ".bmp")) Serial.printf("  %s\n", n.c_str()); }
  else if (w == "tables") { for (auto &n : store::list(store::LUTS, ".txt")) Serial.printf("  %s\n", n.c_str()); }
  else if (w == "cancel") { printer::cancel(); say(""); }
  else if (w == "config") Serial.print(formatSettings(store::settings(), true).c_str());
  else if (printer::status().busy) Serial.println("busy");
  else if (w == "table") say(store::chooseLut(a.c_str()));
  else if (w == "print") { printer::stage(a.c_str()); Serial.println("confirm on the panel"); }
  else if (w == "set") {
    int s2 = a.indexOf(' ');
    if (s2 < 0) Serial.println("set <key> <value>");
    else say(store::set(a.substring(0, s2).c_str(), a.substring(s2 + 1).c_str()));
  } else Serial.println("? type help");
}

void setup() {
  motion::begin();                           // motors off before anything else
  Serial.begin(115200);
  Serial.setTxTimeoutMs(0);                  // never wait for a PC that is not listening
  rgbLedWrite(pins::NEOPIXEL, 0, 0, 20);
  Wire.begin(pins::SDA, pins::SCL, 400000);
  tmcbus::begin();
  store::begin();
  motion::configure(store::settings());
  expander::begin();                         // relays off
  head::begin();
  printer::begin();
  panel::begin();
  web::begin();
  delay(1200);                               // USB and the head get time to come up
  Serial.println("\nV2 main board firmware, built " __DATE__ " " __TIME__);
  selfCheck();
}

void loop() {
  static String line;
  while (Serial.available()) {
    char c = Serial.read();
    if (c == '\n' || c == '\r') { String l = line; line = ""; command(l); }
    else if (line.length() < 200) line += c;
  }
  panel::poll();
  delay(2);
}
