/*
  PrintHead - V2 printhead firmware (UV printer): 4 LED channels, Z axis, CR Touch, link to the main board
  Board: ESP32S3 Dev Module, Flash 8MB, Partition "8M with spiffs", PSRAM "QSPI PSRAM" (N8R2), USB CDC On Boot: Enabled.
  Arduino-ESP32 core 3.3.8. Serial Monitor 115200, line ending "Newline".

  This is the HeadSelfCheck bench firmware carried over, with the printing side finished; every bench command and
  check still works. See V2/LESSONS.md for what changed and why. The main board drives it over RS-485 (HeadProtocol).

  On power-up it runs the DARK check: everything that can be tested without lighting an LED, because paper may be
  loaded. The quick and full checks (q, a) do light the LEDs: take the paper out first.
  HEAD_OK stays low until the boot check is over, and whenever a fault is latched.
  Only the full check (a) moves Z any distance: z_motion goes 800 microsteps (1/4 rev) up and back.
  NeoPixel: blue = running, green = pass, amber = warnings, red = fail.

  Commands:
    a                 full check (about 30 s), lights the LEDs
    q                 quick check, lights the LEDs briefly
    b                 dark check, as run at boot
    r <id>            run one check (l lists the ids)
    l                 list checks
    c <vf> <ohms> <V> describe the load: c 0 5 5.4 for 5 ohm resistors, c 3.8 0.3 5.5 for the LEDs
    s                 I2C scan
    p                 read the four wipers
    w <ch> <code>     set wiper 1-4 to 0-256 (256 = 1.0 A)
    f <ch> <ms>       fire one channel (max 2000 ms) and report its current
    A [ms] [code]     fire ALL channels together (default 300 ms, current setpoints as they are;
                      give a code 0-256 to set all four first) and report each channel + total
    m                 read SENSE on all channels now
    x                 everything off (LEDs and Z)
    z <usteps> [speed]  jog Z (+/-), speed in microsteps/s (default 1600); stops at Z-max going +
    k <0|1>           Z driver off / on (holding torque)
    e                 watch the Z-max switch and probe input for 10 s
    d                 dump the Z driver's main registers
    C d | s | r | t   CR Touch: deploy, stow, release alarm, self-test (pin cycles by itself)
    HELP              head commands the main board uses: HOME, PROBE, MOVE, PARK, LOAD/FIRE/PRINT, CURRENT, CAL,
                      CONFIG, SELFTEST, CLEAR, ABORT (same handlers as the RS-485 link)
    F                 print every state flag: LEDs, temperatures, Z driver registers decoded, Z-max, CR Touch,
                      and what (if anything) blocks a Z move in each direction
    W <ssid> <pass>   Wi-Fi network for the web console (W - = own access point "CyanoHead"); W alone shows the address
    N [seconds]       Wi-Fi signal test: min/avg/max over 10 s (or as given) + nearby networks per channel
    R                 reset latched state: LEDs off, TMC GSTAT cleared and reconfigured, CR Touch alarm released + stowed
    C p               CR Touch trigger test: deploys, waits 15 s for you to push the pin up, then stows
*/
#include <Wire.h>
#include "HeadBoard.h"
#include "LedDriver.h"
#include "SelfCheck.h"
#include "ZAxis.h"
#include "CrTouch.h"
#include "Status.h"
#include "WebConsole.h"
#include "HeadProtocol.h"

LedDriver driver;
ZAxis zAxis;
CrTouch probe;
HeadState head{driver, zAxis, probe, Wire};
SelfCheck selfCheck(driver, zAxis, Wire, con);   // all output goes to USB serial AND the web console
CheckSummary lastCheck;

static void status(uint8_t r, uint8_t g, uint8_t b) { rgbLedWrite(pins::NEOPIXEL, r, g, b); }   // core 2.x: neopixelWrite

static void showResult(Result r) {
  switch (r) {
    case Result::Pass: status(0, 40, 0); break;
    case Result::Warn: status(40, 20, 0); break;
    case Result::Fail: status(50, 0, 0); break;
    default:           status(10, 10, 10); break;
  }
}

enum { FULL, QUICK, DARK };
static Result run(int k) {
  status(0, 0, 40);
  Result r = k == DARK ? selfCheck.runDark() : selfCheck.runAll(k == QUICK);
  headlink::unhome();                       // the checks step Z and switch its driver off
  showResult(r);
  lastCheck.pass = selfCheck.passes; lastCheck.warn = selfCheck.warns;
  lastCheck.fail = selfCheck.fails; lastCheck.skip = selfCheck.skips;
  lastCheck.worst = resultName(r);
  lastCheck.when = String(k == DARK ? "dark" : k == QUICK ? "quick" : "full") + " check at " + String((unsigned long)(millis() / 1000)) + " s uptime";
  return r;
}

