// Store.h - the SD card (same folders as V1: /config, /calibrations, /prints) and the settings read from it.
#pragma once
#include <Arduino.h>
#include <FS.h>
#include <string>
#include <vector>
#include "PrintPlan.h"
#include "Settings.h"

namespace store {

extern const char *const PRINTS, *const LUTS;      // "/prints", "/calibrations"

bool begin();                                      // mounts the card and loads settings and exposure table
bool cardOk();
std::string warnings();                            // what was wrong with the settings file, one per line

Settings settings();                               // a copy
std::string set(const std::string &key, const std::string &value);     // changes and saves one setting; empty = ok
std::string replaceAll(const std::string &text);   // a whole new settings file from the web page
std::string save();

Lut lut();
std::string lutName();
std::string chooseLut(const std::string &name);    // loads it and remembers it in the settings

std::vector<std::string> list(const char *dir, const char *ext);       // file names, sorted
bool goodName(const std::string &name, const char *ext);               // plain file name, nothing that leaves the folder

struct Picture { int w = 0, h = 0; uint8_t *px = nullptr; };
std::string loadImage(const std::string &name, Picture &out);          // into PSRAM; free with freeImage
void freeImage(Picture &p);
bool writeText(const char *path, const std::string &text);
fs::FS &fs();

}  // namespace store
