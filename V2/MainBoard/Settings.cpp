#include "Settings.h"
#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

namespace {

enum Kind : uint8_t { FLOAT, INT, BOOL, FLOAT4, INT4, TEXT, SECRET };
struct Key {
  const char *name; Kind kind; void *(*at)(Settings &); double lo, hi; const char *note;
};
#define AT(member) [](Settings &s) -> void * { return (void *)&s.member; }

// The one list of settings: reading, checking, writing and the web page all go through it.
const Key KEYS[] = {
  {"hw", INT, AT(hw), 2, 2, "printer generation this file was written for"},
  {"lut", TEXT, AT(lut), 0, 0, "exposure table in /calibrations"},
  {"mm_per_pixel", FLOAT, AT(plan.pitchMm), 0.1, 20, ""},
  {"passes", INT, AT(plan.passes), 1, 4, "LEDs that build up each pixel: 1 = one pass (match the LEDs first), 2 or 4 average them out"},
  {"invert_image", BOOL, AT(plan.invert), 0, 1, "1 = black in the picture gets the most UV"},
  {"bidirectional", BOOL, AT(plan.bidirectional), 0, 1, "0 = print every line in the same direction, so play in the X screw does not show"},
  {"led_x_mm", FLOAT4, AT(plan.ledX), -200, 200, "LED 1-4 positions on the machine, X then Y"},
  {"led_y_mm", FLOAT4, AT(plan.ledY), -200, 200, ""},
  {"led_trim", FLOAT4, AT(plan.ledTrim), 0.1, 4, "exposure time multiplier per LED"},
  {"led_current_ma", INT4, AT(ledMa), 0, 1000, "0 = keep what is stored on the head"},
  {"offset_x_mm", FLOAT, AT(offsetX), 0, 2000, "print position on the bed"},
  {"offset_y_mm", FLOAT, AT(offsetY), 0, 2000, ""},
  {"travel_x_mm", FLOAT, AT(travelX), 0, 2000, "0 = not measured: run Measure travel"},
  {"travel_y_mm", FLOAT, AT(travelY), 0, 2000, ""},
  {"steps_per_mm_x", FLOAT, AT(stepsPerMmX), 1, 20000, "200 x microsteps / mm per turn"},
  {"steps_per_mm_y", FLOAT, AT(stepsPerMmY), 1, 20000, ""},
  {"invert_x", BOOL, AT(invertX), 0, 1, "1 = motor turns the other way"},
  {"invert_yl", BOOL, AT(invertYL), 0, 1, ""},
  {"invert_yr", BOOL, AT(invertYR), 0, 1, ""},
  {"max_speed_x_mm", FLOAT, AT(speedX), 0.5, 200, "mm/s"},
  {"accel_x_mm", FLOAT, AT(accelX), 1, 5000, "mm/s2"},
  {"max_speed_y_mm", FLOAT, AT(speedY), 0.5, 200, ""},
  {"accel_y_mm", FLOAT, AT(accelY), 1, 5000, ""},
  {"home_speed_mm", FLOAT, AT(homeSpeed), 0.5, 50, ""},
  {"park_y_mm", FLOAT, AT(parkY), 0, 2000, "where the bed is clear for loading paper"},
  {"settle_ms", FLOAT, AT(settleMs), 0, 2000, "wait after a move before firing"},
  {"microsteps", INT, AT(microsteps), 1, 256, "1, 2, 4 ... 256; change steps_per_mm with it"},
  {"motor_current_a", FLOAT, AT(motorA), 0.1, 1.0, "RMS"},
  {"motor_hold_pct", FLOAT, AT(holdPct), 0, 100, ""},
  {"z_gap_um", FLOAT, AT(gapUm), 300, 20000, "aperture to paper while printing"},
  {"bed_map", BOOL, AT(bedMap), 0, 1, "1 = measure the paper height before each print"},
  {"map_spacing_mm", FLOAT, AT(mapSpacing), 20, 1000, "largest distance between height points; 3 to 9 points each way"},
  {"probe_dx_mm", FLOAT, AT(probeDx), -200, 200, "probe pin position, measured like led_x_mm"},
  {"probe_dy_mm", FLOAT, AT(probeDy), -200, 200, ""},
  {"sensor_x_mm", FLOAT, AT(sensorX), 0, 2000, "pinhole of the light sensor: X and Y where the head's zero point is over it; 0 = none"},
  {"sensor_y_mm", FLOAT, AT(sensorY), 0, 2000, ""},
  {"sensor_probe_dx_mm", FLOAT, AT(sensorProbeDx), -50, 50, "the height probe touches the plate this far beside the pinhole"},
  {"light_ref", FLOAT, AT(lightRef), 0, 1000000, "dose the LEDs are matched to; 0 = start again from the weakest LED"},
  {"vacuum_relays", INT, AT(vacuum), 0, 255, "relays on while printing: 1 = relay 1, 2 = relay 2, 3 = both"},
  {"bench_no_head", BOOL, AT(benchNoHead), 0, 1, "1 = allow X/Y moves with no head connected"},
  {"wifi_ssid", TEXT, AT(wifiSsid), 0, 0, ""},
  {"wifi_pass", SECRET, AT(wifiPass), 0, 0, ""},
  {"web_password", SECRET, AT(webPass), 0, 0, "user name is printer; empty = no password"},
};
#undef AT

// V1 keys that describe the old machine. Loading them here would aim the new head with the old head's numbers.
const char *const V1_ONLY[] = {"y_band_mm", "led_spacing_mm", "step_period_us", "step_pulse_us", "led_scales",
                               "led1_scale", "led2_scale", "led3_scale", "led4_scale"};
// V1 keys with the same name whose old value means something else now (V1 had no home switches, so its zero was
// wherever the head was at power-up).
const char *const V1_STALE[] = {"offset_x_mm", "offset_y_mm"};

std::string trim(const std::string &s) {
  size_t a = 0, b = s.size();
  while (a < b && isspace((unsigned char)s[a])) a++;
  while (b > a && isspace((unsigned char)s[b - 1])) b--;
  return s.substr(a, b - a);
}

bool number(const std::string &t, double &v) {
  if (t.empty()) return false;
  char *end;
  v = strtod(t.c_str(), &end);
  return *end == 0 && isfinite(v);
}

const Key *find(const std::string &name) {
  for (const Key &k : KEYS) if (name == k.name) return &k;
  return nullptr;
}

std::string num(double v, int dec) {
  char b[32];
  snprintf(b, sizeof b, "%.*f", dec, v);
  if (strchr(b, '.')) { char *e = b + strlen(b) - 1; while (*e == '0') *e-- = 0; if (*e == '.') *e = 0; }
  return strcmp(b, "-0") ? b : "0";
}

}  // namespace

