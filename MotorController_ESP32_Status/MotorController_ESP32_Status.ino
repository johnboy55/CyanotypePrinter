/* ============================================================
 * UV Printhead - Status Page (ESP8266/ESP32, station mode)
 * Firmware variant: V1.0 Standard -- see /VERSIONS.md at repo root.
 * - Joins an existing Wi-Fi network (does NOT host its own AP)
 * - Hosts a read-only status page: Idle/Printing, row progress,
 *   and the printhead LED temperature
 * - Listens to the same Mega->ESP wire protocol already used by
 *   the pixel-art sketch (STATE:/PROGRESS:), plus a new TEMP: line
 * - Accepts a new exposure LUT over Wi-Fi (POST /lut, or the upload
 *   box on the status page) and hands it to the Mega, which saves it to
 *   /calibrations on the SD card and loads it -- see sendLutToMega()
 * - Accepts print images too (POST /bmp, multipart), streamed through to
 *   the Mega, which saves them to /prints -- see handleBmpUploadData()
 * - Sibling of MotorController_ESP32/ (the OS-1.0 OpenSauce variant's
 *   pixel-art design tool), kept in its own directory so that project
 *   is untouched and can be reflashed later -- only one of the two
 *   runs on the board at a time.
 * ============================================================ */

#define FW_VARIANT "V1.0-Standard"

#if defined(ARDUINO_ARCH_ESP8266)
#include <ESP8266WiFi.h>
#include <ESP8266WebServer.h>
#else
#include <WiFi.h>
#include <WebServer.h>
#endif
#include <ArduinoJson.h>

// --- Network Settings ---
// This sketch joins your existing Wi-Fi network (station mode), unlike the pixel-art
// sketch which hosts its own AP. Credentials live in secrets.h, which is git-ignored --
// copy secrets.h.example to secrets.h and fill it in before flashing.
#include "secrets.h"
const char* ssid = WIFI_SSID;
const char* password = WIFI_PASSWORD;

// --- Serial Connection to Mega ---
// Same physical UART link as the pixel-art sketch: on the Mega+WiFi board,
// the integrated ESP8266 talks to the ATmega2560 through the Mega's Serial3
// interface (pins 14 RX3 and 15 TX3). Use the ESP8266's main UART for this.
#if defined(ARDUINO_ARCH_ESP8266)
#define MEGA_SERIAL Serial
#else
#define MEGA_SERIAL Serial2
#endif
#define MEGA_BAUD 115200

#if defined(ARDUINO_ARCH_ESP8266)
ESP8266WebServer server(80);
#else
WebServer server(80);
#endif

// --- Mega link state ---
// Simplified compared to the pixel-art sketch's PrinterState: this page has
// no attendant-gated "online" concept (it never accepts a print submission),
// so STATE:ONLINE and STATE:OFFLINE both just mean "not printing".
enum PrinterState { PS_IDLE, PS_PRINTING };
PrinterState printerState = PS_IDLE;
int printProgressRow = 0;
int printProgressTotal = 0;
int ledTempC = -1;              // -1 = no reading yet
unsigned long lastTempMs = 0;   // millis() a TEMP: line last arrived, 0 = never
String megaInBuf = "";
const size_t MEGA_LINE_MAX = 64;   // longest protocol line from the Mega is ~30 chars
bool wifiWasConnected = false;
unsigned long lastWifiReport = 0;
const unsigned long WIFI_REPORT_MS = 10000;
bool wifiScanned = false;  // network scan done for the current outage (see reportWifiFailure)

// Reply to the LUT-upload handshake (LUTACK / LUTOK:<file> / LUTERR:<why>), captured by
// handleMegaLine() while sendLutToMega() is waiting on it.
String lutReply = "";
bool lutReplyReady = false;

const char* stateName(PrinterState s) {
  return (s == PS_PRINTING) ? "PRINTING" : "IDLE";
}

// Answer to the Mega's "IP?" poll. The Mega asks; we never push it unprompted.
void sendIpToMega() {
  MEGA_SERIAL.print("IP:");
  if (WiFi.status() == WL_CONNECTED) MEGA_SERIAL.println(WiFi.localIP());
  else MEGA_SERIAL.println("connecting");
}