static void i2cScan() {
  con.println("I2C scan (expect 0x2C pot, 0x4C fan controller, 0x48 TMP75 if the LED board is on J10):");
  int found = 0;
  for (uint8_t a = 1; a < 127; a++) {
    Wire.beginTransmission(a);
    if (Wire.endTransmission() == 0) { con.printf("  0x%02X\n", a); found++; }
  }
  if (!found) con.println("  nothing - check 3.3 V and the SDA/SCL pull-ups R18/R19");
}

void setup() {
  driver.begin(Wire);                       // gates and LED_EN low before anything else
  pinMode(pins::HEAD_OK, OUTPUT);
  digitalWrite(pins::HEAD_OK, LOW);         // not ready yet
  pinMode(pins::Z_EN, OUTPUT);
  digitalWrite(pins::Z_EN, HIGH);           // Z driver off
  pinMode(pins::TMP_ALERT, INPUT);
  probe.begin();                           // CR Touch: servo PWM on GPIO 47, output on GPIO 21
  selfCheck.setProbe(&probe);
  status(0, 0, 40);
  Serial.begin(115200);
  Wire.begin(pins::SDA, pins::SCL, 400000);
  delay(1500);                              // let USB serial attach
  con.println("\nV2 printhead firmware, built " __DATE__ " " __TIME__ ". Type HELP for head commands, l for checks.");
  selfCheck.setLoad({3.8f, 0.3f, 5.5f});    // the real LEDs; on the bench with 5 ohm resistors: c 0 5 5.4
  zAxis.cfg.microsteps = 16;
  zAxis.cfg.endstopActiveLow = false;      // normally-closed Z-max switch: open (pressed) = high
  if (zAxis.begin()) { zAxis.configure(); con.printf("Z driver at UART address %d\n", zAxis.address()); }
  else con.println("Z driver not answering on UART");
  web::begin(head, lastCheck);
  web::setBusy(true, "b (boot)");
  run(DARK);
  web::setBusy(false);
  headlink::begin(driver, zAxis, probe, selfCheck, lastCheck, Wire);   // link to the main board; raises HEAD_OK if all is well
}

static void runCommand(String line, char src);

void loop() {
  headlink::poll();
  web::poll();
  String line;
  char src = 'U';
  if (Serial.available()) line = Serial.readStringUntil('\n');
  else if (web::nextCommand(line)) src = 'W';
  else return;
  line.trim();
  if (!line.length()) return;
  con.printf("> %s\n", line.c_str());
  web::setBusy(true, line);
  runCommand(line, src);
  web::setBusy(false);
}

