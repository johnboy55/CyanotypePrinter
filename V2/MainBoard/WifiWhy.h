// WifiWhy.h - says in plain words why the Wi-Fi does not connect. Never shows the password.
// The same file is in MainBoard and PrintHead; V2/tests/run.sh checks that they match.
#pragma once
#include <stdint.h>
#include <ctype.h>
#include <string>

namespace wifiwhy {

const int LEFT = 8;                                         // we hung up ourselves: never the cause

// The numbers are wifi_err_reason_t of ESP-IDF.
inline const char *meaning(int reason) {
  switch (reason) {
    case 2: case 15: case 202: case 204: return "the password was not accepted (most often a wrong password, sometimes a weak signal)";
    case 4: return "the router dropped us for being idle";
    case 5: return "the router has too many devices";
    case 13: case 17: case 18: case 19: case 20: case 21: case 22: case 24: case 29: return "the router's security setting does not suit this board (try WPA2)";
    case 23: return "the network wants a user name as well, which this firmware cannot give";
    case 34: case 39: case 200: return "the signal was lost (distance, antenna or interference)";
    case 201: return "the network was not found (name, distance, or it is 5 GHz only)";
    case 203: return "the router refused the connection (MAC filter, or too many devices)";
    case 205: return "the connection failed (often a weak signal)";
    case 210: case 211: return "the network was found, but its security setting does not suit this board or the password is missing";
    case 212: return "the network was found, but it is too weak";
    default: return "see the number in Espressif's list of Wi-Fi reason codes";
  }
}

// Mistakes that show in the settings themselves.
inline std::string settingsProblem(const std::string &ssid, const std::string &pass) {
  if (ssid.empty()) return "no network name is set";
  if (ssid.size() > 32) return "the network name is longer than 32 characters";
  if (pass.size() && pass.size() < 8) return "the password is shorter than 8 characters, which WPA does not allow";
  if (pass.size() > 64) return "the password is longer than 64 characters";
  for (char c : pass) if (c < 32 || c > 126) return "the password has a character that is not plain ASCII";
  return "";
}

// Equal but for capitals, spaces and the like: "My Net" and "my-net".
inline bool lookAlike(const std::string &a, const std::string &b) {
  auto bare = [](const std::string &s) { std::string o; for (char c : s) if (isalnum((unsigned char)c)) o += (char)tolower((unsigned char)c); return o; };
  return a != b && bare(a).size() && bare(a) == bare(b);
}

inline const char *strength(int dBm) {
  return dBm >= -60 ? "strong" : dBm >= -70 ? "good" : dBm >= -80 ? "weak" : "too weak to rely on";
}

}  // namespace wifiwhy

#ifdef ARDUINO
#include <WiFi.h>

