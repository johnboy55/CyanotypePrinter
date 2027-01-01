#include "Expander.h"
#include "MainBoard.h"
#include "Motion.h"
#include <Wire.h>

namespace expander {

enum : uint8_t { IODIRA = 0x00, GPINTENA = 0x04, INTCONA = 0x08, IOCON = 0x0A, GPPUA = 0x0C, GPIOA = 0x12, OLATA = 0x14 };
static const uint8_t IO_DIR_A = 0x00, IO_DIR_B = 0xFE;      // relays and fan out, the rest in

static TaskHandle_t task;
static portMUX_TYPE mux = portMUX_INITIALIZER_UNLOCKED;
static volatile uint8_t wantA = 0, wantB = 0;               // relays, fan (bit 0)
static volatile bool outDirty = false;
static volatile bool okIo = false, okPanel = false;
static volatile uint8_t inB = 0x0E, keys = 0, newKeys = 0;  // far switches count as pressed until they have been read

static bool write2(uint8_t addr, uint8_t reg, uint8_t a, uint8_t b) {
  Wire.beginTransmission(addr);
  Wire.write(reg); Wire.write(a); Wire.write(b);
  return Wire.endTransmission() == 0;
}
static bool read2(uint8_t addr, uint8_t reg, uint8_t &a, uint8_t &b) {
  Wire.beginTransmission(addr);
  Wire.write(reg);
  if (Wire.endTransmission(false) != 0 || Wire.requestFrom((int)addr, 2) != 2) return false;
  a = Wire.read(); b = Wire.read();
  return true;
}

static bool setup(uint8_t addr, uint8_t dirA, uint8_t dirB, uint8_t pullA, uint8_t pullB) {
  bool ok = write2(addr, IOCON, 0x44, 0x44);                // one INT line for both ports, open drain
  ok = ok && write2(addr, GPPUA, pullA, pullB);
  if (addr == i2caddr::IO) ok = ok && write2(addr, OLATA, wantA, wantB);       // before the pins become outputs
  ok = ok && write2(addr, IODIRA, dirA, dirB);
  ok = ok && write2(addr, INTCONA, 0, 0) && write2(addr, GPINTENA, dirA, dirB);
  return ok;
}
static bool setupIo() { return setup(i2caddr::IO, IO_DIR_A, IO_DIR_B, 0x00, 0xE0); }        // pull up only the spare inputs
static bool setupPanel() { return setup(i2caddr::PANEL, 0xFF, 0xFF, 0xC0, 0xFF); }

static void IRAM_ATTR onInt() {
  BaseType_t woke = pdFALSE;
  if (task) vTaskNotifyGiveFromISR(task, &woke);
  portYIELD_FROM_ISR(woke);
}

static void debounce(uint8_t raw) {                         // every ~10 ms; a level must hold for 3 rounds
  static uint8_t last = 0, count = 0;
  static uint32_t since = 0, repeat = 0;
  if (raw != last) { last = raw; count = 0; return; }
  if (count < 2) { count++; return; }
  uint32_t now = millis();
  uint8_t fresh = raw & ~keys;
  if (raw != keys) { keys = raw; since = now; repeat = now; }
  else if ((raw & 0x0F) && now - since > 500 && now - repeat > 120) { repeat = now; fresh = raw & 0x0F; }
  if (fresh) { portENTER_CRITICAL(&mux); newKeys |= fresh; portEXIT_CRITICAL(&mux); }
}

static void run(void *) {
  uint32_t lastVerify = 0, lastKeys = 0;
  int bad = 0;
  while (true) {
    ulTaskNotifyTake(pdTRUE, pdMS_TO_TICKS(10));            // at once when an input changes, and every 10 ms regardless
    motion::poll();
    uint8_t a, b;
    if (okIo) {
      if (outDirty) { outDirty = false; if (!write2(i2caddr::IO, OLATA, wantA, wantB)) outDirty = true; }
      if (read2(i2caddr::IO, GPIOA, a, b)) { bad = 0; inB = b; motion::farSwitches((b >> 1) & 7); }
      else if (++bad > 5) okIo = false;
    }
    if (millis() - lastKeys >= 10) {
      lastKeys = millis();
      if (okPanel) { if (read2(i2caddr::PANEL, GPIOA, a, b)) debounce(~a & 0x3F); else okPanel = false; }
    }
    if (millis() - lastVerify >= 500) {                     // an expander that lost power wakes up with every pin an input
      lastVerify = millis();
      if (!okIo || !read2(i2caddr::IO, IODIRA, a, b) || a != IO_DIR_A || b != IO_DIR_B) { okIo = setupIo(); bad = 0; }
      if (!okPanel) okPanel = setupPanel();
    }
    if (!okIo) { inB = 0x0E; motion::farSwitches(7); }       // blind: count the far ends as reached
  }
}

void begin() {
  pinMode(pins::EXP_INT, INPUT_PULLUP);
  okIo = setupIo();
  okPanel = setupPanel();
  uint8_t a, b;
  if (okIo && read2(i2caddr::IO, GPIOA, a, b)) inB = b;
  xTaskCreatePinnedToCore(run, "inputs", 4096, nullptr, 7, &task, 1);
  attachInterrupt(digitalPinToInterrupt(pins::EXP_INT), onInt, FALLING);
}

bool boardOk() { return okIo; }
bool panelOk() { return okPanel; }

static void out(uint8_t setA, uint8_t clrA, uint8_t setB, uint8_t clrB) {
  portENTER_CRITICAL(&mux);
  wantA = (wantA & ~clrA) | setA;
  wantB = (wantB & ~clrB) | setB;
  outDirty = true;
  portEXIT_CRITICAL(&mux);
  if (task) xTaskNotifyGive(task);
}
void relay(int n, bool on) { if (n >= 1 && n <= 8) { uint8_t m = 1 << (n - 1); out(on ? m : 0, on ? 0 : m, 0, 0); } }
void relays(uint8_t mask) { out(mask, (uint8_t)~mask, 0, 0); }
uint8_t relayState() { return wantA; }
void driverFan(bool on) { out(0, 0, on, !on); }
uint8_t farSwitches() { return (inB >> 1) & 7; }
bool cardIn() { return !(inB & 0x10); }
uint8_t held() { return keys; }
uint8_t pressed() {
  portENTER_CRITICAL(&mux);
  uint8_t k = newKeys;
  newKeys = 0;
  portEXIT_CRITICAL(&mux);
  return k;
}
void flushKeys() { pressed(); }

}  // namespace expander
