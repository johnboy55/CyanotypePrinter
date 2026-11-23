#ifndef UV_SD_H
#define UV_SD_H
#include "uv_globals.h"

extern const char CONFIG_FILE_PATH[];
// Basename of the last successfully loaded /calibrations LUT file ("(default)" until
// one loads) -- shown by Calib > View LUT so the active LUT is a glance, not a guess.
extern char loadedLUTName[24];
bool loadConfigFromSD(const char* path);
void applyConfig();
void writeDefaultConfigIfMissing(const char* path);
bool saveConfigToSD(const char* path);
bool loadCalibrationFile(const String &path);
// Handles one line of the ESP8266's LUT-upload protocol (LUTB:/LUTD:/LUTE, see uv_sd.cpp).
// Returns 0 if the line isn't part of it, 1 if consumed, 2 if a new LUT was just saved
// to /calibrations and loaded (caller may want to tell the operator).
int handleEspLutLine(const String &line);
// Handles BMPB:<name> from the ESP8266 (print-image upload, see uv_sd.cpp), receiving the
// whole file into /prints/<name>.bmp before returning. Returns 0 if the line isn't part of
// the protocol, 1 if consumed (including a failed transfer), 2 if a new file was saved.
int handleEspBmpLine(const String &line);

#endif