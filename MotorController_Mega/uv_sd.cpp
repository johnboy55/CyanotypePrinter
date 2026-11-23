#include "uv_sd.h"
#include "uv_menu.h"  // oledHeader, for the Wi-Fi BMP upload progress screen

const char CONFIG_FILE_PATH[] = "/config/uv.cfg";

char loadedLUTName[24] = "(default)";

static String trimBoth(const String &s) {
  int a = 0, b = (int)s.length();
  while (a < b && isspace((unsigned char)s[a])) ++a;
  while (b > a && isspace((unsigned char)s[b - 1])) --b;
  return s.substring(a, b);
}

static bool parseFloatKey(const String &line, const __FlashStringHelper* key, float &out) {
  String k(key); k += F("=");
  if (!line.startsWith(k)) return false;
  out = trimBoth(line.substring(k.length())).toFloat(); return true;
}

static bool parseIntKey(const String &line, const __FlashStringHelper* key, int &out) {
  String k(key); k += F("=");
  if (!line.startsWith(k)) return false;
  out = trimBoth(line.substring(k.length())).toInt(); return true;
}

static bool parseFloatCSV4(const String &line, const __FlashStringHelper* key, float out[4]) {
  String k(key); k += F("=");
  if (!line.startsWith(k)) return false;
  String rest = line.substring(k.length());
  int idx = 0, start = 0;
  while (idx < 4) {
    int comma = rest.indexOf(',', start);
    String tok = (comma < 0) ? rest.substring(start) : rest.substring(start, comma);
    tok.trim();
    if (!tok.length()) break;
    out[idx++] = tok.toFloat();
    if (comma < 0) break;
    start = comma + 1;
  }
  return (idx == 4);
}

bool loadConfigFromSD(const char* path) {
  File f = SD.open(path, FILE_READ);
  if (!f) return false;
  String line, low;
  // Tracks which keys this file actually contained, so keys added to the format after a
  // given SD card's config was first written (like the offsets below) get backfilled into
  // the file rather than silently defaulting every boot with no record of it on disk.
  bool sawOffsetX = false, sawOffsetY = false;
  while (f.available()) {
    line = f.readStringUntil('\n'); line.replace(F("\r"), F(""));
    line = trimBoth(line);
    if (!line.length()) continue;
    low = line;
    low.toLowerCase();
    if (low.startsWith(F("#")) || low.startsWith(F(";"))) continue;

    // parseXxxKey() itself checks the "key=" prefix, so there's no need for a separate
    // startsWith() gate duplicating each key string before it -- one copy of each name,
    // in flash via F(), instead of two.
    if (parseFloatKey(low, F("y_band_mm"), CFG.yBandAdvanceMM)) continue;
    if (parseFloatKey(low, F("mm_per_pixel"), CFG.mmPerPixel)) continue;
    if (parseFloatKey(low, F("led_spacing_mm"), CFG.ledSpacingMM)) continue;
    if (parseIntKey  (low, F("step_pulse_us"), CFG.stepPulseUs)) continue;
    if (parseFloatKey(low, F("offset_x_mm"), CFG.offsetXmm)) { sawOffsetX = true; continue; }
    if (parseFloatKey(low, F("offset_y_mm"), CFG.offsetYmm)) { sawOffsetY = true; continue; }
    if (parseFloatKey(low, F("max_speed_x_mm"), CFG.maxSpeedXmm)) continue;
    if (parseFloatKey(low, F("accel_x_mm"), CFG.accelXmm)) continue;
    if (parseFloatKey(low, F("max_speed_y_mm"), CFG.maxSpeedYmm)) continue;
    if (parseFloatKey(low, F("accel_y_mm"), CFG.accelYmm)) continue;

    if (parseFloatCSV4(low, F("led_scales"), CFG.ledScale)) continue;
    if (parseFloatKey(low, F("led1_scale"), CFG.ledScale[0])) continue;
    if (parseFloatKey(low, F("led2_scale"), CFG.ledScale[1])) continue;
    if (parseFloatKey(low, F("led3_scale"), CFG.ledScale[2])) continue;
    if (parseFloatKey(low, F("led4_scale"), CFG.ledScale[3])) continue;

    if (low.startsWith(F("invert_image="))) {
      String k(F("invert_image=")); String v = trimBoth(low.substring(k.length())); v.toLowerCase();
      CFG.invertImage = (v==F("1") || v==F("true") || v==F("yes") || v==F("on")); continue;
    }
  }
  f.close();

  if (!sawOffsetX || !sawOffsetY) saveConfigToSD(path); // Backfill: write the full config
  // (offsets included, at whatever default/loaded value they now hold) so this file has
  // them explicitly from here on.
  return true;
}

