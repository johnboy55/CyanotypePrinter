// Web.h - Wi-Fi and the web page: status, files, settings. It can offer a print and stop one, but not start anything
// that moves: that takes somebody at the machine (see Printer.h, stage()).
#pragma once
#include <Arduino.h>
#include <string>

namespace web {
void begin();               // joins the network from uv.cfg, or opens its own; runs in its own task
std::string address();
void wifiReport(Print &out);   // connected or not, and why not
}