static void runCommand(String line, char src) {
  if (headlink::isWord(line)) { headlink::text(line, con, src); return; }   // HOME, PROBE, PRINT, CAL ... (HELP lists them)
  char c = line.charAt(0);
  String rest = line.substring(1);
  rest.trim();
  int a = 0, b = 0;
  sscanf(rest.c_str(), "%d %d", &a, &b);

  switch (c) {
    case 'a': run(FULL); break;
    case 'q': run(QUICK); break;
    case 'b': run(DARK); break;
    case 'r': status(0, 0, 40); showResult(selfCheck.runOne(rest.c_str())); headlink::unhome(); break;
    case 'l': selfCheck.list(); break;
    case 'c': {
      float vf, ohms, v;
      if (sscanf(rest.c_str(), "%f %f %f", &vf, &ohms, &v) == 3) {
        selfCheck.setLoad({vf, ohms, v});
        con.printf("load: Vf %.2f V + %.2f ohm at %.2f V -> reachable %.3f A\n", vf, ohms, v, selfCheck.maxReachableAmps());
      } else con.println("usage: c <vf> <ohms> <supply V>");
      break;
    }
    case 's': i2cScan(); break;
    case 'p': for (int ch = 0; ch < LED_CHANNELS; ch++) con.printf("W%d=%d  ", ch + 1, driver.readCode(ch)); con.println(); break;
    case 'w':
      if (a >= 1 && a <= LED_CHANNELS) { driver.setCode(a - 1, b); con.printf("W%d = %d (%.3f A)\n", a, driver.readCode(a - 1), LedDriver::codeToAmps(b)); }
      break;
    case 'f':
      if (a >= 1 && a <= LED_CHANNELS) {
        uint32_t ms = constrain(b, 1, 2000);
        driver.enable(true);
        driver.gate(a - 1, true);
        delay(ms / 2);
        float amps = driver.senseAmps(a - 1, 48);
        delay(ms - ms / 2);
        driver.allOff();
        con.printf("CH%d %lu ms: %.3f A\n", a, (unsigned long)ms, amps);
      }
      break;
    case 'A': {
      uint32_t ms = a > 0 ? (uint32_t)a : 300;
      int n = sscanf(rest.c_str(), "%d %d", &a, &b);
      if (n == 2) for (int ch = 0; ch < LED_CHANNELS; ch++) driver.setCode(ch, constrain(b, 0, 256));
      float set[LED_CHANNELS];
      for (int ch = 0; ch < LED_CHANNELS; ch++) { int c = driver.readCode(ch); set[ch] = c < 0 ? NAN : LedDriver::codeToAmps(c); }
      LedDriver::AllResult r = driver.fireAll(ms);
      con.printf("All channels, %lu ms:\n  ch    set A   early A  late A   droop\n", (unsigned long)r.ms);
      float lo = 1e9, hi = 0;
      for (int ch = 0; ch < LED_CHANNELS; ch++) {
        float droop = r.early[ch] > 0.01f ? (r.early[ch] - r.late[ch]) / r.early[ch] * 100 : 0;
        con.printf("  CH%d  %.3f   %.3f    %.3f   %+.1f %%\n", ch + 1, set[ch], r.early[ch], r.late[ch], -droop);
        lo = fminf(lo, r.late[ch]); hi = fmaxf(hi, r.late[ch]);
      }
      con.printf("  total %.3f A from the LED supply; spread between channels %.3f A (%.1f %%)\n",
                    r.total, hi - lo, hi > 0.01f ? (hi - lo) / hi * 100 : 0);
      break;
    }
    case 'm': for (int ch = 0; ch < LED_CHANNELS; ch++) con.printf("CH%d %.3f A  ", ch + 1, driver.senseAmps(ch)); con.println(); break;
    case 'x': driver.allOff(); zAxis.enable(false); headlink::unhome(); con.println("all off"); break;
    case 'z': {
      long n = 0; float sp = 1600;
      sscanf(rest.c_str(), "%ld %f", &n, &sp);
      if (!n) { con.println("usage: z <microsteps> [microsteps/s]"); break; }
      if (sp < 50) sp = 50;
      if (sp > 20000) sp = 20000;
      int dir = n > 0 ? 1 : -1;
      String why = zBlocker(head, dir);
      if (why.length()) { con.printf("not moving: %s\n", why.c_str()); break; }
      bool wasOn = zAxis.enabled();
      if (!wasOn) zAxis.enable(true);
      uint32_t m0 = 0, m1 = 0;
      bool haveM = zAxis.readReg(tmc::MSCNT, m0);
      long done = 0, chunk = 32;
      while (done < labs(n)) {
        why = zBlocker(head, dir, false);          // switches only between chunks: fast
        if (why.length()) { con.printf("stopped: %s\n", why.c_str()); break; }
        long k = labs(n) - done < chunk ? labs(n) - done : chunk;
        zAxis.move(dir * k, sp, 1e9f, sp);
        done += k;
      }
      con.printf("moved %ld microsteps (position %ld)\n", dir * done, zAxis.position);
      if (done && haveM && zAxis.readReg(tmc::MSCNT, m1) && m1 == m0 && (done % (4 * zAxis.cfg.microsteps)) != 0)
        con.println("  but the driver's step counter did not change: STEP not reaching it, or power stage off - try F");
      if (!wasOn) zAxis.enable(false);
      break;
    }
    case 'W': {   // W <ssid> <password>  join a network (applies after reset);  W -  forget it, use the access point
      if (!rest.length()) { con.printf("web console at http://%s\n  usage: W <ssid> <password>   or   W -\n", web::address().c_str()); break; }
      String ssid = rest, pass = "";
      int sp = rest.indexOf(' ');
      if (sp > 0) { ssid = rest.substring(0, sp); pass = rest.substring(sp + 1); }
      if (ssid == "-") { ssid = ""; pass = ""; }
      web::saveWifi(ssid, pass);
      if (ssid.length()) con.printf("saved: join \"%s\" - press reset (or power-cycle) to apply\n", ssid.c_str());
      else con.println("saved: use the CyanoHead access point - press reset to apply");
      break;
    }
    case 'N': { long secs = 10; sscanf(rest.c_str(), "%ld", &secs); web::wifiReport(con, constrain(secs, 2L, 120L)); break; }
    case 'F': printFlags(head, con); break;
    case 'R': resetFlags(head, con); break;
    case 'k': zAxis.enable(a != 0); if (!a) headlink::unhome(); con.printf("Z driver %s\n", a ? "ON (holding)" : "off"); break;
    case 'e': {
      // Prints each settled change (level steady for 5 ms) and how many contact bounces led up to it.
      con.println("watching Z-max and probe for 10 s - press the switch / touch the probe pin");
      int stableZ = digitalRead(pins::Z_MAX), lastZ = stableZ, lp = -1, bounces = 0;
      uint32_t t0 = millis(), changedAt = micros();
      while (millis() - t0 < 10000) {
        web::poll();
        int z = digitalRead(pins::Z_MAX), p = digitalRead(pins::PROBE_IN);
        if (z != lastZ) { lastZ = z; changedAt = micros(); bounces++; }
        if (bounces >= 50) {   // never settles: not bounce, the input is floating or picking up noise
          con.printf("  %5lu ms  Z-max UNSTABLE: 50 edges without 5 ms of steady level (input floating? R10 pull-up)\n",
                        (unsigned long)(millis() - t0));
          bounces = 0;
          delay(200);
        }
        if (z != stableZ && micros() - changedAt > 5000) {
          stableZ = z;
          con.printf("  %5lu ms  Z-max %s (%s), %d bounce edge%s\n", (unsigned long)(millis() - t0), z ? "high" : "low",
                        zAxis.endstopHit() ? "triggered" : "open", bounces, bounces == 1 ? "" : "s");
          bounces = 0;
        }
        if (p != lp) { con.printf("  %5lu ms  probe %s\n", (unsigned long)(millis() - t0), p ? "high" : "low"); lp = p; }
      }
      break;
    }
    case 'C': {
      char sc = rest.length() ? rest.charAt(0) : '?';
      switch (sc) {
        case 'd': probe.command(CrTouch::DEPLOY); con.printf("deploy, output %s\n", probe.outputHigh() ? "HIGH (alarm?)" : "low"); break;
        case 's': probe.command(CrTouch::STOW); con.printf("stow, output %s\n", probe.outputHigh() ? "HIGH (alarm?)" : "low"); break;
        case 'r': probe.command(CrTouch::ALARM_RELEASE); con.printf("alarm release, output %s\n", probe.outputHigh() ? "HIGH" : "low"); break;
        case 't': probe.command(CrTouch::SELF_TEST, 100); con.println("self-test running: the pin cycles about 10 times; send C s when it stops"); break;
        case 'p': {
          probe.command(CrTouch::ALARM_RELEASE);
          probe.command(CrTouch::DEPLOY);
          if (probe.outputHigh()) { con.println("probe in alarm after deploy - pin blocked?"); probe.command(CrTouch::ALARM_RELEASE); break; }
          con.println("pin is down: push it up with a finger within 15 s");
          uint32_t at, hiUs;
          if (probe.waitTrigger(15000, at, hiUs)) con.printf("TRIGGERED after %lu ms, output high for %lu us\n", (unsigned long)at, (unsigned long)hiUs);
          else con.println("no trigger seen in 15 s");
          probe.command(CrTouch::STOW);
          break;
        }
        default: con.println("usage: C d | s | r | t | p");
      }
      break;
    }
    case 'd': {
      const struct { uint8_t reg; const char *name; } regs[] = {
        {tmc::GCONF, "GCONF"}, {tmc::GSTAT, "GSTAT"}, {tmc::IFCNT, "IFCNT"}, {tmc::IOIN, "IOIN"},
        {tmc::TSTEP, "TSTEP"}, {tmc::MSCNT, "MSCNT"}, {tmc::CHOPCONF, "CHOPCONF"}, {tmc::DRV_STATUS, "DRV_STATUS"}};
      if (!zAxis.found()) { con.println("Z driver not found"); break; }
      for (auto &r : regs) {
        uint32_t v;
        if (zAxis.readReg(r.reg, v)) con.printf("  %-10s 0x%08lX\n", r.name, (unsigned long)v);
        else con.printf("  %-10s read failed\n", r.name);
      }
      break;
    }
    default: con.println("? (type l, a or q)");
  }
}