void applyConfig() {
  MM_PER_PIXEL   = CFG.mmPerPixel;
  LED_SPACING_MM = CFG.ledSpacingMM;
  STEP_PULSE_US  = CFG.stepPulseUs;
  for (int i = 0; i < 4; i++) LED_SCALE[i] = CFG.ledScale[i];

  STEPS_PER_PIXEL = max(1, (int)(STEPS_PER_MM_X * MM_PER_PIXEL + 0.5f));
  OFFSET_PIXELS   = max(1, (int)(LED_SPACING_MM / MM_PER_PIXEL + 0.5f));

  applyMotionConfig();
}

void writeDefaultConfigIfMissing(const char* path) {
  if (SD.exists(path)) return;
  File f = SD.open(path, FILE_WRITE);
  if (!f) {
    Serial.println(F("[CFG] Could not create default config"));
    return;
  }
  f.println(F("# UV Printer config (key=value). Comments start with # or ;"));
  f.println(F("y_band_mm=8.2"));
  f.println(F("mm_per_pixel=2.0"));
  f.println(F("led_spacing_mm=7.0"));
  f.println(F("step_pulse_us=5"));
  f.println(F("led_scales=1.000,1.000,1.000,1.000"));
  f.println(F("invert_image=1"));
  f.println(F("offset_x_mm=0.0"));
  f.println(F("offset_y_mm=0.0"));
  f.println(F("max_speed_x_mm=10.0"));
  f.println(F("accel_x_mm=20.0"));
  f.println(F("max_speed_y_mm=10.0"));
  f.println(F("accel_y_mm=20.0"));
  f.close();
}

bool saveConfigToSD(const char* path) {
  CFG.mmPerPixel     = MM_PER_PIXEL;
  CFG.ledSpacingMM   = LED_SPACING_MM;
  CFG.stepPulseUs    = STEP_PULSE_US;
  for (int i = 0; i < 4; i++) CFG.ledScale[i] = LED_SCALE[i];

  // FILE_WRITE opens for append, not overwrite -- without removing the old file first,
  // every save would pile another full copy of these keys onto the end rather than
  // replacing the previous values (which the "last one wins" parsing above would then
  // read back correctly, but the file would grow forever and get harder to hand-edit).
  if (SD.exists(path)) SD.remove(path);
  File f = SD.open(path, FILE_WRITE);
  if (!f) return false;

  f.println(F("# UV Printer config (generated by device)"));
  f.print(F("y_band_mm="));      f.println(String(CFG.yBandAdvanceMM, 3));
  f.print(F("mm_per_pixel="));   f.println(String(CFG.mmPerPixel, 4));
  f.print(F("led_spacing_mm=")); f.println(String(CFG.ledSpacingMM, 3));
  f.print(F("step_pulse_us=")); f.println(CFG.stepPulseUs);
  f.print(F("offset_x_mm="));    f.println(String(CFG.offsetXmm, 3));
  f.print(F("offset_y_mm="));    f.println(String(CFG.offsetYmm, 3));
  f.print(F("max_speed_x_mm=")); f.println(String(CFG.maxSpeedXmm, 2));
  f.print(F("accel_x_mm="));     f.println(String(CFG.accelXmm, 2));
  f.print(F("max_speed_y_mm=")); f.println(String(CFG.maxSpeedYmm, 2));
  f.print(F("accel_y_mm="));     f.println(String(CFG.accelYmm, 2));
  f.print(F("led_scales="));
  f.print(String(LED_SCALE[0],3)); f.print(F(","));
  f.print(String(LED_SCALE[1],3)); f.print(F(","));
  f.print(String(LED_SCALE[2],3)); f.print(F(","));
  f.println(String(LED_SCALE[3],3));
  f.print(F("invert_image=")); f.println(CFG.invertImage ? F("1") : F("0"));
  f.close();
  return true;
}