namespace wifiwhy {

// Filled in by the Wi-Fi task, printed by whoever calls follow() and explain().
inline volatile int lastReason = 0, lastRssi = 0;
inline volatile uint32_t failures = 0;
inline volatile bool radioJoined = false;

inline void watch() {                                       // call once, before WiFi.begin()
  WiFi.onEvent([](WiFiEvent_t, WiFiEventInfo_t) { radioJoined = true; }, ARDUINO_EVENT_WIFI_STA_CONNECTED);
  WiFi.onEvent([](WiFiEvent_t, WiFiEventInfo_t i) {
    radioJoined = false;
    if (i.wifi_sta_disconnected.reason == LEFT) return;
    lastRssi = i.wifi_sta_disconnected.rssi;
    lastReason = i.wifi_sta_disconnected.reason;
    failures = failures + 1;
  }, ARDUINO_EVENT_WIFI_STA_DISCONNECTED);
}

inline void printReason(Print &out, const char *what) {
  int r = lastReason, s = lastRssi;
  out.printf("Wi-Fi: %s: %s [reason %d %s", what, meaning(r), r, WiFi.STA.disconnectReasonName((wifi_err_reason_t)r));
  if (s < 0 && s > -127) out.printf(", signal %d dBm, %s", s, strength(s));
  out.println("]");
}

// Call now and then. Prints when the connection drops or comes back, and each new reason once rather than at every try.
inline void follow(Print &out) {
  static bool was = false;
  static int told = 0;
  static uint32_t seen = 0;
  bool now = WiFi.status() == WL_CONNECTED;
  uint32_t f = failures;
  int r = lastReason;
  if (f != seen && (was || r != told)) { seen = f; told = r; printReason(out, was ? "connection lost" : "attempt failed"); }
  if (now && !was) {
    told = 0;
    out.printf("Wi-Fi: connected to \"%s\", channel %d, signal %d dBm (%s), address %s\n", WiFi.SSID().c_str(), WiFi.channel(), WiFi.RSSI(),
               strength(WiFi.RSSI()), WiFi.localIP().toString().c_str());
  }
  was = now;
}

inline const char *security(int a) {
  switch (a) {
    case WIFI_AUTH_OPEN: return "open";
    case WIFI_AUTH_WEP: return "WEP";
    case WIFI_AUTH_WPA_PSK: return "WPA";
    case WIFI_AUTH_WPA2_PSK: return "WPA2";
    case WIFI_AUTH_WPA_WPA2_PSK: return "WPA/WPA2";
    case WIFI_AUTH_WPA3_PSK: return "WPA3";
    case WIFI_AUTH_WPA2_WPA3_PSK: return "WPA2/WPA3";
    case WIFI_AUTH_WPA2_ENTERPRISE: case WIFI_AUTH_WPA3_ENTERPRISE: case WIFI_AUTH_WPA2_WPA3_ENTERPRISE: case WIFI_AUTH_WPA_ENTERPRISE:
    case WIFI_AUTH_WPA3_ENT_192: return "enterprise (user name and password)";
    default: return "other";
  }
}

// After giving up: what went wrong, and what the radio can see. Ends the attempt and takes a few seconds.
inline void explain(Print &out, const std::string &ssid, const std::string &pass) {
  bool noAddress = radioJoined;
  out.printf("Wi-Fi: could not join \"%s\"\n", ssid.c_str());
  std::string p = settingsProblem(ssid, pass);
  if (p.size()) out.printf("  settings: %s\n", p.c_str());
  if (noAddress) out.println("  the router let us in but gave no address: look at its DHCP setting");
  else if (!failures) out.println("  the radio reported no reason");
  else {
    out.printf("  %lu failed attempts. ", (unsigned long)failures);
    printReason(out, "last one");
  }
  WiFi.setAutoReconnect(false);                             // a scan cannot run while it is trying to connect
  WiFi.disconnect();
  delay(200);
  int n = WiFi.scanNetworks(false, true);
  if (n < 0) { out.printf("  the search for networks failed (%d)\n", n); return; }
  if (!n) { out.println("  no 2.4 GHz network seen at all: look at the antenna, and at metal around the module"); WiFi.scanDelete(); return; }
  int found = 0;
  for (int i = 0; i < n; i++) {
    std::string name = WiFi.SSID(i).c_str();
    int r = WiFi.RSSI(i);
    if (name == ssid) {
      found++;
      out.printf("  \"%s\" is here: channel %d, %d dBm (%s), %s\n", name.c_str(), (int)WiFi.channel(i), r, strength(r), security(WiFi.encryptionType(i)));
      if (pass.empty() && WiFi.encryptionType(i) != WIFI_AUTH_OPEN) out.println("  it needs a password and none is set");
    } else if (lookAlike(name, ssid)) out.printf("  there is a \"%s\": is that the one? Capitals and spaces count\n", name.c_str());
  }
  if (!found) {
    out.printf("  \"%s\" is not among the %d networks seen. This board only has 2.4 GHz. The strongest:\n", ssid.c_str(), n);
    for (int i = 0; i < n && i < 8; i++)                    // the scan comes sorted by strength
      out.printf("    %4d dBm  channel %2d  %s\n", (int)WiFi.RSSI(i), (int)WiFi.channel(i), WiFi.SSID(i).length() ? WiFi.SSID(i).c_str() : "(hidden)");
  }
  WiFi.scanDelete();
}

}  // namespace wifiwhy
#endif
