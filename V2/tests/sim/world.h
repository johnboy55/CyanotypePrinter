// world.h - what the two simulated boards share: the cable, and the machine they are bolted to. Lives in shared memory,
// because the boards run as two processes (both sketches use the same names for different things).
#pragma once
#include <stdint.h>
#include <atomic>
#include <chrono>

struct Pipe { std::atomic<uint32_t> in{0}, out{0}; uint8_t d[1 << 16]; };
struct Flash { double x, y, gap; int led; uint32_t us; bool moved; };

// Play in the screws: a part that is pushed the other way stands still for this long first. The firmware has to hide it.
constexpr double PLAY_XY = 0.10, PLAY_Z = 0.06;         // mm
inline double follow(double part, double motor, double play) { return part > motor ? motor : part < motor - play ? motor - play : part; }

struct World {
  Pipe toHead, toMain;
  std::atomic<int> cable{1}, noisePerMillion{0}, headOk{0}, estop{0}, over{0}, rebootHead{0};
  std::atomic<double> x{12}, y{20};                     // mm from the home switches, moved by the main board's step pins
  std::atomic<double> tiltX{0.004}, tiltY{-0.006};      // the paper is not level
  std::atomic<double> probeDx{0}, probeDy{0}, ledC{25};
  std::atomic<int> lit{0};                              // LEDs on right now, one bit each
  std::atomic<int64_t> darkAt{0};                       // when the last one went out
  std::atomic<double> minGap{99};                       // closest the LEDs came to the paper
  std::atomic<int> flashes{0};
  Flash flash[20000];
  double surface(double px, double py) const { return 1.0 + px * tiltX + py * tiltY; }     // mm
};
extern World *world;
inline int64_t nowUs() { return std::chrono::duration_cast<std::chrono::microseconds>(std::chrono::steady_clock::now().time_since_epoch()).count(); }
World *openWorld(const char *path);