void handleMegaLine(String line) {
  line.trim();
  if (line == "IP?") {
    sendIpToMega();
  } else if (line == "STATE:ONLINE" || line == "STATE:OFFLINE") {
    printerState = PS_IDLE;
  } else if (line == "STATE:PRINTING") {
    printerState = PS_PRINTING;
  } else if (line.startsWith("PROGRESS:")) {
    int comma = line.indexOf(',');
    if (comma > 0) {
      printProgressRow = line.substring(9, comma).toInt();
      printProgressTotal = line.substring(comma + 1).toInt();
    }
  } else if (line.startsWith("TEMP:")) {
    ledTempC = line.substring(5).toInt();
    lastTempMs = millis();
  } else if (line == "LUTACK" || line.startsWith("LUTOK:") || line.startsWith("LUTERR:") ||
             line == "BMPACK" || line.startsWith("BMPOK:") || line.startsWith("BMPERR:")) {
    // Replies to the LUT and BMP upload handshakes, both waited on by lutStep().
    lutReply = line;
    lutReplyReady = true;
  }
}

// Reads whatever the Mega has sent and dispatches complete lines. Called from loop() and
// from inside the LUT handshake, so status lines arriving mid-handshake still land.
void pumpMegaSerial() {
  while (MEGA_SERIAL.available()) {
    char c = MEGA_SERIAL.read();
    if (c == '\n') {
      handleMegaLine(megaInBuf);
      megaInBuf = "";
    } else if (megaInBuf.length() < MEGA_LINE_MAX) {
      megaInBuf += c;
    }  // else: overlong line (noise) -- drop bytes rather than grow without bound
  }
}

// Sends one handshake line and waits for the Mega's reply. The Mega only services LUT
// lines from its main menu / ESP32 screen, so a timeout here means it's printing or
// sitting in a submenu.
bool lutStep(const String &out, String &reply, unsigned long timeoutMs = 3000) {
  lutReplyReady = false;
  MEGA_SERIAL.println(out);
  unsigned long start = millis();
  while (millis() - start < timeoutMs) {
    pumpMegaSerial();
    if (lutReplyReady) { reply = lutReply; return true; }
    delay(2);
  }
  return false;
}

// Pushes the 16 (already validated) values to the Mega in 4 acked blocks -- see
// handleEspLutLine() in MotorController_Mega/uv_sd.cpp for the other side. Returns ""
// on success with savedFile set, else a human-readable error.
String sendLutToMega(const String &name, const float vals[16], String &savedFile) {
  String reply;
  if (!lutStep("LUTB:" + name, reply)) {
    return "printer didn't answer -- leave it on the main menu (not printing) and try again";
  }
  if (reply != "LUTACK") return "printer refused: " + reply.substring(7);
  for (int base = 0; base < 16; base += 4) {
    String line = "LUTD:" + String(base);
    for (int i = 0; i < 4; i++) line += "," + String(vals[base + i], 2);
    if (!lutStep(line, reply)) return "printer stopped answering mid-transfer";
    if (reply != "LUTACK") return "printer refused: " + reply.substring(7);
  }
  if (!lutStep("LUTE", reply)) return "printer didn't confirm the save";
  if (!reply.startsWith("LUTOK:")) return "printer refused: " + reply.substring(7);
  savedFile = reply.substring(6);
  return "";
}

// ============================================================
// --- BMP upload: browser -> ESP (multipart, streamed) -> Mega -> SD /prints ---
// ============================================================
// The file is never held whole in RAM: the header is buffered just long enough to
// validate it, then everything is forwarded to the Mega 48 bytes per acked line (see
// handleEspBmpLine() in MotorController_Mega/uv_sd.cpp for the protocol).

const int BMP_MAX_WIDTH = 150;            // MAX_IMG_WIDTH on the Mega
const uint32_t BMP_MAX_BYTES = 512UL * 1024;
const uint8_t BMP_CHUNK = 48;             // ~110-char BMPD lines; the Mega reads them as they arrive (its RX buffer is only 64 bytes)

struct BmpUpload {
  String name;
  String error;          // set on the first failure; later data is ignored
  int httpCode = 200;
  bool megaOpen = false; // BMPB accepted, Mega is in its receive loop
  uint8_t hdr[1200];     // file + info header + up to 256 palette entries
  size_t hdrLen = 0, hdrNeed = 54;
  bool hdrDone = false;
  uint8_t chunk[BMP_CHUNK];
  uint8_t chunkLen = 0;
  long seq = 0;
  uint32_t total = 0;
  String savedFile;
} bmp;

static uint32_t le32(const uint8_t *p) { return p[0] | (p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24); }
static uint16_t le16(const uint8_t *p) { return p[0] | (p[1] << 8); }