bool setSetting(Settings &s, const std::string &key, const std::string &raw, std::string *why) {
  auto fail = [&](const std::string &m) { if (why) *why = key + ": " + m; return false; };
  const Key *k = find(key);
  if (!k) return fail("unknown setting");
  void *at = k->at(s);
  if (k->kind == TEXT || k->kind == SECRET) {                 // passwords may hold # ; = and spaces: take the line as is
    if (raw.size() > 64 || raw.find('\n') != std::string::npos || raw.find('\r') != std::string::npos) return fail("too long");
    *(std::string *)at = raw;
    return true;
  }
  std::string v = raw.substr(0, raw.find_first_of("#;"));     // V1 files have comments behind values
  v = trim(v);
  if (k->kind == BOOL) {
    for (char &c : v) c = (char)tolower((unsigned char)c);
    if (v == "1" || v == "true" || v == "yes" || v == "on") *(bool *)at = true;
    else if (v == "0" || v == "false" || v == "no" || v == "off") *(bool *)at = false;
    else return fail("must be 0 or 1");
    return true;
  }
  int want = k->kind == FLOAT4 || k->kind == INT4 ? 4 : 1;
  bool whole = k->kind == INT || k->kind == INT4;
  double d[4];
  size_t from = 0;
  for (int i = 0; i < want; i++) {
    size_t comma = want > 1 ? v.find(',', from) : std::string::npos;
    if ((i < want - 1) != (comma != std::string::npos)) return fail("needs 4 values");
    if (!number(trim(v.substr(from, comma == std::string::npos ? comma : comma - from)), d[i])) return fail("not a number");
    if (d[i] < k->lo || d[i] > k->hi) return fail("must be " + num(k->lo, 3) + " to " + num(k->hi, 3));
    if (whole && d[i] != floor(d[i])) return fail("must be a whole number");
    from = comma + 1;
  }
  if (key == "passes" && LED_COUNT % (int)d[0]) return fail("must be 1, 2 or 4");
  if (key == "microsteps" && ((int)d[0] & ((int)d[0] - 1))) return fail("must be 1, 2, 4, 8 ... 256");
  for (int i = 0; i < want; i++) { if (whole) ((int *)at)[i] = (int)d[i]; else ((float *)at)[i] = (float)d[i]; }
  return true;
}

