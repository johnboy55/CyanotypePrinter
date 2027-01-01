#include "Panel.h"
#include "Expander.h"
#include "HeadClient.h"
#include "MainBoard.h"
#include "Motion.h"
#include "Printer.h"
#include "Store.h"
#include "Web.h"
#include <U8g2lib.h>
#include <Wire.h>

namespace panel {

// Same display as V1. If the picture is shifted or wraps round, the module is the other variant: NONAME2 instead of NONAME0.
static U8G2_SSD1309_128X64_NONAME0_F_HW_I2C oled(U8G2_R0, U8X8_PIN_NONE);
static bool haveOled = false;

enum Screen : uint8_t { HOME, FILES, LUTS, CONFIRM, MOVE, MACHINE, SETTINGS, INFO, BUSY, RESULT };
static Screen screen = HOME;
static int sel = 0;
static bool askCancel = false, dirty = true;
static std::vector<std::string> names;
static printer::Preview offer;
static float jogMm = 10;
static uint32_t seenFinished = 0, lastDraw = 0;

static const char *const HOME_ITEMS[] = {"Print a picture", "Exposure table", "Move the head", "Machine", "Settings", "Information"};
static const char *const MACHINE_ITEMS[] = {"Home", "Park (load paper)", "Head up", "Vacuum on/off", "Clear head faults", "Head self-check", "Measure travel", "Match the LEDs"};
struct Edit { const char *key, *label; float step; };
static const Edit EDITS[] = {{"z_gap_um", "LED gap um", 50}, {"passes", "Passes", 0}, {"bed_map", "Map paper", 1},
                             {"invert_image", "Invert", 1}, {"bidirectional", "Both ways", 1}, {"offset_x_mm", "Offset X mm", 1},
                             {"offset_y_mm", "Offset Y mm", 1}, {"settle_ms", "Settle ms", 5}, {"max_speed_x_mm", "Speed X", 1},
                             {"max_speed_y_mm", "Speed Y", 1}, {"park_y_mm", "Park Y mm", 5}};
#define COUNT(a) ((int)(sizeof(a) / sizeof(a[0])))

// ---------------- buzzer and light ----------------
struct Note { uint16_t hz, ms; };
static const Note CLICK[] = {{2400, 15}, {0, 0}}, DONE[] = {{1500, 120}, {2000, 120}, {2600, 250}, {0, 0}},
                  FAIL[] = {{900, 300}, {0, 100}, {900, 300}, {0, 100}, {900, 600}, {0, 0}}, NO[] = {{600, 120}, {0, 0}};
static const Note *tune = nullptr;
static uint32_t tuneNext = 0;
static void play(const Note *n) { tune = n; tuneNext = millis(); }
static void pollTune() {
  if (!tune || (int32_t)(millis() - tuneNext) < 0) return;
  if (!tune->ms) { ledcWriteTone(pins::BUZZER, 0); tune = nullptr; return; }
  ledcWriteTone(pins::BUZZER, tune->hz);
  tuneNext = millis() + tune->ms;
  tune++;
}
static void light() {
  static uint32_t last = 0xFFFFFFFF;
  printer::Status s = printer::status();
  uint32_t c = motion::estop() || s.error.size() ? 0x280000 : s.busy ? 0x000028 : printer::staged().size() ? 0x201000 : 0x001400;
  if (c != last) { last = c; rgbLedWrite(pins::NEOPIXEL, c >> 16, (c >> 8) & 255, c & 255); }
}

// ---------------- drawing ----------------
static void text(int y, const std::string &s, int x = 0) { oled.drawStr(x, y, s.c_str()); }
static void title(const std::string &s) { oled.setFont(u8g2_font_6x12_tr); text(9, s.substr(0, 21)); oled.drawHLine(0, 11, 128); }
static void wrapped(int y, std::string s) {                 // small text over as many lines as fit
  oled.setFont(u8g2_font_5x8_tr);
  while (s.size() && y <= 64) {
    size_t n = s.size() <= 25 ? s.size() : s.rfind(' ', 25);
    if (n == std::string::npos || n == 0) n = 25;
    text(y, s.substr(0, n));
    s = s.substr(min(s.size(), n + (n < s.size() && s[n] == ' ')));
    y += 9;
  }
}
static std::string clock(uint32_t s) {
  char b[16];
  if (s >= 3600) snprintf(b, sizeof b, "%luh%02lu", (unsigned long)(s / 3600), (unsigned long)(s / 60 % 60));
  else snprintf(b, sizeof b, "%lu:%02lu", (unsigned long)(s / 60), (unsigned long)(s % 60));
  return b;
}
template <class F> static void listOf(int n, F item) {
  oled.setFont(u8g2_font_6x12_tr);
  int top = constrain(sel - 1, 0, max(0, n - 4));
  for (int i = top; i < n && i < top + 4; i++) {
    int y = 22 + (i - top) * 13;
    if (i == sel) { oled.drawBox(0, y - 9, 128, 12); oled.setDrawColor(0); }
    text(y, std::string(item(i)).substr(0, 21), 1);
    oled.setDrawColor(1);
  }
  if (!n) text(35, "(nothing here)", 20);
}

static void draw() {
  if (!haveOled) return;
  oled.clearBuffer();
  char b[40];
  printer::Status s = printer::status();
  switch (screen) {
    case HOME:
      title(motion::estop() ? "EMERGENCY STOP" : head::problem().size() ? "Head not ready" : "UV printer: ready");
      listOf(COUNT(HOME_ITEMS), [](int i) { return HOME_ITEMS[i]; });
      break;
    case FILES: title("Print which picture?"); listOf(names.size(), [](int i) { return names[i]; }); break;
    case LUTS: title(("Table: " + store::lutName())); listOf(names.size(), [](int i) { return names[i]; }); break;
    case MACHINE: title("Machine"); listOf(COUNT(MACHINE_ITEMS), [](int i) { return MACHINE_ITEMS[i]; }); break;
    case SETTINGS: {
      title("Settings (< > change)");
      Settings c = store::settings();
      listOf(COUNT(EDITS), [&](int i) { return std::string(EDITS[i].label) + ": " + getSetting(c, EDITS[i].key); });
      break;
    }
    case CONFIRM:
      title(offer.file);
      if (offer.error.size()) { wrapped(22, "Cannot print: " + offer.error); break; }
      oled.setFont(u8g2_font_6x12_tr);
      snprintf(b, sizeof b, "%.0f x %.0f mm  %s", offer.widthMm, offer.heightMm, clock(offer.seconds).c_str());
      text(23, b);
      text(35, store::lutName().substr(0, 21));
      text(47, "Paper in? Bed clear?");
      text(61, "ENTER print BACK no");
      break;
    case MOVE:
      title("Arrows move the head");
      oled.setFont(u8g2_font_6x12_tr);
      if (motion::homed(motion::X) && motion::homed(motion::Y)) snprintf(b, sizeof b, "X %.1f  Y %.1f mm", motion::position(motion::X), motion::position(motion::Y));
      else snprintf(b, sizeof b, "homes first");
      text(28, b);
      snprintf(b, sizeof b, "ENTER: step %.0f mm", jogMm);
      text(44, b);
      break;
    case INFO: {
      title("Information");
      head::State h = head::state();
      snprintf(b, sizeof b, "main %u.%u  head %u.%u", FW_VERSION >> 8, FW_VERSION & 255, h.hello.fw >> 8, h.hello.fw & 255);
      oled.setFont(u8g2_font_5x8_tr);
      text(21, b);
      text(30, "built " __DATE__);
      text(39, web::address());
      if (h.tele.ledC100 != headlink::NO_TEMP) { snprintf(b, sizeof b, "LEDs %.1f C", h.tele.ledC100 / 100.0f); text(48, b); }
      std::string p = head::problem(), w = store::warnings();
      wrapped(57, p.size() ? p : w.size() ? w.substr(0, w.find('\n')) : "no problems");
      break;
    }
    case BUSY:
      title(s.printing ? s.file : s.doing);
      if (askCancel) {
        oled.setFont(u8g2_font_6x12_tr);
        text(32, s.printing ? "Stop this print?" : "Stop?", 10);
        text(50, "ENTER yes  BACK no", 10);
        break;
      }
      oled.setFont(u8g2_font_6x12_tr);
      if (s.printing) {
        text(24, s.cancelling ? "stopping..." : s.doing.substr(0, 21));
        oled.drawFrame(0, 29, 128, 10);
        oled.drawBox(2, 31, (int)(124 * s.fraction), 6);
        if (s.lines) { snprintf(b, sizeof b, "line %d/%d  %s left", s.line, s.lines, clock(s.secondsLeft).c_str()); text(50, b); }
      } else if (s.cancelling) text(30, "stopping...");
      oled.setFont(u8g2_font_5x8_tr);
      text(63, "BACK: stop");
      break;
    case RESULT: title(s.error.size() ? "STOPPED" : "Done"); wrapped(22, s.error.size() ? s.error : s.note); break;
  }
  oled.sendBuffer();
}

// ---------------- keys ----------------
static void go(Screen s) { screen = s; sel = 0; dirty = true; }
static void send(const printer::Job &j) {
  std::string e = printer::submit(j);
  if (e.size()) play(NO);
}
static void submit(printer::JobType t) { printer::Job j; j.type = t; send(j); }
static void offerPrint(const std::string &file) { offer = printer::preview(file); go(CONFIRM); }

static void change(int dir) {
  const Edit &e = EDITS[sel];
  float v = atof(getSetting(store::settings(), e.key).c_str());
  v = e.step ? v + dir * e.step : dir > 0 ? v * 2 : v / 2;  // passes: 1, 2, 4
  if (store::set(e.key, String(v, 3).c_str()).size()) play(NO);
}

static void onKey(uint8_t k) {
  using namespace expander;
  auto pick = [&](int n) {                                  // moves the bar; true when ENTER chose something
    if (k == B_UP && sel > 0) sel--;
    if (k == B_DOWN && sel < n - 1) sel++;
    return k == B_ENTER && n > 0;
  };
  dirty = true;
  switch (screen) {
    case HOME:
      if (!pick(COUNT(HOME_ITEMS))) break;
      switch (sel) {
        case 0: names = store::list(store::PRINTS, ".bmp"); go(FILES); break;
        case 1: names = store::list(store::LUTS, ".txt"); go(LUTS); break;
        case 2: go(MOVE); break;
        case 3: go(MACHINE); break;
        case 4: go(SETTINGS); break;
        default: go(INFO);
      }
      break;
    case FILES:
      if (k == B_BACK) go(HOME);
      else if (pick(names.size())) offerPrint(names[sel]);
      break;
    case LUTS:
      if (k == B_BACK) go(HOME);
      else if (pick(names.size())) { if (store::chooseLut(names[sel]).size()) play(NO); else go(HOME); }
      break;
    case CONFIRM:
      if (k == B_BACK || offer.error.size()) { printer::stage(""); go(HOME); }
      else if (k == B_ENTER) { printer::Job j; j.type = printer::PRINT; j.file = offer.file; send(j); }
      break;
    case MOVE: {
      if (k == B_BACK) { go(HOME); break; }
      if (k == B_ENTER) { jogMm = jogMm == 10 ? 1 : jogMm == 1 ? 50 : 10; break; }
      printer::Job j;
      j.type = printer::JOG;
      j.axis = k == B_LEFT || k == B_RIGHT ? motion::X : motion::Y;
      j.mm = k == B_RIGHT || k == B_DOWN ? jogMm : -jogMm;
      send(j);
      break;
    }
    case MACHINE:
      if (k == B_BACK) { go(HOME); break; }
      if (!pick(COUNT(MACHINE_ITEMS))) break;
      switch (sel) {
        case 0: submit(printer::HOME); break;
        case 1: submit(printer::PARK); break;
        case 2: submit(printer::HEAD_UP); break;
        case 3: {
          uint8_t v = store::settings().vacuum, r = expander::relayState();
          expander::relays((r & v) == v ? r & ~v : r | v);
          break;
        }
        case 4: submit(printer::HEAD_CLEAR); break;
        case 5: submit(printer::HEAD_TEST); break;
        case 6: submit(printer::MEASURE); break;
        default: submit(printer::LIGHT_MATCH);
      }
      break;
    case SETTINGS:
      if (k == B_BACK) go(HOME);
      else if (k == B_LEFT) change(-1);
      else if (k == B_RIGHT) change(1);
      else pick(COUNT(EDITS));
      break;
    case INFO: go(HOME); break;
    case BUSY:                                              // cancelling takes two different keys, so a bumped one does nothing
      if (!askCancel) askCancel = k == B_BACK;
      else { if (k == B_ENTER) printer::cancel(); if (k == B_ENTER || k == B_BACK) askCancel = false; }
      break;
    case RESULT: printer::clearError(); go(HOME); break;
  }
}

// ---------------- front door ----------------
void begin() {
  Wire.beginTransmission(i2caddr::OLED);
  haveOled = Wire.endTransmission() == 0;
  if (haveOled) { oled.setBusClock(400000); haveOled = oled.begin(); }
  ledcAttach(pins::BUZZER, 2000, 10);
  ledcWriteTone(pins::BUZZER, 0);
  draw();
}
bool oledOk() { return haveOled; }

void poll() {
  static Screen before = HOME;                              // where to return to after a job
  pollTune();
  light();
  printer::Status s = printer::status();
  if (s.busy && screen != BUSY) {
    before = screen == MOVE || screen == MACHINE ? screen : HOME;
    askCancel = false;
    expander::flushKeys();                                  // a key pressed for the menu must not answer a question here
    screen = BUSY; dirty = true;
  } else if (!s.busy && s.finished != seenFinished) {
    seenFinished = s.finished;
    play(s.error.size() ? FAIL : s.note.size() ? DONE : CLICK);
    expander::flushKeys();
    if (s.error.size() || s.note.size()) go(RESULT); else { screen = before; dirty = true; }
  } else if (!s.busy && screen == HOME && printer::staged().size()) {
    offerPrint(printer::staged());                          // sent from the web page: somebody must be here to say yes
    play(DONE);
  }
  uint8_t keys = expander::pressed();
  for (uint8_t m = 1; m <= expander::B_BACK; m <<= 1) if (keys & m) { if (!tune) play(CLICK); onKey(m); }
  if ((dirty && millis() - lastDraw > 60) || millis() - lastDraw > 500) { dirty = false; lastDraw = millis(); draw(); }
}

}  // namespace panel
