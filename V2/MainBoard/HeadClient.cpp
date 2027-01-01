#include "HeadClient.h"
#include "MainBoard.h"

using namespace headlink;

namespace head {

static const uint8_t SEQ_INFO = 0xF0, SEQ_ABORT = 0xF1, SEQ_BEAT = 0xF2, SEQ_LAST = 0xEF;   // requests use 1..SEQ_LAST
static SemaphoreHandle_t lock;
struct Lock { Lock() { xSemaphoreTake(lock, portMAX_DELAY); } ~Lock() { xSemaphoreGive(lock); } };

static State st;                            // all of this is guarded by lock
static uint32_t lastHeard = 0, lastBeat = 0, lastInfo = 0;
static struct {
  bool active = false, finished = false, hasReply = false;
  uint8_t seq = 0, type = 0, status = ST_OK, len = 0;
  uint8_t frame[MAX_PAYLOAD + 5], payload[MAX_PAYLOAD];
  size_t frameLen = 0;
  uint32_t deadline = 0, nextSend = 0, repeatMs = 300;
  int sends = 0;
} rq;
static bool abortWanted = false, abortAcked = false;
static uint32_t abortNext = 0;

static void finish(uint8_t status) { rq.active = false; rq.finished = true; rq.status = status; }

static void sendNow(uint8_t seq, uint8_t type) {
  Buf b;
  uint8_t f[MAX_PAYLOAD + 5];
  Serial0.write(f, encodeFrame(f, seq, type, b));
}

static void handle(const Parser &p) {
  lastHeard = millis();
  switch (p.type()) {
    case MSG_HELLO: {
      Hello h;
      if (!h.get(p.payload(), p.len())) return;
      if (p.seq() != SEQ_INFO) {              // it says hello by itself only when it starts up
        st.rebooted = true;
        if (rq.active) finish(ST_BAD_REPLY);
        lastInfo = 0;                         // ask at once: that also resets its memory of our requests
        st.online = false;
        return;
      }
      st.hello = h;
      st.faults = h.faults;
      st.protoOk = h.proto == PROTO_VERSION;
      st.online = true;
      return;
    }
    case MSG_TELEMETRY:
      if (st.tele.get(p.payload(), p.len())) st.faults = st.tele.faults;
      return;
    case MSG_FAULT: {
      Reader r(p.payload(), p.len());
      uint32_t f = r.u32();
      if (r.ok) st.faults = f;
      return;
    }
    case MSG_ACK: {
      Ack a;
      if (!a.get(p.payload(), p.len())) return;
      if (a.type == MSG_ABORT) { abortAcked = true; abortWanted = false; return; }
      if (!rq.active || p.seq() != rq.seq || a.type != rq.type) return;      // the answer to something older
      if (rq.type == MSG_CLEAR_FAULTS && a.status == ST_OK) st.faults = 0;   // without waiting for the next telemetry
      // Requests with a reply of their own are only ACKed when refused.
      finish(replyTypeFor(rq.type) != MSG_ACK && a.status == ST_OK ? (uint8_t)ST_BAD_REPLY : a.status);
      return;
    }
    default:
      if (!rq.active || p.seq() != rq.seq || p.type() != replyTypeFor(rq.type)) return;
      rq.len = p.len();
      memcpy(rq.payload, p.payload(), rq.len);
      rq.hasReply = true;
      if (rq.type == MSG_FIRE) { Done d; finish(d.get(rq.payload, rq.len) ? d.status : (uint8_t)ST_BAD_REPLY); }
      else if (replyTypeFor(rq.type) == MSG_Z_RESULT) { ZResult z; finish(z.get(rq.payload, rq.len) ? z.status : (uint8_t)ST_BAD_REPLY); }
      else if (rq.type == MSG_CAL_FIRE) { CalDone d; finish(d.get(rq.payload, rq.len) ? d.status : (uint8_t)ST_BAD_REPLY); }
      else finish(ST_OK);
  }
}

static void run(void *) {
  static Parser parser;
  uint32_t lastByte = 0;
  while (true) {
    {
      Lock l;
      while (Serial0.available()) {
        parser.put(Serial0.read());
        lastByte = millis();
        while (parser.next()) handle(parser);
      }
      if (parser.pending() && millis() - lastByte > 5) { parser.idle(); while (parser.next()) handle(parser); }
      st.good = parser.good; st.bad = parser.bad;
      uint32_t now = millis();
      if (now - lastBeat >= HEARTBEAT_MS) { lastBeat = now; sendNow(SEQ_BEAT, MSG_HEARTBEAT); }
      if (abortWanted && (int32_t)(now - abortNext) >= 0) { abortNext = now + 50; sendNow(SEQ_ABORT, MSG_ABORT); }
      if (rq.active) {
        if ((int32_t)(now - rq.deadline) >= 0) finish(ST_TIMEOUT);
        else if ((int32_t)(now - rq.nextSend) >= 0) {
          if (rq.sends++) st.repeats++;
          rq.nextSend = now + rq.repeatMs;
          Serial0.write(rq.frame, rq.frameLen);
        }
        // A working head is silent until it is done, so silence only counts when nothing is being asked.
        lastHeard = now;
      } else if (now - lastHeard > 1000) {
        st.online = false;
      }
      if (!st.online && !rq.active && now - lastInfo >= 300) { lastInfo = now; sendNow(SEQ_INFO, MSG_GET_INFO); }
    }
    vTaskDelay(pdMS_TO_TICKS(2));
  }
}

void begin() {
  lock = xSemaphoreCreateMutex();
  Serial0.setRxBufferSize(1024);
  Serial0.begin(LINK_BAUD, SERIAL_8N1, pins::HEAD_RX, pins::HEAD_TX);
  xTaskCreatePinnedToCore(run, "head", 4096, nullptr, 6, nullptr, 1);
}

State state() { Lock l; return st; }

std::string faultText(uint32_t f) {
  std::string s;
  for (int i = 0; i < FAULT_BITS; i++) if (f & (1u << i)) s += (s.empty() ? "" : ", ") + std::string(faultName(i));
  return s;
}

std::string problem() {
  State s = state();
  if (!s.online) return "printhead does not answer";
  if (!s.protoOk) return "printhead firmware does not match: update both boards";
  if (s.rebooted) return "the printhead restarted";
  if (s.faults) return "printhead fault: " + faultText(s.faults);
  if (!digitalRead(pins::HEAD_OK)) return "the printhead is not ready (HEAD_OK is low: starting up, or cable)";
  return "";
}

void newSession() { Lock l; st.rebooted = false; }

bool start(uint8_t type, const Buf &payload, uint32_t timeoutMs, uint32_t repeatMs) {
  static uint8_t seq = 0;
  Lock l;
  if (rq.active || !st.online) return false;
  seq = seq >= SEQ_LAST ? 1 : seq + 1;
  rq.active = true; rq.finished = false; rq.hasReply = false;
  rq.seq = seq; rq.type = type; rq.sends = 1;
  rq.frameLen = encodeFrame(rq.frame, seq, type, payload);
  uint32_t now = millis();
  rq.deadline = now + timeoutMs; rq.repeatMs = repeatMs; rq.nextSend = now + repeatMs;
  Serial0.write(rq.frame, rq.frameLen);
  return true;
}
bool done() { Lock l; return !rq.active; }
uint8_t status() { Lock l; return rq.active ? (uint8_t)ST_BUSY : rq.finished ? rq.status : (uint8_t)ST_BAD_REPLY; }
bool rawReply(uint8_t *payload, uint8_t &len) {
  Lock l;
  if (!rq.finished || !rq.hasReply) return false;
  len = rq.len;
  memcpy(payload, rq.payload, len);
  return true;
}

bool abort() {
  {
    Lock l;
    if (rq.active) finish(ST_ABORTED);
    abortAcked = false; abortWanted = true; abortNext = millis() + 50;
    sendNow(SEQ_ABORT, MSG_ABORT);
  }
  uint32_t t0 = millis();
  bool ok = false;
  while (!ok && millis() - t0 < 600) { vTaskDelay(pdMS_TO_TICKS(2)); Lock l; ok = abortAcked; }
  {
    Lock l;
    abortWanted = false;
    if (!ok) st.online = false;              // or the next request would wait out its full time for a head that is gone
  }
  vTaskDelay(pdMS_TO_TICKS(60));             // a repeat may still be on its way: let it land before the next request
  return ok;
}

}  // namespace head