static void bmpFail(int code, const String &msg) {
  if (bmp.error.length()) return;
  bmp.error = msg;
  bmp.httpCode = code;
  if (bmp.megaOpen) { MEGA_SERIAL.println("BMPX"); bmp.megaOpen = false; }
}

static String megaRefusal(const String &reply) {
  int colon = reply.indexOf(':');
  return "printer refused: " + (colon >= 0 ? reply.substring(colon + 1) : reply);
}

static void bmpSendChunk() {
  if (bmp.chunkLen == 0 || bmp.error.length()) return;
  static const char HEX_DIGITS[] = "0123456789ABCDEF";
  String line = "BMPD:" + String(bmp.seq) + ",";
  line.reserve(120);
  uint16_t sum = 0;
  for (uint8_t i = 0; i < bmp.chunkLen; i++) {
    line += HEX_DIGITS[bmp.chunk[i] >> 4];
    line += HEX_DIGITS[bmp.chunk[i] & 0x0F];
    sum += bmp.chunk[i];
  }
  line += "," + String(sum, HEX);
  String reply;
  // One resend on timeout: the Mega re-acks a repeated seq without writing it twice.
  if (!lutStep(line, reply, 2000) && !lutStep(line, reply, 2000)) {
    bmpFail(503, "printer stopped answering mid-transfer");
    return;
  }
  if (reply != "BMPACK") { bmp.megaOpen = false; bmpFail(502, megaRefusal(reply)); return; }
  bmp.seq++;
  bmp.chunkLen = 0;
}

static void bmpPush(const uint8_t *data, size_t n) {
  for (size_t i = 0; i < n && !bmp.error.length(); i++) {
    bmp.chunk[bmp.chunkLen++] = data[i];
    if (bmp.chunkLen == BMP_CHUNK) bmpSendChunk();
  }
}

// Checks the buffered header. Returns "" if the printer can print this file. Also sets
// bmp.hdrNeed to how much of the header (incl. palette) must be buffered to finish.
static String bmpCheckHeader(bool final) {
  const uint8_t *h = bmp.hdr;
  if (h[0] != 'B' || h[1] != 'M') return "not a BMP file";
  uint32_t infoSize = le32(h + 14);
  int32_t width = (int32_t)le32(h + 18), height = (int32_t)le32(h + 22);
  uint16_t bpp = le16(h + 28);
  uint32_t comp = le32(h + 30), clrUsed = le32(h + 46);
  if (infoSize < 40 || infoSize > 124) return "unsupported BMP header";
  if (comp != 0) return "BMP must be uncompressed";
  if (bpp != 8 && bpp != 24) return "BMP must be 8-bit grayscale or 24-bit color (this one is " + String(bpp) + "-bit)";
  if (width < 1 || width > BMP_MAX_WIDTH) return "image is " + String(width) + " px wide; the printer's max is " + String(BMP_MAX_WIDTH);
  if (height == 0 || height > 4000 || height < -4000) return "bad image height";
  if (bpp == 8) {
    uint32_t entries = clrUsed ? clrUsed : 256;
    if (entries > 256) return "bad palette";
    bmp.hdrNeed = 14 + infoSize + 4 * entries;
    if (!final) return "";
    // The printer reads 8-bit pixel values as gray levels directly, ignoring the palette,
    // so only an identity grayscale palette (index i = gray i) prints as it looks.
    const uint8_t *pal = h + 14 + infoSize;
    for (uint32_t i = 0; i < entries; i++) {
      if (pal[4 * i] != i || pal[4 * i + 1] != i || pal[4 * i + 2] != i)
        return "8-bit BMP must use a plain grayscale palette -- save it as grayscale or as 24-bit";
    }
  } else {
    bmp.hdrNeed = 14 + infoSize;
  }
  return "";
}