bool loadCalibrationFile(const String &path) {
  File f = SD.open(path);
  if (!f) return false;
  String all;
  while (f.available()) all += (char)f.read();
  f.close();

  int n = 0, start = 0;
  while (n < 16) {
    int comma = all.indexOf(',', start);
    String tok = (comma < 0) ? all.substring(start) : all.substring(start, comma);
    tok.trim();
    if (tok.length() == 0) break;
    LUT16[n++] = tok.toFloat();
    if (comma < 0) break;
    start = comma + 1;
  }
  if (n == 16) {
    // Record where the active LUT came from (basename only -- the OLED is 21 chars wide).
    int slash = path.lastIndexOf('/');
    String base = (slash >= 0) ? path.substring(slash + 1) : path;
    base.toCharArray(loadedLUTName, sizeof(loadedLUTName));
  }
  return (n == 16);
}
// --- LUT upload from the ESP8266 (Wi-Fi) ---------------------------------------------
// Stop-and-wait, every line acked, so no burst ever comes near the 64-byte RX buffer:
//   ESP -> "LUTB:<name>"                 Mega -> "LUTACK"
//   ESP -> "LUTD:<i>,<v>,<v>,<v>,<v>"     Mega -> "LUTACK"   (i = 0, 4, 8, 12)
//   ESP -> "LUTE"                        Mega -> "LUTOK:<name>.txt" or "LUTERR:<why>"
// Any step can answer "LUTERR:<why>" instead, which also abandons the transfer. The new
// file is written to /calibrations/<name>.txt and loaded as the active LUT straight away.
static bool lutXferActive = false;
static char lutXferName[20];
static float lutXferVals[16];
static uint8_t lutXferGot = 0;  // bit per 4-value block received

static void lutReplyErr(const __FlashStringHelper *why) {
  lutXferActive = false;
  ESP_SERIAL.print(F("LUTERR:")); ESP_SERIAL.println(why);
}

static bool lutNameOk(const String &n) {
  if (n.length() == 0 || n.length() >= sizeof(lutXferName)) return false;
  for (unsigned i = 0; i < n.length(); i++) {
    char c = n[i];
    if (!isalnum((unsigned char)c) && c != '_' && c != '-') return false;
  }
  return true;
}

static bool saveAndLoadXferLut(String &pathOut) {
  if (!SD.exists("/calibrations")) SD.mkdir("/calibrations");
  pathOut = String(F("/calibrations/")) + lutXferName + F(".txt");
  // FILE_WRITE appends -- remove first so a re-upload under the same name replaces it.
  if (SD.exists(pathOut.c_str())) SD.remove(pathOut.c_str());
  File f = SD.open(pathOut.c_str(), FILE_WRITE);
  if (!f) return false;
  for (int i = 0; i < 16; i++) {
    if (i) f.print(',');
    f.print(String(lutXferVals[i], 2));
  }
  f.println();
  f.close();
  return loadCalibrationFile(pathOut);
}

int handleEspLutLine(const String &line) {
  if (line.startsWith(F("LUTB:"))) {
    String name = line.substring(5);
    name.trim();
    if (!lutNameOk(name)) { lutReplyErr(F("bad name")); return 1; }
    name.toCharArray(lutXferName, sizeof(lutXferName));
    lutXferGot = 0;
    lutXferActive = true;
    ESP_SERIAL.println(F("LUTACK"));
    return 1;
  }
  if (line.startsWith(F("LUTD:"))) {
    if (!lutXferActive) { lutReplyErr(F("no transfer")); return 1; }
    String rest = line.substring(5);
    int comma = rest.indexOf(',');
    int base = (comma > 0) ? rest.substring(0, comma).toInt() : -1;
    if (base < 0 || base > 12 || base % 4) { lutReplyErr(F("bad block")); return 1; }
    int n = 0, start = comma + 1;
    while (n < 4) {
      int next = rest.indexOf(',', start);
      String tok = (next < 0) ? rest.substring(start) : rest.substring(start, next);
      tok.trim();
      if (!tok.length()) break;
      lutXferVals[base + n++] = tok.toFloat();
      if (next < 0) break;
      start = next + 1;
    }
    if (n != 4) { lutReplyErr(F("bad block")); return 1; }
    lutXferGot |= (1 << (base / 4));
    ESP_SERIAL.println(F("LUTACK"));
    return 1;
  }
  if (line == F("LUTE")) {
    if (!lutXferActive) { lutReplyErr(F("no transfer")); return 1; }
    lutXferActive = false;
    if (lutXferGot != 0x0F) { lutReplyErr(F("missing values")); return 1; }
    // Same rules the calibration tool's lut_format.py enforces: entry 0 is "no exposure",
    // exposures never decrease, and nothing absurd (a typo'd 3000 s would cook the paper).
    if (fabs(lutXferVals[0]) > 0.005f) { lutReplyErr(F("entry 0 must be 0")); return 1; }
    for (int i = 1; i < 16; i++) {
      if (lutXferVals[i] < lutXferVals[i - 1]) { lutReplyErr(F("values must not decrease")); return 1; }
    }
    if (lutXferVals[15] <= 0.0f || lutXferVals[15] > 600.0f) { lutReplyErr(F("max must be 0-600s")); return 1; }
    String path;
    if (!saveAndLoadXferLut(path)) { lutReplyErr(F("SD write/load failed")); return 1; }
    ESP_SERIAL.print(F("LUTOK:")); ESP_SERIAL.print(lutXferName); ESP_SERIAL.println(F(".txt"));
    return 2;
  }
  return 0;
}

