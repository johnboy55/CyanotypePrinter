#include <esp_attr.h>
// The step profile runs inside the interrupt below. Inlining puts it in RAM together with the interrupt; marking
// its methods IRAM_ATTR instead does not link on the ESP32-S3.
#define STEP_IRAM __attribute__((always_inline))
#include "StepProfile.h"
#include "Motion.h"
#include "MainBoard.h"
#include <driver/gptimer.h>
#include <soc/gpio_struct.h>

namespace motion {

static const float CLEAR_MM = 1.0f;          // position 0 is this far off the home switch, so printing never presses it
static const float SKEW_MM = 5.0f;           // how far one side of the gantry may run on after the other found its switch
static const float FINE_MM_S = 1.0f;         // second, slow approach
static const float MAX_STEPS_S = 40000;      // the interrupt takes a few us

enum Cause : uint8_t { C_NONE, C_SWITCH, C_FAR, C_ESTOP, C_HEAD, C_ASKED };
enum Mode : uint8_t { NORMAL, SEEK, SEEK_EXACT };            // SEEK: run until the home switch; EXACT: stop dead on it

struct AxisState {
  const char *name;
  uint8_t motors;
  StepProfile prof;
  gptimer_handle_t timer = nullptr;
  uint64_t alarm = 0;
  volatile bool run = false;
  volatile int32_t pos = 0;                  // steps
  volatile uint8_t mask = 0, hits = 0;       // motors being stepped; motors whose switch was found
  volatile uint8_t cause = C_NONE, ask = C_NONE;
  int8_t dir = 1;
  Mode mode = NORMAL;
  uint32_t skewSteps = 0;
  bool homed = false;
  float stepsPerMm = 1, speed = 1, accel = 1, travel = 0;
  uint32_t deadline = 0;                     // millis() by which the move must be over
};
static AxisState ax[AXES];
static const int STEP_PIN[3] = {pins::X_STEP, pins::YL_STEP, pins::YR_STEP};
static const int DIR_PIN[3] = {pins::X_DIR, pins::YL_DIR, pins::YR_DIR};
static DRAM_ATTR uint32_t stepBits[8];       // GPIO bits for each combination of motors
static bool invert[3];
static float homeSpeed = 5;
static bool on = false;
static volatile bool needHead = false;
static volatile uint8_t farNow = 0;

static_assert(pins::HOME_YL == pins::HOME_X + 1 && pins::HOME_YR == pins::HOME_X + 2, "home switch pins must be in a row");
static_assert(pins::ESTOP >= 32 && pins::HEAD_OK < 32 && pins::YR_STEP < 32, "check the port registers below");

// One step. Whole numbers only.
static bool IRAM_ATTR onStep(gptimer_handle_t t, const gptimer_alarm_event_data_t *e, void *ctx) {
  AxisState &a = *(AxisState *)ctx;
  // Three reads a fraction of a us apart: a level counts only when all agree, so motor noise does not stop a print.
  uint32_t i1 = GPIO.in, h1 = GPIO.in1.val, i2 = GPIO.in, h2 = GPIO.in1.val, i3 = GPIO.in, h3 = GPIO.in1.val;
  uint32_t high = i1 & i2 & i3, low = ~(i1 | i2 | i3);
  bool dead = false;
  if (h1 & h2 & h3 & (1u << (pins::ESTOP - 32))) { a.cause = C_ESTOP; dead = true; }
  else if (a.cause == C_NONE) {
    if (needHead && (low & (1u << pins::HEAD_OK))) { a.cause = C_HEAD; a.prof.stop(); }
    else if (a.ask) { a.cause = a.ask; a.prof.stop(); }
  }
  if (a.dir < 0 && !dead) {                                   // going away from a pressed switch is always allowed
    uint8_t hit = (uint8_t)(high >> pins::HOME_X) & a.mask & (uint8_t)~a.hits;
    if (hit) {
      a.hits |= hit;
      if (a.mode == NORMAL) {
        if (a.cause == C_NONE) a.cause = C_SWITCH;
        a.prof.stop();
      } else if (a.mask & ~a.hits) {                          // one side of the gantry is home: the other goes on alone
        a.mask &= ~hit;
        a.prof.limit(a.skewSteps);
      } else if (a.mode == SEEK_EXACT) {
        dead = true;
      } else {
        a.prof.stop();
      }
    }
  }
  if (dead) {
    a.prof.kill();
    gptimer_stop(t);
    a.run = false;
    return false;
  }
  uint32_t bits = stepBits[a.mask];
  GPIO.out_w1ts = bits;
  a.pos += a.dir;
  uint32_t ticks = a.prof.next();
  if (ticks) {
    a.alarm += ticks;
    if (a.alarm < e->count_value + ticks / 2) a.alarm = e->count_value + ticks;     // held up: carry on from here, no burst
    gptimer_alarm_config_t next = {};
    next.alarm_count = a.alarm;
    gptimer_set_alarm_action(t, &next);
  } else {
    gptimer_stop(t);
  }
  GPIO.out_w1tc = bits;                                       // well over the driver's 0.1 us minimum by now
  if (!ticks) a.run = false;
  return false;
}

// ---------------- setup ----------------
void begin() {
  pinMode(pins::DRV_EN, OUTPUT);
  digitalWrite(pins::DRV_EN, HIGH);
  for (int i = 0; i < 3; i++) {
    pinMode(STEP_PIN[i], OUTPUT); digitalWrite(STEP_PIN[i], LOW);
    pinMode(DIR_PIN[i], OUTPUT);  digitalWrite(DIR_PIN[i], LOW);
    pinMode(pins::HOME_X + i, INPUT);                         // pull-ups are on the board
  }
  for (int p : {pins::DIAG_X, pins::DIAG_YL, pins::DIAG_YR}) pinMode(p, INPUT_PULLDOWN);
  pinMode(pins::ESTOP, INPUT);
  pinMode(pins::HEAD_OK, INPUT);
  for (int m = 0; m < 8; m++) { stepBits[m] = 0; for (int i = 0; i < 3; i++) if (m & (1 << i)) stepBits[m] |= 1u << STEP_PIN[i]; }
  ax[X].name = "X"; ax[X].motors = M_X;
  ax[Y].name = "Y"; ax[Y].motors = M_YL | M_YR;
  for (AxisState &a : ax) {
    gptimer_config_t c = {};
    c.clk_src = GPTIMER_CLK_SRC_DEFAULT;
    c.direction = GPTIMER_COUNT_UP;
    c.resolution_hz = StepProfile::TICK_HZ;
    c.intr_priority = 3;
    gptimer_event_callbacks_t cb = {};
    cb.on_alarm = onStep;
    if (gptimer_new_timer(&c, &a.timer) != ESP_OK || gptimer_register_event_callbacks(a.timer, &cb, &a) != ESP_OK ||
        gptimer_enable(a.timer) != ESP_OK) {
      a.timer = nullptr;
      Serial.printf("motion: no hardware timer for %s\n", a.name);
    }
  }
}

void configure(const Settings &s) {
  AxisState old[AXES] = {ax[X], ax[Y]};
  bool oldInv[3] = {invert[0], invert[1], invert[2]};
  invert[0] = s.invertX; invert[1] = s.invertYL; invert[2] = s.invertYR;
  ax[X].stepsPerMm = s.stepsPerMmX; ax[X].speed = s.speedX; ax[X].accel = s.accelX; ax[X].travel = s.travelX;
  ax[Y].stepsPerMm = s.stepsPerMmY; ax[Y].speed = s.speedY; ax[Y].accel = s.accelY; ax[Y].travel = s.travelY;
  homeSpeed = s.homeSpeed;
  for (AxisState &a : ax) a.skewSteps = (uint32_t)(SKEW_MM * a.stepsPerMm);
  if (old[X].stepsPerMm != ax[X].stepsPerMm || old[Y].stepsPerMm != ax[Y].stepsPerMm || memcmp(oldInv, invert, sizeof invert)) unhome();
}

void unhome() { ax[X].homed = ax[Y].homed = false; }
void enable(bool e) {
  if (e && estop()) return;
  digitalWrite(pins::DRV_EN, e ? LOW : HIGH);
  if (e && !on) delay(150);                                   // let the drivers settle at standstill before the first step
  on = e;
  if (!e) unhome();                                           // a motor without current can be pushed anywhere
}
bool enabled() { return on; }
bool homed(Axis a) { return ax[a].homed; }
float position(Axis a) { return ax[a].pos / ax[a].stepsPerMm; }
float travel(Axis a) { return ax[a].travel; }

static bool steadyHigh(int pin) {
  for (int i = 0; i < 5; i++) { if (!digitalRead(pin)) return false; delayMicroseconds(2); }
  return true;
}
uint8_t homeSwitches() {
  uint8_t m = 0;
  for (int i = 0; i < 3; i++) if (steadyHigh(pins::HOME_X + i)) m |= 1 << i;
  return m;
}
bool estop() { return steadyHigh(pins::ESTOP); }
bool headOk() { return digitalRead(pins::HEAD_OK); }
void watchHead(bool w) { needHead = w; }

void farSwitches(uint8_t motors) {
  farNow = motors;
  for (AxisState &a : ax) if (a.run && a.dir > 0 && (motors & a.motors)) a.ask = C_FAR;
}
void poll() {
  if (on && estop()) enable(false);
}

// ---------------- moves ----------------
static std::string startSteps(AxisState &a, int32_t steps, float mmS, Mode mode) {
  if (!a.timer) return "no hardware timer";
  if (a.run) return std::string(a.name) + " is still moving";
  if (!steps) { a.cause = C_NONE; return ""; }
  if (estop()) return "EMERGENCY STOP is pressed (or unplugged)";
  if (!on) enable(true);
  a.dir = steps > 0 ? 1 : -1;
  for (int i = 0; i < 3; i++) if (a.motors & (1 << i)) digitalWrite(DIR_PIN[i], ((steps > 0) != invert[i]) ? HIGH : LOW);
  float v = min(mmS * a.stepsPerMm, MAX_STEPS_S), acc = a.accel * a.stepsPerMm;
  uint32_t n = (uint32_t)abs(steps);
  a.mask = a.motors; a.hits = 0; a.cause = C_NONE; a.ask = C_NONE; a.mode = mode;
  a.prof.start(n, v, acc);
  a.deadline = millis() + (uint32_t)((n / v + 2 * v / acc) * 1500) + 1000;
  a.alarm = a.prof.next() + StepProfile::TICK_HZ / 50000;     // + 20 us for DIR to settle
  gptimer_set_raw_count(a.timer, 0);
  gptimer_alarm_config_t al = {};
  al.alarm_count = a.alarm;
  gptimer_set_alarm_action(a.timer, &al);
  a.run = true;
  if (a.dir > 0 && (farNow & a.motors)) a.ask = C_FAR;
  if (gptimer_start(a.timer) != ESP_OK) { a.run = false; return "step timer did not start"; }
  return "";
}

std::string start(Axis i, float mm, float speed) {
  AxisState &a = ax[i];
  if (!a.homed) return std::string(a.name) + " is not homed";
  if (mm < 0 || (a.travel > 0 && mm > a.travel))
    return std::string(a.name) + " cannot go to " + String(mm, 1).c_str() + " mm (travel is " + String(a.travel, 1).c_str() + ")";
  return startSteps(a, lroundf(mm * a.stepsPerMm) - a.pos, speed > 0 ? min(speed, a.speed) : a.speed, NORMAL);
}

bool moving(Axis a) { return ax[a].run; }

static std::string causeText(AxisState &a) {
  std::string n = a.name;
  switch (a.cause) {
    case C_SWITCH: a.homed = false; return n + " hit its home switch: the position was wrong, or the switch is broken";
    case C_FAR:    a.homed = false; return n + " hit its far-end switch";
    case C_ESTOP:  enable(false);   return "EMERGENCY STOP";
    case C_HEAD:   return "the printhead dropped HEAD_OK";
    case C_ASKED:  return "stopped";
    default:       return "";
  }
}

// Waits for the axes, without judging how they ended.
static const char *settle(Check check) {
  const char *why = nullptr;
  while (ax[X].run || ax[Y].run) {
    if (!why && check) why = check();
    for (AxisState &a : ax) {
      if (!a.run) continue;
      if (why) a.ask = C_ASKED;
      if ((int32_t)(millis() - a.deadline) > 0) {             // cannot happen unless the timer itself failed
        gptimer_stop(a.timer);
        a.run = false; a.homed = false;
        why = "a move did not finish in time";
      }
    }
    vTaskDelay(1);
  }
  return why;
}

std::string wait(Check check) {
  const char *why = settle(check);
  std::string x = causeText(ax[X]), y = causeText(ax[Y]);
  for (AxisState &a : ax) a.cause = C_NONE;
  if (why) return why;
  return x.size() ? x : y;
}

std::string moveTo(Axis a, float mm, Check check, float speed) {
  std::string e = start(a, mm, speed);
  return e.size() ? e : wait(check);
}

static std::string relative(AxisState &a, float mm, float speed, Check check) {
  std::string e = startSteps(a, lroundf(mm * a.stepsPerMm), speed, NORMAL);
  return e.size() ? e : wait(check);
}

static std::string switchNames(uint8_t m) {
  std::string s;
  const char *n[] = {"X", "YL", "YR"};
  for (int i = 0; i < 3; i++) if (m & (1 << i)) s += (s.empty() ? "" : " and ") + std::string(n[i]);
  return s;
}

static std::string seek(AxisState &a, float mm, float speed, Mode mode, Check check) {
  std::string e = startSteps(a, -lroundf(mm * a.stepsPerMm), speed, mode);
  if (e.size()) return e;
  const char *why = settle(check);
  e = causeText(a);
  a.cause = C_NONE;
  if (why) return why;
  if (e.size()) return e;
  uint8_t missing = a.motors & ~a.hits;
  if (missing) return switchNames(missing) + " home switch not found" + (a.hits ? " near the other one: gantry crooked, or switch stuck" : "");
  return "";
}

std::string home(Axis i, Check check) {
  AxisState &a = ax[i];
  a.homed = false;
  std::string e;
  if (homeSwitches() & a.motors) {                            // already on a switch: step off it first
    if ((e = relative(a, 5, homeSpeed, check)).size()) return e;
    uint8_t stuck = homeSwitches() & a.motors;
    if (stuck) return switchNames(stuck) + " home switch stays pressed: unplugged, broken or stuck";
  }
  if ((e = seek(a, a.travel > 0 ? a.travel + 20 : 1000, homeSpeed, SEEK, check)).size()) return e;
  if ((e = relative(a, 2, homeSpeed, check)).size()) return e;
  uint8_t stuck = homeSwitches() & a.motors;
  if (stuck) return switchNames(stuck) + " home switch did not open again";
  if ((e = seek(a, 4, FINE_MM_S, SEEK_EXACT, check)).size()) return e;
  if ((e = relative(a, CLEAR_MM, homeSpeed, check)).size()) return e;
  a.pos = 0;
  a.homed = true;
  return "";
}

std::string measure(Axis i, float &mm, Check check) {
  AxisState &a = ax[i];
  if (!a.homed) return std::string(a.name) + " is not homed";
  std::string e = startSteps(a, lroundf(2000 * a.stepsPerMm) - a.pos, homeSpeed, NORMAL);
  if (e.size()) return e;
  const char *why = settle(check);
  uint8_t c = a.cause;
  if (why) { a.cause = C_NONE; return why; }
  if (c != C_FAR) { e = causeText(a); a.cause = C_NONE; return e.size() ? e : std::string(a.name) + ": far-end switch not found"; }
  a.cause = C_NONE;
  mm = floorf(position(i) - 2);                               // stay 2 mm clear of the switch
  if (mm < 10) return std::string(a.name) + ": far-end switch was already pressed";
  a.travel = mm;
  return moveTo(i, mm, check);
}

}  // namespace motion
