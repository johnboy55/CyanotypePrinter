// HeadClient.h - the main board's end of the link to the printhead (protocol in HeadLink.h).
//
// A task of its own sends the heartbeat and repeats a request until it is answered, so the caller can start a LOAD,
// move X meanwhile, and collect the answer afterwards. One request at a time, always from the printer task.
#pragma once
#include <Arduino.h>
#include <string>
#include "HeadLink.h"

namespace head {

struct State {
  bool online = false;             // it answered, and has been heard from in the last second
  bool protoOk = false;
  bool rebooted = false;           // it restarted since newSession(): its Z position and any loaded exposure are gone
  headlink::Hello hello;
  headlink::Telemetry tele;
  uint32_t faults = 0;
  uint32_t good = 0, bad = 0, repeats = 0;
};

void begin();
State state();
std::string problem();             // why the head cannot be used right now; empty = fine
std::string faultText(uint32_t faults);
void newSession();                 // forget an earlier reboot (the next thing done must be Z_HOME)

// Asynchronous: start, then poll done(). The time-out is for the whole request, repeats included.
bool start(uint8_t type, const headlink::Buf &payload, uint32_t timeoutMs, uint32_t repeatMs = 300);
bool done();
uint8_t status();                  // headlink::Status of the finished request
template <class T> bool reply(T &out);   // its payload, if it carried one
bool rawReply(uint8_t *payload, uint8_t &len);

// LEDs off and whatever the head is doing stopped, now. True = the head confirmed it.
bool abort();

template <class T> bool reply(T &out) {
  uint8_t p[headlink::MAX_PAYLOAD], n;
  return rawReply(p, n) && out.get(p, n);
}

}  // namespace head