static void bmpHeaderBytes(const uint8_t *data, size_t n) {
  size_t i = 0;
  while (i < n && !bmp.hdrDone && !bmp.error.length()) {
    size_t take = min(n - i, bmp.hdrNeed - bmp.hdrLen);
    memcpy(bmp.hdr + bmp.hdrLen, data + i, take);
    bmp.hdrLen += take;
    i += take;
    if (bmp.hdrLen < bmp.hdrNeed) break;
    // Enough for the fixed part: this may grow hdrNeed to cover the palette.
    String err = bmpCheckHeader(false);
    if (err.length()) { bmpFail(400, err); return; }
    if (bmp.hdrLen < bmp.hdrNeed) continue;
    err = bmpCheckHeader(true);
    if (err.length()) { bmpFail(400, err); return; }
    bmp.hdrDone = true;
    String reply;
    if (!lutStep("BMPB:" + bmp.name, reply)) {
      bmpFail(503, "printer didn't answer -- leave it on the main menu (not printing) and try again");
      return;
    }
    if (reply != "BMPACK") { bmpFail(502, megaRefusal(reply)); return; }
    bmp.megaOpen = true;
    bmpPush(bmp.hdr, bmp.hdrLen);
  }
  if (i < n && bmp.hdrDone) bmpPush(data + i, n - i);
}

static String sanitizeName(String s, unsigned maxLen) {
  int dot = s.lastIndexOf('.');
  if (dot > 0) s = s.substring(0, dot);
  String out;
  for (unsigned i = 0; i < s.length() && out.length() < maxLen; i++) {
    char c = s[i];
    out += (isalnum((unsigned char)c) || c == '_' || c == '-') ? c : '_';
  }
  return out;
}

// Upload callback: called with each piece of the multipart file as it arrives.
void handleBmpUploadData() {
  HTTPUpload &up = server.upload();
  if (up.status == UPLOAD_FILE_START) {
    bmp.name = ""; bmp.error = ""; bmp.httpCode = 200; bmp.megaOpen = false;
    bmp.hdrLen = 0; bmp.hdrNeed = 54; bmp.hdrDone = false; bmp.chunkLen = 0;
    bmp.seq = 0; bmp.total = 0; bmp.savedFile = "";
    String name = server.hasArg("name") && server.arg("name").length() ? server.arg("name") : up.filename;
    bmp.name = sanitizeName(name, 24);
    if (!bmp.name.length()) bmpFail(400, "name must use letters, numbers, _ or -");
    else if (printerState == PS_PRINTING) bmpFail(409, "printer is busy printing -- try again when it's idle");
  } else if (up.status == UPLOAD_FILE_WRITE) {
    if (bmp.error.length()) return;
    bmp.total += up.currentSize;
    if (bmp.total > BMP_MAX_BYTES) { bmpFail(413, "file is larger than 512 KB"); return; }
    bmpHeaderBytes(up.buf, up.currentSize);
  } else if (up.status == UPLOAD_FILE_END) {
    if (bmp.error.length()) return;
    if (!bmp.hdrDone) { bmpFail(400, "file is too short to be a BMP"); return; }
    bmpSendChunk();
    if (bmp.error.length()) return;
    String reply;
    if (!lutStep("BMPE:" + String(bmp.total), reply, 5000)) { bmpFail(503, "printer didn't confirm the save"); return; }
    bmp.megaOpen = false;
    if (!reply.startsWith("BMPOK:")) { bmpFail(502, megaRefusal(reply)); return; }
    bmp.savedFile = reply.substring(6);
  } else if (up.status == UPLOAD_FILE_ABORTED) {
    bmpFail(400, "upload was interrupted");
  }
}

// ============================================================
// --- FRONTEND (Injected as a Raw String Literal) ---
// ============================================================