void parseSettings(const std::string &text, Settings &s, SettingsReport &rep) {
  // First pass: a file without hw=2 was written by V1 or by hand for V1.
  rep.fromV1 = true;
  for (int pass = 0; pass < 2; pass++) {
    size_t at = 0;
    while (at < text.size()) {
      size_t nl = text.find('\n', at);
      std::string line = text.substr(at, nl == std::string::npos ? nl : nl - at);
      at = nl == std::string::npos ? text.size() : nl + 1;
      if (!line.empty() && line.back() == '\r') line.pop_back();
      std::string t = trim(line);
      if (t.empty() || t[0] == '#' || t[0] == ';') continue;
      size_t eq = t.find('=');
      if (eq == std::string::npos) { if (pass) rep.warnings += "ignored line: " + t + "\n"; continue; }
      std::string key = trim(t.substr(0, eq)), val = trim(t.substr(eq + 1));
      for (char &c : key) c = (char)tolower((unsigned char)c);
      if (!pass) { if (key == "hw" && atoi(val.c_str()) == 2) rep.fromV1 = false; continue; }
      bool skip = false;
      for (const char *o : V1_ONLY) if (key == o) skip = true;
      if (rep.fromV1) for (const char *o : V1_STALE) if (key == o) skip = true;
      if (skip) { rep.warnings += key + ": V1 setting, not used on this printer\n"; continue; }
      std::string why;
      if (!setSetting(s, key, val, &why)) rep.warnings += why + "\n";
    }
  }
}

static std::string valueText(const Key &k, Settings &s, bool hide) {
  void *at = k.at(s);
  std::string o;
  switch (k.kind) {
    case FLOAT: return num(*(float *)at, 4);
    case INT: return num(*(int *)at, 0);
    case BOOL: return *(bool *)at ? "1" : "0";
    case FLOAT4: for (int i = 0; i < 4; i++) o += (i ? "," : "") + num(((float *)at)[i], 4); return o;
    case INT4: for (int i = 0; i < 4; i++) o += (i ? "," : "") + num(((int *)at)[i], 0); return o;
    case SECRET: if (hide && !((std::string *)at)->empty()) return "********"; return *(std::string *)at;
    default: return *(std::string *)at;
  }
}

std::string getSetting(const Settings &s, const std::string &key) {
  const Key *k = find(key);
  return k ? valueText(*k, const_cast<Settings &>(s), true) : "";
}

std::string formatSettings(const Settings &s, bool hideSecrets) {
  std::string o = "# UV printer settings, V2. key=value; lines starting with # or ; are comments.\n";
  for (const Key &k : KEYS) {
    if (*k.note) o += std::string("# ") + k.note + "\n";
    o += std::string(k.name) + "=" + valueText(k, const_cast<Settings &>(s), hideSecrets) + "\n";
  }
  return o;
}