// --- BMP upload from the ESP8266 (Wi-Fi) ---------------------------------------------
// Same stop-and-wait idea as the LUT upload, for print images:
//   ESP -> "BMPB:<name>"                   Mega -> "BMPACK"
//   ESP -> "BMPD:<seq>,<hex>,<sum>"        Mega -> "BMPACK"   (<=48 bytes per line)
//   ESP -> "BMPE:<total bytes>"            Mega -> "BMPOK:<name>.bmp"
//   ESP -> "BMPX"                          (abort; Mega deletes the partial file)
// Any step can answer "BMPERR:<why>" instead. <seq> counts from 0; <sum> is the 16-bit sum
// of the chunk's bytes, in hex. A repeat of the previous <seq> is re-acked without being
// written again, so a lost ack can't duplicate data. Each BMPD line is up to ~110 chars,
// MORE than the 64-byte RX buffer, so the Mega must be actively reading while a line
// arrives: every slow step (SD write, OLED redraw) happens before the ack, never after.
//
// Once BMPB is accepted the Mega stays in receiveEspBmp() until the transfer ends or goes
// quiet for 5 s: chunks then arrive back to back instead of once per menu redraw. The file
// is written to /prints/<name>.tmp and only renamed to <name>.bmp when complete.
static const uint8_t BMP_NAME_MAX = 24;
static const unsigned long BMP_IDLE_TIMEOUT_MS = 5000;

static bool bmpNameOk(const String &n) {
  if (n.length() == 0 || n.length() > BMP_NAME_MAX) return false;
  for (unsigned i = 0; i < n.length(); i++) {
    char c = n[i];
    if (!isalnum((unsigned char)c) && c != '_' && c != '-') return false;
  }
  return true;
}

static int hexNibble(char c) {
  if (c >= '0' && c <= '9') return c - '0';
  if (c >= 'a' && c <= 'f') return c - 'a' + 10;
  if (c >= 'A' && c <= 'F') return c - 'A' + 10;
  return -1;
}

static void bmpReplyErr(const __FlashStringHelper *why) {
  ESP_SERIAL.print(F("BMPERR:")); ESP_SERIAL.println(why);
}

static void drawBmpProgress(const char *name, uint32_t bytes) {
  oledHeader(F("Print via Wi-Fi"));
  display.setCursor(0, 20); display.print(F("Receiving:"));
  display.setCursor(0, 30); display.print(name);
  display.setCursor(0, 42); display.print(bytes); display.print(F(" bytes"));
  display.sendBuffer();
}

