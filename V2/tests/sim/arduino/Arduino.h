// Arduino.h - just enough Arduino, FreeRTOS and ESP-IDF on a PC to run the firmware's own source files unchanged.
#pragma once
#include <stdint.h>
#include <stddef.h>
#include <string.h>
#include <strings.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <math.h>
#include <algorithm>
#include <condition_variable>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#define HIGH 1
#define LOW 0
#define INPUT 1
#define OUTPUT 3
#define INPUT_PULLUP 5
#define INPUT_PULLDOWN 9
#define IRAM_ATTR
#define DRAM_ATTR
#define PROGMEM
#define SERIAL_8N1 0
#define ADC_6db 2
using std::max; using std::min; using std::isnan;
template <class T, class A, class B> T constrain(T v, A lo, B hi) { return v < lo ? lo : v > hi ? hi : v; }

class String {
public:
  std::string s;
  String() {}
  String(const char *c) : s(c ? c : "") {}
  String(const std::string &c) : s(c) {}
  explicit String(char c) : s(1, c) {}
  explicit String(int v) : s(std::to_string(v)) {}
  explicit String(unsigned v) : s(std::to_string(v)) {}
  explicit String(long v) : s(std::to_string(v)) {}
  explicit String(unsigned long v) : s(std::to_string(v)) {}
  explicit String(double v, int d = 2) { char b[40]; snprintf(b, sizeof b, "%.*f", d, v); s = b; }
  const char *c_str() const { return s.c_str(); }
  size_t length() const { return s.size(); }
  char operator[](size_t i) const { return s[i]; }
  int indexOf(char c, int from = 0) const { size_t p = s.find(c, from); return p == std::string::npos ? -1 : (int)p; }
  String substring(int a) const { return s.substr(a); }
  String substring(int a, int b) const { return s.substr(a, b - a); }
  void trim() { while (s.size() && isspace(s.back())) s.pop_back(); size_t i = 0; while (i < s.size() && isspace(s[i])) i++; s.erase(0, i); }
  long toInt() const { return atol(s.c_str()); }
  String &operator+=(const String &o) { s += o.s; return *this; }
  String &operator+=(char c) { s += c; return *this; }
  bool operator==(const String &o) const { return s == o.s; }
};
inline String operator+(const String &a, const String &b) { return a.s + b.s; }

class Print {
public:
  virtual ~Print() {}
  virtual size_t write(uint8_t c) = 0;
  virtual size_t write(const uint8_t *b, size_t n) { for (size_t i = 0; i < n; i++) write(b[i]); return n; }
  size_t print(const String &s) { return write((const uint8_t *)s.c_str(), s.length()); }
  size_t println(const String &s = "") { print(s); return write((uint8_t)'\n'); }
  __attribute__((format(printf, 2, 3))) int printf(const char *f, ...) {
    char b[1024]; va_list a; va_start(a, f); int n = vsnprintf(b, sizeof b, f, a); va_end(a);
    write((const uint8_t *)b, strlen(b)); return n;
  }
};
class HardwareSerial : public Print {
public:
  int port; explicit HardwareSerial(int p) : port(p) {}
  void begin(uint32_t, int = 0, int = 0, int = 0) {}
  void setRxBufferSize(size_t) {}
  int available(); int read();
  size_t write(uint8_t c) override;
  using Print::write;
};
extern HardwareSerial Serial, Serial0;

uint32_t millis(); uint32_t micros(); void delay(uint32_t ms); void delayMicroseconds(uint32_t us);
void pinMode(int, int); void digitalWrite(int, int); int digitalRead(int);
void analogReadResolution(int); void analogSetPinAttenuation(int, int); uint16_t analogReadMilliVolts(int);

// FreeRTOS
typedef int BaseType_t; typedef unsigned TickType_t;
#define pdTRUE 1
#define pdFALSE 0
#define portMAX_DELAY 0xFFFFFFFFu
#define pdMS_TO_TICKS(x) (x)
struct SimTask { std::mutex m; std::condition_variable c; int n = 0; };
typedef SimTask *TaskHandle_t; typedef std::recursive_mutex *SemaphoreHandle_t;
inline SemaphoreHandle_t xSemaphoreCreateMutex() { return new std::recursive_mutex; }
inline void xSemaphoreTake(SemaphoreHandle_t s, unsigned) { s->lock(); }
inline void xSemaphoreGive(SemaphoreHandle_t s) { s->unlock(); }
extern thread_local SimTask *thisTask;
inline void xTaskCreatePinnedToCore(void (*f)(void *), const char *, int, void *a, int, TaskHandle_t *h, int) {
  SimTask *t = new SimTask; if (h) *h = t;
  std::thread([=] { thisTask = t; f(a); }).detach();
}
inline void vTaskDelay(unsigned t) { delay(t); }
inline void xTaskNotifyGive(TaskHandle_t t) { std::lock_guard<std::mutex> l(t->m); t->n++; t->c.notify_one(); }
inline void ulTaskNotifyTake(int, unsigned ms) {
  std::unique_lock<std::mutex> l(thisTask->m);
  thisTask->c.wait_for(l, std::chrono::milliseconds(ms), [] { return thisTask->n > 0; }); thisTask->n = 0;
}