const char index_html[] PROGMEM = R"rawliteral(
<!DOCTYPE html>
<html lang="en">
<head>
    <meta charset="UTF-8">
    <meta name="viewport" content="width=device-width, initial-scale=1.0, maximum-scale=1.0, user-scalable=no">
    <title>Cyanotype Printer - Status</title>
    <style>
        body { font-family: sans-serif; text-align: center; background: #222; color: #fff; margin: 0; padding: 20px; }
        h1 { margin-bottom: 5px; }
        .subtitle { color: #aaa; margin-bottom: 24px; font-size: 14px; }

        #status-bar { max-width: 420px; margin: 0 auto 16px auto; padding: 14px 18px; border-radius: 8px; font-size: 20px; font-weight: bold; }
        #status-bar.state-idle     { background: #1e3a1e; color: #7CFC7C; }
        #status-bar.state-printing { background: #24284d; color: #9db4ff; }
        #status-bar.state-unknown  { background: #442222; color: #ff8888; }

        #progress-track { display: none; margin: 10px auto 0 auto; max-width: 420px; height: 10px; background: #111; border-radius: 5px; overflow: hidden; }
        #progress-fill { height: 100%; width: 0%; background: #4d79ff; transition: width 0.3s ease; }
        #progress-label { margin-top: 6px; font-size: 14px; color: #aaa; }

        #temp-card { max-width: 420px; margin: 24px auto 0 auto; padding: 16px; border-radius: 8px; background: #2a2a2a; }
        #temp-value { font-size: 42px; font-weight: bold; }
        #temp-value.hot { color: #ff8888; }
        #temp-value.normal { color: #7CFC7C; }
        #temp-value.unknown { color: #888; font-size: 24px; }
        #temp-label { color: #aaa; font-size: 14px; margin-top: 4px; }

        .card { max-width: 420px; margin: 24px auto 0 auto; padding: 16px; border-radius: 8px; background: #2a2a2a; text-align: left; }
        .card h2 { font-size: 16px; margin: 0 0 10px 0; }
        .card input[type=text] { width: 100%; box-sizing: border-box; padding: 8px; font-size: 16px; margin: 8px 0; background: #111; color: #fff; border: 1px solid #444; border-radius: 6px; }
        .card button { padding: 10px 14px; font-size: 15px; border-radius: 6px; border: none; background: #4d79ff; color: #fff; }
        .card .hint { color: #999; font-size: 13px; margin-top: 6px; }
        #lut-msg, #bmp-msg { margin-top: 10px; font-size: 14px; }
        .ok { color: #7CFC7C; } .err { color: #ff8888; }
    </style>
</head>
<body>
    <h1>Cyanotype Printer</h1>
    <div class="subtitle">Live Status</div>

    <div id="status-bar" class="state-unknown">Checking printer...</div>
    <div id="progress-track"><div id="progress-fill"></div></div>
    <div id="progress-label"></div>

    <div id="temp-card">
        <div id="temp-value" class="unknown">--</div>
        <div id="temp-label">Printhead LED Temp</div>
    </div>

    <div id="lut-card" class="card">
        <h2>Load a LUT</h2>
        <input type="file" id="lut-file" accept=".txt,text/plain">
        <input type="text" id="lut-name" maxlength="19" placeholder="name (letters, numbers, _ -)">
        <button id="lut-send">Send to printer</button>
        <div id="lut-msg"></div>
    </div>

    <div id="bmp-card" class="card">
        <h2>Add a print image</h2>
        <input type="file" id="bmp-file" accept=".bmp,image/bmp">
        <input type="text" id="bmp-name" maxlength="24" placeholder="name (letters, numbers, _ -)">
        <button id="bmp-send">Send to printer</button>
        <div class="hint">8-bit grayscale or 24-bit BMP, up to 150 px wide. Saved to /prints; start it from the printer's Print menu. Leave the printer on its main menu while sending.</div>
        <div id="bmp-msg"></div>
    </div>

    <script>
        const statusBar = document.getElementById('status-bar');
        const progressTrack = document.getElementById('progress-track');
        const progressFill = document.getElementById('progress-fill');
        const progressLabel = document.getElementById('progress-label');
        const tempValue = document.getElementById('temp-value');

        // Temp readings older than this are treated as stale (Mega reset, link
        // dropped, etc.) rather than trusted at face value.
        const TEMP_STALE_MS = 10000;

        function pollStatus() {
            fetch('/status')
                .then(r => r.json())
                .then(data => {
                    statusBar.className = 'state-' + data.state.toLowerCase();
                    if (data.state === 'PRINTING') {
                        statusBar.textContent = 'Printing';
                        const pct = data.total > 0 ? Math.round((data.row / data.total) * 100) : 0;
                        progressTrack.style.display = 'block';
                        progressFill.style.width = pct + '%';
                        progressLabel.textContent = `Row ${data.row} of ${data.total} (${pct}%)`;
                    } else {
                        statusBar.textContent = 'Idle';
                        progressTrack.style.display = 'none';
                        progressLabel.textContent = '';
                    }

                    if (data.temp === null || data.tempAgeMs > TEMP_STALE_MS) {
                        tempValue.textContent = '--';
                        tempValue.className = 'unknown';
                    } else {
                        tempValue.textContent = data.temp + '°C';
                        tempValue.className = data.temp >= 100 ? 'hot' : 'normal';
                    }
                })
                .catch(() => {
                    statusBar.className = 'state-unknown';
                    statusBar.textContent = 'Cannot reach printer';
                    progressTrack.style.display = 'none';
                    progressLabel.textContent = '';
                    tempValue.textContent = '--';
                    tempValue.className = 'unknown';
                });
        }

        pollStatus();
        setInterval(pollStatus, 1500);

        const lutFile = document.getElementById('lut-file');
        const lutName = document.getElementById('lut-name');
        const lutMsg = document.getElementById('lut-msg');
        lutFile.onchange = () => {
            const f = lutFile.files[0];
            if (f && !lutName.value) lutName.value = f.name.replace(/\.txt$/i, '').replace(/[^A-Za-z0-9_-]+/g, '_').slice(0, 19);
        };
        document.getElementById('lut-send').onclick = async () => {
            const f = lutFile.files[0];
            if (!f) { lutMsg.className = 'err'; lutMsg.textContent = 'Choose a LUT .txt file first.'; return; }
            lutMsg.className = ''; lutMsg.textContent = 'Sending...';
            try {
                const r = await fetch('/lut?name=' + encodeURIComponent(lutName.value), { method: 'POST', headers: { 'Content-Type': 'text/plain' }, body: await f.text() });
                const d = await r.json();
                lutMsg.className = d.ok ? 'ok' : 'err';
                lutMsg.textContent = d.ok ? ('Saved and loaded ' + d.file) : d.error;
            } catch (e) { lutMsg.className = 'err'; lutMsg.textContent = 'Request failed: ' + e; }
        };

        const bmpFile = document.getElementById('bmp-file');
        const bmpName = document.getElementById('bmp-name');
        const bmpMsg = document.getElementById('bmp-msg');
        bmpFile.onchange = () => {
            const f = bmpFile.files[0];
            if (f && !bmpName.value) bmpName.value = f.name.replace(/\.bmp$/i, '').replace(/[^A-Za-z0-9_-]+/g, '_').slice(0, 24);
        };
        document.getElementById('bmp-send').onclick = async () => {
            const f = bmpFile.files[0];
            if (!f) { bmpMsg.className = 'err'; bmpMsg.textContent = 'Choose a .bmp file first.'; return; }
            bmpMsg.className = ''; bmpMsg.textContent = 'Sending ' + Math.round(f.size / 1024) + ' KB (about ' + Math.max(1, Math.round(f.size / 3500)) + ' s)...';
            const form = new FormData();
            form.append('file', f, f.name);
            try {
                const r = await fetch('/bmp?name=' + encodeURIComponent(bmpName.value), { method: 'POST', body: form });
                const d = await r.json();
                bmpMsg.className = d.ok ? 'ok' : 'err';
                bmpMsg.textContent = d.ok ? ('Saved /prints/' + d.file + ' -- pick it from Print on the printer') : d.error;
            } catch (e) { bmpMsg.className = 'err'; bmpMsg.textContent = 'Request failed: ' + e; }
        };
    </script>
</body>
</html>
)rawliteral";

// ============================================================
// --- Web Server Endpoints ---
// ============================================================

void handleRoot() {
  server.send(200, "text/html", index_html);
}

void handleStatus() {
  StaticJsonDocument<192> doc;
  doc["variant"] = FW_VARIANT;
  doc["state"] = stateName(printerState);
  if (printerState == PS_PRINTING) {
    doc["row"] = printProgressRow;
    doc["total"] = printProgressTotal;
  }
  if (lastTempMs == 0) {
    doc["temp"] = nullptr;
    doc["tempAgeMs"] = -1;
  } else {
    doc["temp"] = ledTempC;
    doc["tempAgeMs"] = millis() - lastTempMs;
  }
  String out;
  serializeJson(doc, out);
  server.send(200, "application/json", out);
}

void sendJsonError(int code, const String &msg) {
  StaticJsonDocument<192> doc;
  doc["ok"] = false;
  doc["error"] = msg;
  String out;
  serializeJson(doc, out);
  server.send(code, "application/json", out);
}

// POST /lut?name=<name>   body: the LUT file text (16 comma-separated seconds)
// No authentication -- this sketch is LAN-only by design.
void handleLutUpload() {
  String name = server.arg("name");
  name.trim();
  if (name.length() == 0 || name.length() > 19) { sendJsonError(400, "name must be 1-19 characters"); return; }
  for (unsigned i = 0; i < name.length(); i++) {
    char c = name[i];
    if (!isalnum((unsigned char)c) && c != '_' && c != '-') { sendJsonError(400, "name may only use letters, numbers, _ and -"); return; }
  }
  if (printerState == PS_PRINTING) { sendJsonError(409, "printer is busy printing -- try again when it's idle"); return; }

  // Same rules as the calibration tool's lut_format.py, checked here too so a bad file
  // gets a clear error in the browser instead of a terse refusal from the Mega.
  String body = server.arg("plain");
  float vals[16];
  int n = 0, start = 0;
  while (n < 17) {
    int comma = body.indexOf(',', start);
    String tok = (comma < 0) ? body.substring(start) : body.substring(start, comma);
    tok.trim();
    if (tok.length() == 0) break;
    char *end;
    float v = strtof(tok.c_str(), &end);
    if (*end != '\0') { sendJsonError(400, "LUT has a non-numeric value: " + tok); return; }
    if (n < 16) vals[n] = v;
    n++;
    if (comma < 0) break;
    start = comma + 1;
  }
  if (n != 16) { sendJsonError(400, "LUT must have exactly 16 comma-separated values, found " + String(n)); return; }
  if (fabs(vals[0]) > 0.005f) { sendJsonError(400, "LUT entry 0 must be 0"); return; }
  for (int i = 1; i < 16; i++) {
    if (vals[i] < vals[i - 1]) { sendJsonError(400, "LUT values must not decrease"); return; }
  }
  if (vals[15] <= 0.0f || vals[15] > 600.0f) { sendJsonError(400, "LUT max must be between 0 and 600 s"); return; }

  String savedFile;
  String err = sendLutToMega(name, vals, savedFile);
  if (err.length()) { sendJsonError(503, err); return; }

  StaticJsonDocument<128> doc;
  doc["ok"] = true;
  doc["file"] = savedFile;
  String out;
  serializeJson(doc, out);
  server.send(200, "application/json", out);
}

// POST /bmp?name=<name>   multipart form, field "file": the .bmp
// Runs after handleBmpUploadData() has streamed the whole file through.
void handleBmpUploadDone() {
  if (bmp.error.length()) { sendJsonError(bmp.httpCode, bmp.error); return; }
  if (!bmp.savedFile.length()) { sendJsonError(400, "no file received (send it as multipart field \"file\")"); return; }
  StaticJsonDocument<128> doc;
  doc["ok"] = true;
  doc["file"] = bmp.savedFile;
  doc["bytes"] = bmp.total;
  String out;
  serializeJson(doc, out);
  server.send(200, "application/json", out);
}

// ============================================================
// --- Setup & Loop ---
// ============================================================

// Explains a stalled connect on the debug serial: the status code in words, and
// whether the configured SSID is visible at all (channel, signal, security).
static void reportWifiFailure() {
  wl_status_t s = WiFi.status();
  // Debug output shares the UART with the Mega, so every line starts with '#',
  // which the Mega ignores.
  Serial.print("# Wi-Fi not connected, status ");
  Serial.print((int)s);
  switch (s) {
    case WL_NO_SSID_AVAIL:  Serial.println(" (SSID not found)"); break;
    case WL_CONNECT_FAILED: Serial.println(" (connect failed)"); break;
#ifdef ESP8266
    case WL_WRONG_PASSWORD: Serial.println(" (wrong password)"); break;
#endif
    case WL_IDLE_STATUS:    Serial.println(" (idle)"); break;
    case WL_DISCONNECTED:   Serial.println(" (disconnected / still trying)"); break;
    default:                Serial.println(); break;
  }
  // A scan aborts the connect attempt in progress (the router then logs reason 8,
  // "leaving"), and a slow router/DHCP can need longer than one report interval.
  // So scan only once per outage, and only restart the attempt when it has
  // actually failed -- otherwise leave the SDK's own retrying alone.
  bool failed = (s == WL_NO_SSID_AVAIL || s == WL_CONNECT_FAILED
#ifdef ESP8266
                 || s == WL_WRONG_PASSWORD
#endif
                 );
  // After some failures (e.g. reason 202, auth failed) the SDK stops retrying but
  // status stays 7, so also restart -- without a scan -- every 3rd report (~30 s).
  static uint8_t quietReports = 0;
  // Never scan while an attempt may still be in progress: the scan aborts it
  // (reason 8), and the immediate re-login was then refused (reason 202).
  if (!failed || wifiScanned) {
    if (++quietReports >= 3) {
      quietReports = 0;
      Serial.println("# Restarting the connect attempt");
      WiFi.disconnect();
      WiFi.begin(ssid, password);
    }
    return;
  }
  quietReports = 0;
  wifiScanned = true;
  int n = WiFi.scanNetworks();
  Serial.print("# Networks visible: "); Serial.println(n);
  bool found = false;
  for (int i = 0; i < n; i++) {
    bool match = (WiFi.SSID(i) == ssid);
    found |= match;
    Serial.print(match ? "# * " : "#   ");
    Serial.print(WiFi.SSID(i));
    Serial.print("  ch "); Serial.print(WiFi.channel(i));
    Serial.print("  "); Serial.print(WiFi.RSSI(i)); Serial.print(" dBm");
#ifdef ESP8266
    Serial.print("  enc "); Serial.println(WiFi.encryptionType(i));  // 2=WPA 4=WPA2 7=open 8=auto
#else
    Serial.println();
#endif
  }
  if (!found) { Serial.print("# '"); Serial.print(ssid); Serial.println("' is not among them (2.4 GHz only, case-sensitive)."); }
  WiFi.scanDelete();
  WiFi.begin(ssid, password);  // scanning drops the attempt; start again
}

void setup() {
  Serial.begin(115200);         // Debug to PC
  MEGA_SERIAL.begin(MEGA_BAUD);  // UART to Mega

  Serial.println();
  Serial.print("# "); Serial.println(FW_VARIANT);
  Serial.print("# Connecting to Wi-Fi: ");
  Serial.println(ssid);
#ifdef ESP8266
  // The router's reason for refusing us -- far more specific than WiFi.status().
  // Common: 2 auth expired, 15 / 204 4-way handshake timeout (usually wrong password),
  // 201 no AP found, 202 auth failed, 203 association failed.
  static WiFiEventHandler onDisc = WiFi.onStationModeDisconnected(
      [](const WiFiEventStationModeDisconnected &e) {
        Serial.print("# Wi-Fi disconnect reason ");
        Serial.println((int)e.reason);
      });
#endif
  // Station only, and don't reuse credentials an older sketch saved to flash.
  WiFi.persistent(false);
  WiFi.mode(WIFI_STA);
#ifdef ESP8266
  // Keep the radio on. The default modem sleep naps between beacons, and on the
  // ZenWiFi mesh that missed beacons (disconnect reason 200) and the ESP flapped
  // on and off the network every ~30 s. Costs ~70 mA; it's powered from the printer.
  WiFi.setSleepMode(WIFI_NONE_SLEEP);
  // 802.11g only. The ZenWiFi (Wi-Fi 6) stopped answering the ESP's 11n join
  // attempts -- no disconnect reason at all -- while phones still joined fine.
  // 11g is plenty for a status page and BMP uploads.
  WiFi.setPhyMode(WIFI_PHY_MODE_11G);
#endif
  WiFi.setAutoReconnect(true);
  WiFi.disconnect();
  delay(100);
  WiFi.begin(ssid, password);
  // No blocking wait here: loop() logs the connection (or why it isn't happening), and
  // the Mega's "IP?" polls get "IP:connecting" meanwhile instead of silence.
  lastWifiReport = millis();

  server.on("/", HTTP_GET, handleRoot);
  server.on("/status", HTTP_GET, handleStatus);
  server.on("/lut", HTTP_POST, handleLutUpload);
  server.on("/bmp", HTTP_POST, handleBmpUploadDone, handleBmpUploadData);
  server.begin();
  Serial.println("# Web server started.");

  megaInBuf.reserve(MEGA_LINE_MAX);
}

void loop() {
  server.handleClient();

  // Parse status lines from the Mega (STATE:/PROGRESS:/TEMP:/LUT replies).
  pumpMegaSerial();

  // Connection bookkeeping, debug only: the Mega learns the IP by polling "IP?".
  bool up = (WiFi.status() == WL_CONNECTED);
  if (up && !wifiWasConnected) {
    Serial.print("# Connected. Open Browser to: http://");
    Serial.println(WiFi.localIP());
    Serial.print("# Joined AP "); Serial.print(WiFi.BSSIDstr());
    Serial.print("  ch "); Serial.print(WiFi.channel());
    Serial.print("  "); Serial.print(WiFi.RSSI()); Serial.println(" dBm");
    wifiScanned = false;
  } else if (!up && wifiWasConnected) {
    Serial.println("# Wi-Fi lost, reconnecting");
    lastWifiReport = millis();
  } else if (!up && millis() - lastWifiReport > WIFI_REPORT_MS) {
    reportWifiFailure();
    lastWifiReport = millis();
  }
  wifiWasConnected = up;
}