// Runs the whole transfer once BMPB:<name> has arrived. Returns true if a new file was
// saved to /prints.
static bool receiveEspBmp(const String &name) {
  if (!SD.exists("/prints")) SD.mkdir("/prints");
  char tmpPath[40], finalPath[40], nameBuf[BMP_NAME_MAX + 1];
  name.toCharArray(nameBuf, sizeof(nameBuf));
  snprintf(tmpPath, sizeof(tmpPath), "/prints/%s.tmp", nameBuf);
  snprintf(finalPath, sizeof(finalPath), "/prints/%s.bmp", nameBuf);
  if (SD.exists(tmpPath)) SD.remove(tmpPath);
  File f = SD.open(tmpPath, FILE_WRITE);
  if (!f) { bmpReplyErr(F("can't create file on SD")); return false; }

  // Slow work (OLED redraws, which take tens of ms) only ever happens *before* an ack:
  // after the ack the ESP sends the next ~110-byte line straight away, and the real RX
  // buffer is only 64 bytes (see uv_globals.h), so the loop must be reading by then.
  drawBmpProgress(nameBuf, 0);
  ESP_SERIAL.println(F("BMPACK"));

  static char line[128];
  uint8_t len = 0;
  long expectSeq = 0;
  uint32_t written = 0, lastDrawn = 0;
  unsigned long lastByte = millis();
  bool ok = false;

  while (millis() - lastByte < BMP_IDLE_TIMEOUT_MS) {
    if (!ESP_SERIAL.available()) continue;
    char c = ESP_SERIAL.read();
    lastByte = millis();
    if (c != '\n') {
      if (c != '\r' && len < sizeof(line) - 1) line[len++] = c;
      continue;
    }
    line[len] = '\0';
    len = 0;

    if (strncmp(line, "BMPD:", 5) == 0) {
      char *p = line + 5;
      char *c1 = strchr(p, ',');
      char *c2 = c1 ? strchr(c1 + 1, ',') : nullptr;
      if (!c1 || !c2) { bmpReplyErr(F("bad chunk")); break; }
      long seq = atol(p);
      if (seq == expectSeq - 1) { ESP_SERIAL.println(F("BMPACK")); continue; }  // resend: ack again
      if (seq != expectSeq) { bmpReplyErr(F("chunk out of order")); break; }
      char *hex = c1 + 1;
      int hexLen = c2 - hex;
      if (hexLen <= 0 || hexLen % 2 || hexLen > 96) { bmpReplyErr(F("bad chunk")); break; }
      uint8_t buf[48];
      uint16_t sum = 0;
      bool hexOk = true;
      for (int i = 0; i < hexLen / 2; i++) {
        int hi = hexNibble(hex[2 * i]), lo = hexNibble(hex[2 * i + 1]);
        if (hi < 0 || lo < 0) { hexOk = false; break; }
        buf[i] = (uint8_t)((hi << 4) | lo);
        sum += buf[i];
      }
      if (!hexOk || (uint16_t)strtoul(c2 + 1, nullptr, 16) != sum) { bmpReplyErr(F("checksum mismatch")); break; }
      if (f.write(buf, hexLen / 2) != (size_t)(hexLen / 2)) { bmpReplyErr(F("SD write failed (card full?)")); break; }
      written += hexLen / 2;
      expectSeq++;
      if (written - lastDrawn >= 2048) { drawBmpProgress(nameBuf, written); lastDrawn = written; }
      ESP_SERIAL.println(F("BMPACK"));  // last: the next line starts arriving right after
    } else if (strncmp(line, "BMPE:", 5) == 0) {
      if ((uint32_t)atol(line + 5) != written) { bmpReplyErr(F("size mismatch")); break; }
      f.close();
      if (SD.exists(finalPath)) SD.remove(finalPath);
      if (!SD.rename(tmpPath, finalPath)) { bmpReplyErr(F("SD rename failed")); SD.remove(tmpPath); return false; }
      ESP_SERIAL.print(F("BMPOK:")); ESP_SERIAL.print(nameBuf); ESP_SERIAL.println(F(".bmp"));
      ok = true;
      break;
    } else if (strcmp(line, "BMPX") == 0) {
      break;  // sender gave up; no reply expected
    }
    // Anything else (the ESP's '#' debug lines, status chatter) is ignored mid-transfer.
  }

  if (!ok) {
    f.close();
    SD.remove(tmpPath);
  }
  return ok;
}

int handleEspBmpLine(const String &line) {
  if (!line.startsWith(F("BMPB:"))) {
    // A stray data/end line with no transfer open: refuse it so the sender stops waiting.
    if (line.startsWith(F("BMPD:")) || line.startsWith(F("BMPE:"))) { bmpReplyErr(F("no transfer")); return 1; }
    return line == F("BMPX") ? 1 : 0;
  }
  String name = line.substring(5);
  name.trim();
  if (!bmpNameOk(name)) { bmpReplyErr(F("bad name")); return 1; }
  return receiveEspBmp(name) ? 2 : 1;
}
