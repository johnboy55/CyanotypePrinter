// WebConsole.h - browser status page + command console for the head board.
// Every line the firmware prints goes through `con` (a LogTee): it reaches USB serial as before and is kept in a
// ring buffer that the page polls. Commands typed on the page are queued and run by loop() exactly like serial ones.
// Wi-Fi: joins the network saved with  W <ssid> <password>  (stored in flash); otherwise starts its own access point
// "CyanoHead" (password "cyanotype") at http://192.168.4.1. Also answers at http://cyanohead.local.
#pragma once
#include <Arduino.h>
#include "Status.h"

class LogTee : public Print {
public:
  size_t write(uint8_t c) override;
  size_t write(const uint8_t *buf, size_t n) override;
  uint32_t total() const { return total_; }
  String since(uint32_t from, uint32_t &next) const;   // text written after byte `from`
private:
  static const size_t N = 16384;
  char buf_[N];
  uint32_t total_ = 0;
};

extern LogTee con;

struct CheckSummary { int pass = 0, warn = 0, fail = 0, skip = 0; String worst = "-"; String when = "never"; };

namespace web {
void begin(HeadState &h, CheckSummary &sum);
void poll();                         // serve the page; safe to call while a command runs
bool nextCommand(String &cmd);       // a command queued from the page, if any
void setBusy(bool b, const String &cmd = "");
void saveWifi(const String &ssid, const String &pass);   // empty ssid = forget, use access point
String address();
// Wi-Fi signal: sampled every 2 s while joined to a network; history covers the last 5 minutes.
struct WifiStats { bool sta = false; int rssi = 0, minR = 0, maxR = -127; long sum = 0; uint32_t n = 0, drops = 0; };
const WifiStats &wifiStats();
const char *rssiQuality(int rssi);
void wifiReport(Print &out, uint32_t seconds);   // N command: timed min/avg/max + nearby 2.4 GHz networks
}
