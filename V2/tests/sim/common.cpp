// common.cpp - clock, cable and timers for both simulated boards.
#include <Arduino.h>
#include <fcntl.h>
#include <sys/mman.h>
#include <unistd.h>
#include <new>
#include "world.h"

World *world;
thread_local SimTask *thisTask = new SimTask;
HardwareSerial Serial(-1), Serial0(0);
extern const bool IS_HEAD;
static const int64_t t0 = nowUs();
static bool verbose = getenv("SIM_VERBOSE");

World *openWorld(const char *path) {
  int fd = open(path, O_RDWR);
  return (World *)mmap(nullptr, sizeof(World), PROT_READ | PROT_WRITE, MAP_SHARED, fd, 0);
}
uint32_t micros() { return (uint32_t)(nowUs() - t0); }
uint32_t millis() { return (uint32_t)((nowUs() - t0) / 1000); }
void delay(uint32_t ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }
void delayMicroseconds(uint32_t us) { int64_t e = nowUs() + us; while (nowUs() < e) {} }

static Pipe &rxPipe() { return IS_HEAD ? world->toHead : world->toMain; }
static Pipe &txPipe() { return IS_HEAD ? world->toMain : world->toHead; }
int HardwareSerial::available() { return port ? 0 : (int)(rxPipe().in - rxPipe().out); }
int HardwareSerial::read() { Pipe &p = rxPipe(); if (p.in == p.out) return -1; uint8_t c = p.d[p.out & 0xFFFF]; p.out++; return c; }
size_t HardwareSerial::write(uint8_t c) {
  if (port) { if (verbose) { static bool nl = true; if (nl) ::printf("%s%7.3f ", IS_HEAD ? "        head " : "main ", millis() / 1000.0); fputc(c, stdout); nl = c == '\n'; if (nl) fflush(stdout); } return 1; }
  static std::mutex m;
  static unsigned seed = 12345;
  std::lock_guard<std::mutex> l(m);
  if (!world->cable) return 1;
  if (rand_r(&seed) % 1000000 < world->noisePerMillion) c ^= 1 << (rand_r(&seed) % 8);
  Pipe &p = txPipe();
  p.d[p.in & 0xFFFF] = c; p.in++;
  return 1;
}
