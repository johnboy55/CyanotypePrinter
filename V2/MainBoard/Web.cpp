#include "Web.h"
#include "HeadClient.h"
#include "MainBoard.h"
#include "Motion.h"
#include "Printer.h"
#include "Store.h"
#include "WebPage.h"
#include "WifiWhy.h"
#include <ESPmDNS.h>
#include <WebServer.h>
#include <WiFi.h>

namespace web {

static WebServer server(80);
static bool ownNet = false;
static String why;                                          // what was said about a failed connection, for "wifi"
static volatile bool settled = false;                       // the start-up attempt is over, why no longer changes

class Both : public Print {                                 // to the serial port and into why
  size_t write(uint8_t c) override { return write(&c, 1); }
  size_t write(const uint8_t *b, size_t n) override { Serial.write(b, n); why.concat((const char *)b, n); return n; }
};

void wifiReport(Print &out) {
  if (!settled) { out.println("Wi-Fi: still trying, ask again in half a minute"); return; }
  if (ownNet) {
    out.print(why);
    out.printf("Wi-Fi: on its own network CyanoPrinter, address %s. Restart the board to try again\n", address().c_str());
  } else if (WiFi.status() == WL_CONNECTED) {
    out.printf("Wi-Fi: connected to \"%s\", channel %d, signal %d dBm (%s), address %s, %lu failures since start\n", WiFi.SSID().c_str(),
               (int)WiFi.channel(), (int)WiFi.RSSI(), wifiwhy::strength(WiFi.RSSI()), address().c_str(), (unsigned long)wifiwhy::failures);
  } else wifiwhy::printReason(out, "not connected now, last reason");
}

std::string address() {
  IPAddress a = ownNet ? WiFi.softAPIP() : WiFi.localIP();
  return a == IPAddress(0, 0, 0, 0) ? "no network" : std::string(a.toString().c_str());
}

static std::string esc(const std::string &in) {
  std::string o = "\"";
  for (char c : in) {
    if (c == '"' || c == '\\') { o += '\\'; o += c; }
    else if (c == '\n') o += "\\n";
    else if ((unsigned char)c >= 32) o += c;
  }
  return o + "\"";
}

static void answer(const std::string &error) {
  server.send(error.empty() ? 200 : 409, "text/plain", error.empty() ? "ok" : error.c_str());
}

// Password, if one is set; and for anything that changes something a header only our own page sends, so that another
// web site open in the same browser cannot press buttons here.
static bool allowed(bool changes) {
  std::string pw = store::settings().webPass;
  if (pw.size() && !server.authenticate("printer", pw.c_str())) { server.requestAuthentication(); return false; }
  if (changes && server.header("X-Printer") != "1") { server.send(403, "text/plain", "forbidden"); return false; }
  return true;
}
static std::string notNow() { return printer::status().busy ? "not while the printer is busy" : ""; }
static std::string arg(const char *n) { return server.arg(n).c_str(); }

static void getStatus() {
  if (!allowed(false)) return;
  printer::Status s = printer::status();
  head::State h = head::state();
  char b[160];
  std::string j = "{\"busy\":" + std::string(s.busy ? "true" : "false") + ",\"doing\":" + esc(s.doing) + ",\"file\":" + esc(s.file) +
                  ",\"error\":" + esc(s.error) + ",\"note\":" + esc(s.note) + ",\"lut\":" + esc(store::lutName()) +
                  ",\"staged\":" + esc(printer::staged()) + ",\"head\":" + esc(head::problem()) + ",\"warn\":" + esc(store::warnings()) +
                  ",\"estop\":" + (motion::estop() ? "true" : "false");
  snprintf(b, sizeof b, ",\"line\":%d,\"lines\":%d,\"pct\":%d,\"left\":%lu,\"x\":%.1f,\"y\":%.1f,\"z\":%.2f,\"ledC\":%.1f}", s.line, s.lines,
           (int)(s.fraction * 100), (unsigned long)s.secondsLeft, motion::position(motion::X), motion::position(motion::Y),
           h.tele.zUm / 1000.0f, h.tele.ledC100 == headlink::NO_TEMP ? 0.0f : h.tele.ledC100 / 100.0f);
  server.send(200, "application/json", (j + b).c_str());
}

static void getFiles() {
  if (!allowed(false)) return;
  std::string j = "{\"prints\":[", sep;
  for (const std::string &n : store::list(store::PRINTS, ".bmp")) { j += sep + esc(n); sep = ","; }
  j += "],\"luts\":["; sep = "";
  for (const std::string &n : store::list(store::LUTS, ".txt")) { j += sep + esc(n); sep = ","; }
  server.send(200, "application/json", (j + "]}").c_str());
}

// Uploads go to a temporary name first, so a broken transfer never replaces a good file.
static File up;
static std::string upError, upName;
static const char *const UP_TMP = "/upload.tmp";
static void uploadPart() {
  HTTPUpload &u = server.upload();
  if (u.status == UPLOAD_FILE_START) {
    upName = u.filename.c_str();
    std::string pw = store::settings().webPass;
    if ((pw.size() && !server.authenticate("printer", pw.c_str())) || server.header("X-Printer") != "1") upError = "forbidden";
    else if ((upError = notNow()).empty()) {
      if (!store::goodName(upName, ".bmp") && !store::goodName(upName, ".txt")) upError = "only .bmp pictures and .txt exposure tables";
      else if (!(up = store::fs().open(UP_TMP, FILE_WRITE))) upError = "cannot write to the SD card";
    }
  } else if (u.status == UPLOAD_FILE_WRITE) {
    if (upError.empty() && printer::status().busy) upError = "the printer started a job";
    if (upError.empty() && up.write(u.buf, u.currentSize) != u.currentSize) upError = "SD card full or faulty";
  } else {
    if (u.status == UPLOAD_FILE_ABORTED) upError = "upload broken off";
    if (up) up.close();
  }
}
static void uploadDone() {
  if (!allowed(true)) return;
  if (upError.empty() && upName.size()) {
    bool bmp = store::goodName(upName, ".bmp");
    std::string to = std::string(bmp ? store::PRINTS : store::LUTS) + "/" + upName;
    if (!bmp) {                                             // check a table before it can be chosen
      File f = store::fs().open(UP_TMP);
      std::string t(min(f.size(), (size_t)4096), ' ');
      f.read((uint8_t *)&t[0], t.size());
      f.close();
      Lut l;
      parseLut(t, l, &upError);
    }
    if (upError.empty()) {
      store::fs().mkdir(bmp ? store::PRINTS : store::LUTS);
      store::fs().remove(to.c_str());
      if (!store::fs().rename(UP_TMP, to.c_str())) upError = "cannot store the file";
    }
  }
  store::fs().remove(UP_TMP);
  answer(upName.empty() ? "no file" : upError);
  upName.clear(); upError.clear();
}

static void task(void *) {
  Settings s = store::settings();
  WiFi.persistent(false);                                   // no flash writes: they would hold up the step interrupts
  WiFi.setHostname("cyanotype");
  Both log;
  if (s.wifiSsid.empty()) log.println("Wi-Fi: no wifi_ssid in the settings");
  else {
    wifiwhy::watch();
    log.printf("Wi-Fi: joining \"%s\"\n", s.wifiSsid.c_str());
    WiFi.mode(WIFI_STA);
    WiFi.setSleep(false);
    WiFi.setAutoReconnect(true);
    WiFi.begin(s.wifiSsid.c_str(), s.wifiPass.c_str());
    for (int i = 0; i < 80 && WiFi.status() != WL_CONNECTED; i++) { vTaskDelay(pdMS_TO_TICKS(250)); wifiwhy::follow(log); }
    if (WiFi.status() != WL_CONNECTED) wifiwhy::explain(log, s.wifiSsid, s.wifiPass);
  }
  if (WiFi.status() != WL_CONNECTED) {                      // decided once at start-up: no scanning and restarting in a loop
    ownNet = true;
    WiFi.mode(WIFI_AP);
    WiFi.softAP("CyanoPrinter", "cyanotype");
  }
  settled = true;
  MDNS.begin("cyanotype");
  const char *keep[] = {"X-Printer"};
  server.collectHeaders(keep, 1);
  server.on("/", HTTP_GET, [] { if (allowed(false)) server.send_P(200, "text/html", WEB_PAGE); });
  server.on("/status", HTTP_GET, getStatus);
  server.on("/files", HTTP_GET, getFiles);
  server.on("/light.csv", HTTP_GET, [] {                    // what the light sensor saw last
    if (!allowed(false)) return;
    File f = store::fs().open("/light.csv");
    if (f) { server.streamFile(f, "text/csv"); f.close(); } else server.send(404, "text/plain", "not measured yet");
  });
  server.on("/config", HTTP_GET, [] { if (allowed(false)) server.send(200, "text/plain", formatSettings(store::settings(), true).c_str()); });
  server.on("/config", HTTP_POST, [] { if (!allowed(true)) return; std::string e = notNow(); answer(e.size() ? e : store::replaceAll(arg("text"))); });
  server.on("/lut", HTTP_POST, [] { if (!allowed(true)) return; std::string e = notNow(); answer(e.size() ? e : store::chooseLut(arg("name"))); });
  server.on("/offer", HTTP_POST, [] {
    if (!allowed(true)) return;
    std::string e = notNow(), n = arg("name");
    if (e.empty() && !store::goodName(n, ".bmp")) e = "no such picture";
    if (e.empty()) printer::stage(n);
    answer(e);
  });
  server.on("/delete", HTTP_POST, [] {
    if (!allowed(true)) return;
    std::string e = notNow(), n = arg("name");
    const char *dir = store::goodName(n, ".bmp") ? store::PRINTS : store::goodName(n, ".txt") ? store::LUTS : nullptr;
    if (e.empty() && (!dir || !store::fs().remove((std::string(dir) + "/" + n).c_str()))) e = "cannot delete it";
    answer(e);
  });
  server.on("/cancel", HTTP_POST, [] { if (!allowed(true)) return; printer::cancel(); answer(""); });
  server.on("/upload", HTTP_POST, uploadDone, uploadPart);
  server.begin();
  Serial.printf("web page: http://%s (http://cyanotype.local)%s\n", address().c_str(), ownNet ? ", own network CyanoPrinter, password cyanotype" : "");
  for (uint32_t n = 0;; n++) {
    server.handleClient();
    if (!ownNet && n % 128 == 0) wifiwhy::follow(Serial);
    vTaskDelay(pdMS_TO_TICKS(3));
  }
}

void begin() { xTaskCreatePinnedToCore(task, "web", 10240, nullptr, 2, nullptr, 0); }

}  // namespace web
