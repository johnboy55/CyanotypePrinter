// HeadLink.h - the main board <-> printhead protocol: frame format, message numbers and payload layouts.
//
// THIS FILE EXISTS TWICE, in V2/MainBoard and V2/PrintHead, and the two copies must be identical (the Arduino IDE
// cannot share a header between sketches). V2/tests/run.sh fails if they differ. In V1 the two ends each had their
// own idea of the "done" reply, and every exposure waited out a 3 second timeout because of it. So neither sketch
// builds or picks apart a payload by hand: both use the structs below.
// If you change a layout, raise PROTO_VERSION. The main board refuses to print with a head on another version.
//
// Frame:  A5 | len | seq | type | payload (len bytes) | crc8      crc over len, seq, type, payload
// Plain C++, no Arduino, so the PC tests can include it.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>

namespace headlink {

constexpr uint8_t  PROTO_VERSION = 2;
constexpr uint32_t LINK_BAUD = 1000000;
constexpr int      LEDS = 4;
constexpr uint8_t  SYNC = 0xA5;
constexpr uint8_t  MAX_PAYLOAD = 64;
constexpr uint32_t HEARTBEAT_MS = 50;             // the main board sends one this often
constexpr uint32_t HEARTBEAT_TIMEOUT_MS = 200;    // the head stops a job the main board started after this long without one
constexpr int32_t  NO_Z = INT32_MIN;              // LOAD z value meaning "don't move Z"
constexpr int16_t  NO_TEMP = INT16_MIN;

enum : uint8_t {
  // main -> head
  MSG_HEARTBEAT = 0x01, MSG_GET_INFO = 0x02,
  MSG_ABORT = 0x10, MSG_Z_HOME = 0x11, MSG_Z_PROBE = 0x12, MSG_Z_MOVE = 0x13, MSG_Z_PARK = 0x14, MSG_CLEAR_FAULTS = 0x15,
  MSG_LOAD = 0x20, MSG_FIRE = 0x21,
  MSG_SET_CURRENT = 0x30, MSG_CAL_FIRE = 0x31, MSG_GET_CAL = 0x32,
  MSG_CONFIG = 0x40, MSG_SELFTEST = 0x41, MSG_GET_CONFIG = 0x42,
  // head -> main
  MSG_ACK = 0x80, MSG_HELLO = 0x81, MSG_DONE = 0x82, MSG_Z_RESULT = 0x83, MSG_FAULT = 0x84, MSG_TELEMETRY = 0x85,
  MSG_CAL_DONE = 0x86, MSG_CAL_INFO = 0x87, MSG_SELFTEST_RESULT = 0x88, MSG_CONFIG_VALUE = 0x89,
};

enum Status : uint8_t {
  ST_OK = 0, ST_BUSY, ST_BAD_ARG, ST_NOT_HOMED, ST_NOT_LOADED, ST_Z_LIMIT, ST_PROBE_ALARM, ST_PROBE_NO_TRIGGER,
  ST_ZMAX_NOT_FOUND, ST_OVERTEMP, ST_LED_FAULT, ST_NO_DRIVER, ST_NOT_IMPLEMENTED, ST_ABORTED, ST_FAULTED,
  ST_COUNT,
  // never sent over the link: what the main board reports when no usable answer came back
  ST_TIMEOUT = 0xFE, ST_BAD_REPLY = 0xFF,
};

inline const char *statusName(uint8_t s) {
  static const char *const n[ST_COUNT] = {
      "OK", "BUSY", "BAD_ARG", "NOT_HOMED", "NOT_LOADED", "Z_LIMIT", "PROBE_ALARM", "PROBE_NO_TRIGGER",
      "ZMAX_NOT_FOUND", "OVERTEMP", "LED_FAULT", "NO_DRIVER", "NOT_IMPLEMENTED", "ABORTED", "FAULTED"};
  if (s < ST_COUNT) return n[s];
  return s == ST_TIMEOUT ? "NO_REPLY" : s == ST_BAD_REPLY ? "BAD_REPLY" : "?";
}

// Fault bits. Any set bit holds HEAD_OK low until CLEAR_FAULTS.
enum : uint32_t {
  F_OVERTEMP = 1, F_LED_CURRENT = 2, F_WATCHDOG = 4, F_Z_DRIVER = 8, F_PROBE_ALARM = 16, F_NO_TEMP_SENSOR = 32,
  F_LED_DRIVER = 64,      // the LED driver board is missing, or current flows with every LED off
  F_STOPPED = 128,        // someone pressed ABORT on the head's own console or web page
};
constexpr int FAULT_BITS = 8;
inline const char *faultName(int bit) {
  static const char *const n[FAULT_BITS] = {"overtemp", "led-current", "watchdog", "z-driver", "probe-alarm",
                                            "no-temp-sensor", "led-driver", "stopped-at-head"};
  return bit >= 0 && bit < FAULT_BITS ? n[bit] : "?";
}

// What the head is doing (Telemetry.state)
enum HeadStateId : uint8_t { HS_IDLE, HS_HOMING, HS_PROBING, HS_MOVING, HS_LOADED, HS_FIRING, HS_CAL, HS_SELFTEST, HS_COUNT };
inline const char *headStateName(uint8_t s) {
  static const char *const n[HS_COUNT] = {"idle", "homing", "probing", "moving", "loaded", "firing", "calibrating", "self-test"};
  return s < HS_COUNT ? n[s] : "?";
}

// Settings stored on the head (int32 values).
enum : uint8_t {
  K_USTEPS_PER_MM = 1,   // Z microsteps per mm = 200 * 16 / screw lead in mm: 3200 for the Tr8x1 (V1 had Tr8x8: 400)
  K_PROBE_OFFSET_UM,     // aperture height above the surface at the moment the probe triggers
  K_Z_GAP_UM,            // printing gap, for reference only: the main board adds its own z_gap_um
  K_Z_MIN_UM,            // least aperture height above the lowest surface probed
  K_PROBE_SAFE_UM,       // height to rise to before deploying the probe
  K_Z_TRAVEL_UM,         // longest move searching for Z-max or the surface
  K_Z_SPEED_UM_S,        // normal Z speed
  K_PROBE_SPEED_UM_S,    // slow probing speed
  K_THERM_TRIP_C,        // TMP75 hardware cutoff (LEDs off above)
  K_THERM_CLEAR_C,       // and back on below
  K_MAX_EXPOSURE_MS,     // longest single LED on-time accepted
  K_KEY_COUNT
};

// ---------------- bytes ----------------
inline uint8_t crc8(const uint8_t *d, size_t n) {       // poly 0x07, init 0; "123456789" -> F4
  uint8_t c = 0;
  for (size_t i = 0; i < n; i++) {
    c ^= d[i];
    for (int b = 0; b < 8; b++) c = (c & 0x80) ? (uint8_t)((c << 1) ^ 0x07) : (uint8_t)(c << 1);
  }
  return c;
}

struct Buf {                                            // payload writer, little-endian
  uint8_t d[MAX_PAYLOAD];
  uint8_t n = 0;
  void u8(uint8_t v) { if (n < sizeof d) d[n++] = v; }
  void u16(uint16_t v) { u8((uint8_t)v); u8((uint8_t)(v >> 8)); }
  void u32(uint32_t v) { u16((uint16_t)v); u16((uint16_t)(v >> 16)); }
  void i16(int16_t v) { u16((uint16_t)v); }
  void i32(int32_t v) { u32((uint32_t)v); }
};

struct Reader {                                         // payload reader; ok goes false if the payload is too short
  const uint8_t *d; uint8_t n; uint8_t at = 0; bool ok = true;
  Reader(const uint8_t *p, uint8_t len) : d(p), n(len) {}
  uint8_t u8() { if (at >= n) { ok = false; return 0; } return d[at++]; }
  uint16_t u16() { uint16_t a = u8(); return (uint16_t)(a | (u8() << 8)); }
  uint32_t u32() { uint32_t a = u16(); return a | ((uint32_t)u16() << 16); }
  int16_t i16() { return (int16_t)u16(); }
  int32_t i32() { return (int32_t)u32(); }
};

// Writes a whole frame to out (at least MAX_PAYLOAD + 5 bytes) and returns its length.
inline size_t encodeFrame(uint8_t *out, uint8_t seq, uint8_t type, const Buf &p) {
  out[0] = SYNC; out[1] = p.n; out[2] = seq; out[3] = type;
  memcpy(out + 4, p.d, p.n);
  out[4 + p.n] = crc8(out + 1, 3 + (size_t)p.n);
  return 5 + (size_t)p.n;
}

// Use:  parser.put(byte);  while (parser.next()) { handle parser.seq(), type(), payload(), len() }
// Both boot ROMs print text on these pins, so anything that is not a valid frame is skipped. After a bad frame the
// bytes already taken in are searched again, so a stray A5 in the noise cannot swallow the real frames behind it.
class Parser {
public:
  uint32_t good = 0, bad = 0;
  void put(uint8_t c) { if (len_ < sizeof buf_) buf_[len_++] = c; }
  bool next() {
    if (done_) { done_ = false; drop(5 + (size_t)buf_[1]); }
    while (len_) {
      if (buf_[0] != SYNC) {
        size_t i = 1;
        while (i < len_ && buf_[i] != SYNC) i++;
        drop(i);
        continue;
      }
      if (len_ < 2) return false;
      if (buf_[1] > MAX_PAYLOAD) { bad++; drop(1); continue; }
      size_t need = 5 + (size_t)buf_[1];
      if (len_ < need) return false;
      if (crc8(buf_ + 1, need - 2) != buf_[need - 1]) { bad++; drop(1); continue; }
      good++;
      return done_ = true;
    }
    return false;
  }
  // Call when the line has been quiet for a few ms: a half-received frame will never finish, so give up on its first
  // byte and look again (then call next() as usual).
  void idle() { if (!done_ && len_) { bad++; drop(1); } }
  bool pending() const { return len_ > 0; }
  uint8_t seq() const { return buf_[2]; }
  uint8_t type() const { return buf_[3]; }
  uint8_t len() const { return buf_[1]; }
  const uint8_t *payload() const { return buf_ + 4; }
private:
  uint8_t buf_[2 * (MAX_PAYLOAD + 5)];
  size_t len_ = 0;
  bool done_ = false;
  void drop(size_t n) { memmove(buf_, buf_ + n, len_ - n); len_ -= n; }
};

// ---------------- payloads ----------------
// put() appends the payload to a Buf; get() reads it and returns false if it is too short.
struct Load {                     // MSG_LOAD -> ACK (sent once Z has arrived)
  int32_t zUm = NO_Z; uint32_t us[LEDS] = {};
  void put(Buf &b) const {
    uint8_t mask = 0;
    for (int i = 0; i < LEDS; i++) if (us[i]) mask |= (uint8_t)(1 << i);
    b.i32(zUm); b.u8(mask); for (uint32_t t : us) b.u32(t);
  }
  bool get(const uint8_t *p, uint8_t n) {
    Reader r(p, n); zUm = r.i32(); uint8_t mask = r.u8();
    for (int i = 0; i < LEDS; i++) { us[i] = r.u32(); if (!(mask & (1 << i))) us[i] = 0; }
    return r.ok;
  }
};
struct Ack {
  uint8_t type = 0, status = ST_OK;
  void put(Buf &b) const { b.u8(type); b.u8(status); }
  bool get(const uint8_t *p, uint8_t n) { Reader r(p, n); type = r.u8(); status = r.u8(); return r.ok; }
};
struct Hello {                    // the protocol version comes last so that heads from before it existed still parse
  uint16_t fw = 0; uint8_t leds = 0; uint16_t maxMa = 0; uint8_t homed = 0; uint32_t faults = 0; uint8_t proto = 1;
  void put(Buf &b) const { b.u16(fw); b.u8(leds); b.u16(maxMa); b.u8(homed); b.u32(faults); b.u8(proto); }
  bool get(const uint8_t *p, uint8_t n) {
    Reader r(p, n); fw = r.u16(); leds = r.u8(); maxMa = r.u16(); homed = r.u8(); faults = r.u32();
    if (!r.ok) return false;
    proto = n > r.at ? r.u8() : 1;
    return true;
  }
};
struct Done {                     // reply to MSG_FIRE
  uint8_t status = ST_OK; uint32_t us[LEDS] = {}; int32_t zUm = 0; int16_t ledC100 = NO_TEMP; uint16_t mA[LEDS] = {};
  void put(Buf &b) const { b.u8(status); for (uint32_t t : us) b.u32(t); b.i32(zUm); b.i16(ledC100); for (uint16_t a : mA) b.u16(a); }
  bool get(const uint8_t *p, uint8_t n) {
    Reader r(p, n); status = r.u8(); for (uint32_t &t : us) t = r.u32(); zUm = r.i32(); ledC100 = r.i16();
    for (uint16_t &a : mA) a = r.u16();
    return r.ok;
  }
};
struct ZResult {                  // reply to Z_HOME (1), Z_PROBE (2), Z_MOVE (3), Z_PARK (4)
  uint8_t kind = 0, status = ST_OK; int32_t um = 0, spreadUm = 0;
  void put(Buf &b) const { b.u8(kind); b.u8(status); b.i32(um); b.i32(spreadUm); }
  bool get(const uint8_t *p, uint8_t n) { Reader r(p, n); kind = r.u8(); status = r.u8(); um = r.i32(); spreadUm = r.i32(); return r.ok; }
};
struct Telemetry {
  uint8_t state = 0, homed = 0; int32_t zUm = 0; uint32_t faults = 0; int16_t ledC100 = NO_TEMP; int8_t headC = -128; uint16_t mA[LEDS] = {};
  void put(Buf &b) const { b.u8(state); b.u8(homed); b.i32(zUm); b.u32(faults); b.i16(ledC100); b.u8((uint8_t)headC); for (uint16_t a : mA) b.u16(a); }
  bool get(const uint8_t *p, uint8_t n) {
    Reader r(p, n); state = r.u8(); homed = r.u8(); zUm = r.i32(); faults = r.u32(); ledC100 = r.i16(); headC = (int8_t)r.u8();
    for (uint16_t &a : mA) a = r.u16();
    return r.ok;
  }
};
struct SetCurrent {
  uint8_t ch = 0; uint16_t mA = 0;
  void put(Buf &b) const { b.u8(ch); b.u16(mA); }
  bool get(const uint8_t *p, uint8_t n) { Reader r(p, n); ch = r.u8(); mA = r.u16(); return r.ok; }
};
struct CalFire {
  uint8_t ch = 0; uint16_t mA = 0; uint32_t us = 0;
  void put(Buf &b) const { b.u8(ch); b.u16(mA); b.u32(us); }
  bool get(const uint8_t *p, uint8_t n) { Reader r(p, n); ch = r.u8(); mA = r.u16(); us = r.u32(); return r.ok; }
};
struct CalDone {
  uint8_t ch = 0, status = ST_OK; uint16_t setMa = 0, mA = 0; uint32_t us = 0;
  void put(Buf &b) const { b.u8(ch); b.u8(status); b.u16(setMa); b.u16(mA); b.u32(us); }
  bool get(const uint8_t *p, uint8_t n) { Reader r(p, n); ch = r.u8(); status = r.u8(); setMa = r.u16(); mA = r.u16(); us = r.u32(); return r.ok; }
};
struct KeyValue {                 // MSG_CONFIG -> ACK; MSG_GET_CONFIG (key only) -> MSG_CONFIG_VALUE
  uint8_t key = 0; int32_t value = 0;
  void put(Buf &b) const { b.u8(key); b.i32(value); }
  bool get(const uint8_t *p, uint8_t n) { Reader r(p, n); key = r.u8(); value = r.i32(); return r.ok; }
};
struct TestResult {
  uint8_t pass = 0, warn = 0, fail = 0, skip = 0;
  void put(Buf &b) const { b.u8(pass); b.u8(warn); b.u8(fail); b.u8(skip); }
  bool get(const uint8_t *p, uint8_t n) { Reader r(p, n); pass = r.u8(); warn = r.u8(); fail = r.u8(); skip = r.u8(); return r.ok; }
};

// What answers each request. ACK also answers any request the head refuses.
inline uint8_t replyTypeFor(uint8_t req) {
  switch (req) {
    case MSG_GET_INFO: return MSG_HELLO;
    case MSG_Z_HOME: case MSG_Z_PROBE: case MSG_Z_MOVE: case MSG_Z_PARK: return MSG_Z_RESULT;
    case MSG_FIRE: return MSG_DONE;
    case MSG_CAL_FIRE: return MSG_CAL_DONE;
    case MSG_GET_CAL: return MSG_CAL_INFO;
    case MSG_SELFTEST: return MSG_SELFTEST_RESULT;
    case MSG_GET_CONFIG: return MSG_CONFIG_VALUE;
    default: return MSG_ACK;
  }
}

// The head's memory of the last request, so that a request sent twice is carried out once. The main board repeats a
// request (same seq) until it is answered: the repeat of a running job is ignored, the repeat of a finished one gets
// the same answer again. Without this a lost reply to FIRE would mean a double exposure or a dead print.
class Replay {
public:
  enum Verdict { NEW, RUNNING, FINISHED };
  Verdict check(uint8_t seq, uint8_t type) const {
    if (!valid_ || seq != seq_ || type != type_) return NEW;
    return frameLen_ ? FINISHED : RUNNING;
  }
  void start(uint8_t seq, uint8_t type) { valid_ = true; seq_ = seq; type_ = type; frameLen_ = 0; }
  void finish(const uint8_t *frame, size_t n) { memcpy(frame_, frame, n); frameLen_ = n; }
  void clear() { valid_ = false; }
  bool is(uint8_t seq) const { return valid_ && seq == seq_; }
  const uint8_t *frame() const { return frame_; }
  size_t frameLen() const { return frameLen_; }
private:
  bool valid_ = false;
  uint8_t seq_ = 0, type_ = 0;
  uint8_t frame_[MAX_PAYLOAD + 5];
  size_t frameLen_ = 0;
};

}  // namespace headlink
