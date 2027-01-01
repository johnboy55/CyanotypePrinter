#include "WebConsole.h"
#include <WiFi.h>
#include <WebServer.h>
#include <ESPmDNS.h>
#include <Preferences.h>
#include "WebPage.h"
#include "WifiWhy.h"
#include "HeadProtocol.h"

LogTee con;

// ---------------- log ring buffer ----------------
size_t LogTee::write(uint8_t c) {
  Serial.write(c);
  buf_[total_ % N] = (char)c;
  total_++;
  if (c == '\n') web::poll();          // keep the page fed during long commands
  return 1;
}

size_t LogTee::write(const uint8_t *b, size_t n) {
  for (size_t i = 0; i < n; i++) write(b[i]);
  return n;
}

String LogTee::since(uint32_t from, uint32_t &next) const {
  if (total_ - from > N - 1 || from > total_) from = total_ > N - 1 ? total_ - (N - 1) : 0;
  String s;
  s.reserve(total_ - from);
  for (uint32_t i = from; i < total_; i++) s += buf_[i % N];
  next = total_;
  return s;
}

// ---------------- web ----------------
namespace web {

static WebServer server(80);
static HeadState *hs = nullptr;
static CheckSummary *summary = nullptr;
static bool busy = false, inPoll = false, started = false;
static String busyCmd, cachedStatus = "{}";
static uint32_t lastPoll = 0;
static const int QN = 8;
static const int HN = 150;                 // 150 samples x 2 s = 5 minutes
static int8_t hist[HN];
static int histCount = 0, histHead = 0;
static WifiStats ws;
static uint32_t lastSample = 0;

const WifiStats &wifiStats() { return ws; }

const char *rssiQuality(int r) {
  if (r >= -55) return "excellent";
  if (r >= -67) return "good";
  if (r >= -75) return "fair";
  if (r >= -85) return "weak";
  return "unusable";
}

static void sampleWifi() {
  ws.sta = (WiFi.getMode() & WIFI_MODE_STA) && WiFi.status() == WL_CONNECTED;
  if (!ws.sta) return;
  int r = WiFi.RSSI();
  if (r == 0) return;
  ws.rssi = r;
  if (ws.n == 0 || r < ws.minR) ws.minR = r;
  if (r > ws.maxR) ws.maxR = r;
  ws.sum += r;
  ws.n++;
  hist[(histHead + histCount) % HN] = (int8_t)r;
  if (histCount < HN) histCount++; else histHead = (histHead + 1) % HN;
}
static String queue[QN];
static int qHead = 0, qCount = 0;

static String jsonEscape(const String &in) {
  String o;
  o.reserve(in.length() + 16);
  for (size_t i = 0; i < in.length(); i++) {
    char c = in[i];
    if (c == '"' || c == '\\') { o += '\\'; o += c; }
    else if (c == '\n') o += "\\n";
    else if (c == '\r') {}
    else if ((uint8_t)c < 0x20) o += ' ';
    else o += c;
  }
  return o;
}

static int i2cRead8(uint8_t addr, uint8_t reg) {
  TwoWire &w = hs->wire;
  w.beginTransmission(addr);
  w.write(reg);
  if (w.endTransmission(false) != 0) return -1;
  if (w.requestFrom((int)addr, 1) != 1) return -1;
  return w.read();
}

static String buildStatus() {
  HeadState &h = *hs;
  char b[256];
  String j = "{";
  snprintf(b, sizeof b, "\"uptime\":%lu,\"ip\":\"%s\",", (unsigned long)(millis() / 1000), address().c_str());
  j += b;
  // LED
  j += "\"led\":{";
  snprintf(b, sizeof b, "\"pot\":%s,\"en\":%d,\"alert\":%d,", h.led.potPresent() ? "true" : "false",
           digitalRead(pins::LED_EN), digitalRead(pins::TMP_ALERT));
  j += b;
  float tl = NAN;
  hs->wire.beginTransmission(i2caddr::TMP75);
  hs->wire.write(0x00);
  if (hs->wire.endTransmission(false) == 0 && hs->wire.requestFrom((int)i2caddr::TMP75, 2) == 2) {
    int16_t raw = (int16_t)((hs->wire.read() << 8) | hs->wire.read());
    tl = raw / 256.0f;
  }
  int th = i2cRead8(i2caddr::EMC2101, 0x00);
  if (tl != tl) j += "\"tLed\":null,"; else { snprintf(b, sizeof b, "\"tLed\":%.2f,", tl); j += b; }
  if (th < 0) j += "\"tHead\":null,"; else { snprintf(b, sizeof b, "\"tHead\":%d,", (int8_t)th); j += b; }
  j += "\"ch\":[";
  for (int ch = 0; ch < LED_CHANNELS; ch++) {
    int code = h.led.readCode(ch);
    snprintf(b, sizeof b, "%s{\"gate\":%d,\"code\":%d,\"model\":%.3f,\"amps\":%.3f}", ch ? "," : "",
             digitalRead(pins::GATE[ch]), code, code < 0 ? 0.0f : LedDriver::modelAmps(code), h.led.senseAmps(ch, 8));
    j += b;
  }
  j += "]},";
  // Z
  uint32_t gs = 0, ds = 0, ch = 0;
  bool found = h.z.found();
  if (found) { h.z.readReg(tmc::GSTAT, gs); h.z.readReg(tmc::DRV_STATUS, ds); h.z.readReg(tmc::CHOPCONF, ch); }
  snprintf(b, sizeof b,
           "\"z\":{\"found\":%s,\"en\":%s,\"pos\":%ld,\"zmax\":%s,\"zmaxPin\":%d,\"gstat\":%lu,\"ds\":%lu,\"toff\":%lu,",
           found ? "true" : "false", h.z.enabled() ? "true" : "false", h.z.position, h.z.endstopHit() ? "true" : "false",
           digitalRead(pins::Z_MAX), (unsigned long)gs, (unsigned long)ds, (unsigned long)(ch & 0xF));
  j += b;
  j += "\"up\":\"" + jsonEscape(zBlocker(h, +1)) + "\",\"down\":\"" + jsonEscape(zBlocker(h, -1)) + "\"},";
  // probe
  snprintf(b, sizeof b, "\"probe\":{\"last\":\"%s\",\"out\":%d,\"deployed\":%s},", CrTouch::name(h.probe.lastCommand()),
           digitalRead(pins::PROBE_IN), h.probe.deployed() ? "true" : "false");
  j += b;
  // Wi-Fi
  j += "\"wifi\":{";
  if (ws.sta) {
    snprintf(b, sizeof b, "\"mode\":\"sta\",\"ssid\":\"%s\",\"ch\":%d,\"rssi\":%d,\"q\":\"%s\",\"min\":%d,\"max\":%d,\"avg\":%.1f,\"drops\":%lu,\"hist\":[",
             jsonEscape(WiFi.SSID()).c_str(), WiFi.channel(), ws.rssi, rssiQuality(ws.rssi), ws.minR, ws.maxR,
             ws.n ? (float)ws.sum / ws.n : 0.0f, (unsigned long)ws.drops);
    j += b;
    for (int i = 0; i < histCount; i++) { if (i) j += ','; j += String((int)hist[(histHead + i) % HN]); }
    j += "]";
  } else {
    snprintf(b, sizeof b, "\"mode\":\"ap\",\"ssid\":\"CyanoHead\",\"clients\":%d,\"drops\":%lu", WiFi.softAPgetStationNum(),
             (unsigned long)ws.drops);
    j += b;
  }
  j += "},";
  // last self-check
  snprintf(b, sizeof b, "\"check\":{\"pass\":%d,\"warn\":%d,\"fail\":%d,\"skip\":%d,", summary->pass, summary->warn,
           summary->fail, summary->skip);
  j += b;
  j += "\"worst\":\"" + jsonEscape(summary->worst) + "\",\"when\":\"" + jsonEscape(summary->when) + "\"}";
  j += "}";
  return j;
}

static void sendJson(const String &body) {
  server.sendHeader("Cache-Control", "no-store");
  server.send(200, "application/json", body);
}

static void handleStatus() {
  // Hardware is only read while no command runs: a test may be mid-I2C or mid-UART transaction.
  if (!busy) cachedStatus = buildStatus();
  String s = cachedStatus;
  s.remove(s.length() - 1);
  s += ",\"busy\":" + String(busy ? "true" : "false") + ",\"running\":\"" + jsonEscape(busyCmd) +
       "\",\"queued\":" + String(qCount) + "}";
  sendJson(s);
}

static void handleLog() {
  uint32_t from = server.hasArg("from") ? strtoul(server.arg("from").c_str(), nullptr, 10) : 0, next;
  String text = con.since(from, next);
  sendJson("{\"next\":" + String((unsigned long)next) + ",\"text\":\"" + jsonEscape(text) + "\"}");
}

static void handleCmd() {
  String c = server.arg("c");
  c.trim();
  if (!c.length()) { server.send(400, "text/plain", "empty"); return; }
  if (qCount >= QN) { server.send(503, "text/plain", "queue full"); return; }
  queue[(qHead + qCount) % QN] = c;
  qCount++;
  server.send(200, "text/plain", busy ? "queued" : "ok");
}

static void handleTxLog() {
  uint32_t since = server.hasArg("since") ? strtoul(server.arg("since").c_str(), nullptr, 10) : 0;
  sendJson(headlink::logJson(since));
}

static void handleAbort() {                 // works while a command is running: handled between steps / pulses
  headlink::requestAbort();
  server.send(200, "text/plain", "abort requested");
}

static void handleRoot() { server.send_P(200, "text/html", WEB_PAGE); }

String address() {
  if (WiFi.getMode() & WIFI_MODE_STA && WiFi.status() == WL_CONNECTED) return WiFi.localIP().toString();
  if (WiFi.getMode() & WIFI_MODE_AP) return WiFi.softAPIP().toString();
  return "none";
}

void saveWifi(const String &ssid, const String &pass) {
  Preferences p;
  p.begin("net", false);
  p.putString("ssid", ssid);
  p.putString("pass", pass);
  p.end();
}

void begin(HeadState &h, CheckSummary &sum) {
  hs = &h;
  summary = &sum;
  Preferences p;
  p.begin("net", true);
  String ssid = p.getString("ssid", ""), pass = p.getString("pass", "");
  p.end();
  bool joined = false;
  if (ssid.length()) {
    WiFi.mode(WIFI_STA);
    WiFi.setHostname("cyanohead");
    WiFi.setAutoReconnect(true);
    WiFi.onEvent([](WiFiEvent_t, WiFiEventInfo_t) { ws.drops++; }, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
    wifiwhy::watch();
    con.printf("Wi-Fi: joining \"%s\"\n", ssid.c_str());
    WiFi.begin(ssid.c_str(), pass.c_str());
    for (int i = 0; i < 40 && WiFi.status() != WL_CONNECTED; i++) { delay(250); wifiwhy::follow(con); }
    joined = WiFi.status() == WL_CONNECTED;
    ws.drops = 0;                      // don't count disconnects from the joining attempts
    if (joined) { sampleWifi(); wifiwhy::follow(con); }
    else wifiwhy::explain(con, ssid.c_str(), pass.c_str());
  }
  if (!joined) {
    WiFi.mode(WIFI_AP);
    WiFi.softAP("CyanoHead", "cyanotype");
    con.println("Wi-Fi: access point \"CyanoHead\", password \"cyanotype\"");
  }
  MDNS.begin("cyanohead");
  server.on("/", handleRoot);
  server.on("/status", handleStatus);
  server.on("/log", handleLog);
  server.on("/cmd", HTTP_POST, handleCmd);
  server.on("/txlog", handleTxLog);
  server.on("/abort", HTTP_POST, handleAbort);
  server.begin();
  started = true;
  con.printf("Web console: http://%s  (or http://cyanohead.local)\n", address().c_str());
}

void poll() {
  if (!started || inPoll) return;
  if (millis() - lastSample >= 2000) { lastSample = millis(); sampleWifi();
    if (!busy && (WiFi.getMode() & WIFI_MODE_STA)) { inPoll = true; wifiwhy::follow(con); inPoll = false; }
  }
  if (busy && millis() - lastPoll < 20) return;   // during commands, at most every 20 ms
  lastPoll = millis();
  inPoll = true;
  server.handleClient();
  inPoll = false;
}

bool nextCommand(String &cmd) {
  if (!qCount) return false;
  cmd = queue[qHead];
  qHead = (qHead + 1) % QN;
  qCount--;
  return true;
}

void setBusy(bool b, const String &cmd) {
  busy = b;
  busyCmd = b ? cmd : "";
}

void wifiReport(Print &out, uint32_t seconds) {
  if (!((WiFi.getMode() & WIFI_MODE_STA) && WiFi.status() == WL_CONNECTED)) {
    out.println("Wi-Fi: running the CyanoHead access point, so there is no router signal to measure.");
    out.println("  Join your network with  W <ssid> <password>  and reset, then run N again.");
  } else {
    out.printf("Wi-Fi signal to \"%s\" (channel %d), %lu s, sampled twice a second:\n", WiFi.SSID().c_str(), WiFi.channel(),
               (unsigned long)seconds);
    int mn = 0, mx = -127, cnt = 0;
    long sum = 0;
    for (uint32_t i = 0; i < seconds * 2; i++) {
      int r = WiFi.RSSI();
      if (r != 0) { if (!cnt || r < mn) mn = r; if (r > mx) mx = r; sum += r; cnt++; }
      if (i % 2 == 1) out.printf("  %2lu s  %d dBm\n", (unsigned long)(i / 2 + 1), r);
      delay(500);
    }
    if (cnt) {
      float avg = (float)sum / cnt;
      out.printf("  min %d / avg %.1f / max %d dBm -> %s; swing %d dB%s\n", mn, avg, mx, rssiQuality((int)lroundf(avg)), mx - mn,
                 mx - mn > 10 ? "  (unsteady: something moving, or the antenna near metal or a cable)" : "");
    }
    out.printf("  since boot: min %d / max %d dBm, %lu disconnect%s\n", ws.minR, ws.maxR, (unsigned long)ws.drops,
               ws.drops == 1 ? "" : "s");
  }
  out.println("Nearby 2.4 GHz networks (channel congestion):");
  int n = WiFi.scanNetworks(false, true);
  if (n <= 0) { out.println("  none found"); return; }
  int perCh[15] = {0};
  for (int i = 0; i < n; i++) {
    int ch = WiFi.channel(i);
    if (ch >= 1 && ch <= 14) perCh[ch]++;
    out.printf("  ch %2d  %4d dBm  %s\n", ch, WiFi.RSSI(i), WiFi.SSID(i).length() ? WiFi.SSID(i).c_str() : "(hidden)");
  }
  out.print("  networks per channel:");
  for (int ch = 1; ch <= 13; ch++) if (perCh[ch]) out.printf("  %d:%d", ch, perCh[ch]);
  out.println();
  WiFi.scanDelete();
}

}  // namespace web
