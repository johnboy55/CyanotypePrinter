#include "Store.h"
#include "Bmp.h"
#include "MainBoard.h"
#include <SD_MMC.h>
#include <algorithm>

namespace store {

const char *const PRINTS = "/prints", *const LUTS = "/calibrations";
static const char *const CFG = "/config/uv.cfg", *const CFG_TMP = "/config/uv.tmp", *const CFG_V1 = "/config/uv_v1.cfg";

static SemaphoreHandle_t lock;
struct Lock { Lock() { xSemaphoreTakeRecursive(lock, portMAX_DELAY); } ~Lock() { xSemaphoreGiveRecursive(lock); } };
static Settings cur;
static Lut table;
static std::string tableName, warn;
static bool mounted = false;

fs::FS &fs() { return SD_MMC; }
bool cardOk() { return mounted; }
std::string warnings() { Lock l; return warn; }
Settings settings() { Lock l; return cur; }
Lut lut() { Lock l; return table; }
std::string lutName() { Lock l; return table.valid ? tableName : ""; }

static bool readText(const char *path, std::string &out, size_t max = 16384) {
  File f = SD_MMC.open(path, FILE_READ);
  if (!f || f.isDirectory() || f.size() > max) return false;
  out.resize(f.size());
  return f.read((uint8_t *)&out[0], out.size()) == out.size();
}

bool writeText(const char *path, const std::string &text) {
  File f = SD_MMC.open(path, FILE_WRITE);
  bool ok = f && f.write((const uint8_t *)text.data(), text.size()) == text.size();
  if (f) f.close();
  return ok;
}

// Written beside the old file and then swapped, so pulling the plug cannot leave half a file.
// (V1 appended, and ended up with the same key several times in one file.)
static bool writeSettings() {
  std::string t = formatSettings(cur);
  SD_MMC.mkdir("/config");
  std::string back;
  if (!writeText(CFG_TMP, t) || !readText(CFG_TMP, back) || back != t) return false;
  if (SD_MMC.exists(CFG) && !SD_MMC.remove(CFG)) return false;
  return SD_MMC.rename(CFG_TMP, CFG);
}

static std::string loadLut(const std::string &name) {
  std::string text, why;
  if (!goodName(name, ".txt")) return "bad table name";
  if (!readText((std::string(LUTS) + "/" + name).c_str(), text)) return name + " cannot be read";
  Lut l;
  if (!parseLut(text, l, &why)) return name + " " + why;
  table = l;
  tableName = name;
  return "";
}

bool begin() {
  if (!lock) lock = xSemaphoreCreateRecursiveMutex();
  Lock l;
  warn.clear();
  SD_MMC.setPins(pins::SD_CLK, pins::SD_CMD, pins::SD_D0);
  mounted = SD_MMC.begin("/sdcard", true) && SD_MMC.cardType() != CARD_NONE;
  if (!mounted) { warn = "no SD card\n"; return false; }
  std::string text;
  if (!SD_MMC.exists(CFG) && SD_MMC.exists(CFG_TMP)) SD_MMC.rename(CFG_TMP, CFG);      // plug pulled between the two steps
  if (readText(CFG, text)) {
    SettingsReport rep;
    parseSettings(text, cur, rep);
    warn = rep.warnings;
    if (rep.fromV1) {                       // keep John's V1 file under another name and write a V2 one
      if (!SD_MMC.exists(CFG_V1)) SD_MMC.rename(CFG, CFG_V1);
      warn += writeSettings() ? "uv.cfg was for V1: kept as uv_v1.cfg, new one written\n" : "could not write the new uv.cfg\n";
    }
  } else if (!writeSettings()) {
    warn += "could not write uv.cfg\n";
  }
  if (cur.lut.empty()) warn += "no exposure table chosen\n";
  else { std::string e = loadLut(cur.lut); if (e.size()) warn += e + "\n"; }
  return true;
}

std::string save() {
  Lock l;
  if (!mounted) return "no SD card: not saved";
  return writeSettings() ? "" : "could not write the settings to the SD card";
}

std::string set(const std::string &key, const std::string &value) {
  Lock l;
  if (key == "lut") return chooseLut(value);
  std::string why;
  return setSetting(cur, key, value, &why) ? save() : why;
}

std::string replaceAll(const std::string &text) {
  Lock l;
  Settings s = cur;
  SettingsReport rep;
  parseSettings(text, s, rep);
  if (rep.fromV1) return "this is a V1 settings file (no hw=2 line)";
  if (s.wifiPass == "********") s.wifiPass = cur.wifiPass;          // the web page never gets to see these
  if (s.webPass == "********") s.webPass = cur.webPass;
  if (rep.warnings.size()) return rep.warnings;                     // all or nothing
  cur = s;
  std::string e = save();
  if (e.empty() && cur.lut.size() && cur.lut != tableName) e = loadLut(cur.lut);
  return e;
}

std::string chooseLut(const std::string &name) {
  Lock l;
  std::string e = loadLut(name);
  if (e.size()) return e;
  cur.lut = name;
  return save();
}

bool goodName(const std::string &n, const char *ext) {
  size_t x = strlen(ext);
  if (n.size() <= x || n.size() > 64 || n[0] == '.' || strcasecmp(n.c_str() + n.size() - x, ext)) return false;
  for (char c : n) if ((unsigned char)c < 32 || strchr("/\\:*?\"<>|", c)) return false;
  return true;
}

std::vector<std::string> list(const char *dir, const char *ext) {
  std::vector<std::string> v;
  File d = SD_MMC.open(dir);
  if (!d || !d.isDirectory()) return v;
  while (File f = d.openNextFile()) {
    std::string n = f.name();
    if (!f.isDirectory() && goodName(n, ext)) v.push_back(n);
    if (v.size() >= 200) break;
  }
  std::sort(v.begin(), v.end(), [](const std::string &a, const std::string &b) { return strcasecmp(a.c_str(), b.c_str()) < 0; });
  return v;
}

static bool readAt(void *ctx, uint32_t at, void *dst, size_t n) {
  File &f = *(File *)ctx;
  return f.seek(at) && f.read((uint8_t *)dst, n) == n;
}

std::string loadImage(const std::string &name, Picture &out) {
  freeImage(out);
  if (!goodName(name, ".bmp")) return "bad file name";
  File f = SD_MMC.open((std::string(PRINTS) + "/" + name).c_str(), FILE_READ);
  if (!f) return name + " cannot be opened";
  BmpInfo i;
  std::string why;
  if (!bmpOpen(readAt, &f, f.size(), i, &why)) return why;
  out.px = (uint8_t *)ps_malloc((size_t)i.w * i.h);
  uint8_t *row = (uint8_t *)malloc(i.stride);
  bool ok = out.px && row && bmpDecode(readAt, &f, i, out.px, row, &why);
  free(row);
  if (!ok) { freeImage(out); return why.size() ? why : "picture too big for memory"; }
  out.w = i.w; out.h = i.h;
  return "";
}
void freeImage(Picture &p) { free(p.px); p.px = nullptr; p.w = p.h = 0; }

}  // namespace store
