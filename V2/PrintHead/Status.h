// Status.h - one place that reports every state the head firmware keeps or reads, and resets the latched ones.
// F (print flags) and R (reset flags) in the bench sketch; the print firmware can send the same report over the link.
#pragma once
#include <Arduino.h>
#include <Wire.h>
#include "LedDriver.h"
#include "ZAxis.h"
#include "CrTouch.h"

struct HeadState {
  LedDriver &led;
  ZAxis &z;
  CrTouch &probe;
  TwoWire &wire;
};

void printFlags(HeadState &h, Print &out);
void resetFlags(HeadState &h, Print &out);

// Why a Z move in direction dir (+1 / -1) would not happen or not turn the motor. Empty string = nothing blocking.
// Checked before the move and between chunks: Z-max (moving +), a triggered deployed probe (moving -),
// driver missing, no 24 V, latched driver error, over-temperature, coil short.
String zBlocker(HeadState &h, int dir, bool checkDriver = true);
