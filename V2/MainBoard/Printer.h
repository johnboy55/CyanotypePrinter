// Printer.h - everything that moves or exposes goes through here: one task, one job at a time.
//
// V1 took commands from the panel, the web page and the print loop all at once, so a queued "back" press could cancel
// the next move. Here a job is either accepted or refused on the spot; nothing queues.
#pragma once
#include <Arduino.h>
#include <string>

namespace printer {

enum JobType : uint8_t { PRINT, HOME, JOG, PARK, MEASURE, HEAD_UP, HEAD_TEST, HEAD_CLEAR, BED_PROBE, LIGHT_SCAN, LIGHT_MATCH };
struct Job {
  JobType type = HOME;
  std::string file;              // PRINT
  uint8_t axis = 0;              // JOG: motion::X or Y
  float mm = 0;                  // JOG: relative. LIGHT_SCAN: gap to measure at, 0 = the printing gap
};

struct Status {
  bool busy = false, printing = false, cancelling = false;
  std::string doing;             // "printing", "homing", ...
  std::string file;
  int line = 0, lines = 0;
  float fraction = 0;
  uint32_t secondsLeft = 0;      // printing only
  std::string error;             // why the last job failed; empty = it went well
  std::string note;              // result of the last job in words
  uint32_t finished = 0;         // counts finished jobs, so the panel notices each one once
};

void begin();
std::string submit(const Job &j);          // empty = started
void cancel();
Status status();
void clearError();

// What would stop a print right now, and how long it would take. Loads the picture but moves nothing.
struct Preview { std::string file, error; float widthMm = 0, heightMm = 0; uint32_t seconds = 0; };
Preview preview(const std::string &file);

// A print asked for from the web page waits here until somebody confirms it on the panel.
void stage(const std::string &file);
std::string staged();

}  // namespace printer
