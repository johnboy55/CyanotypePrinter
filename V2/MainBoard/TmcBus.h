// TmcBus.h - settings and health of the three TMC2209 motor drivers over their shared serial wire.
// Motor current is set here, in amps: the StepSticks' little pots do nothing on this board.
#pragma once
#include <Arduino.h>
#include <string>

namespace tmcbus {

void begin();
// Writes current and microstepping to all three and checks that each took it. Empty = ok.
std::string configure(int microsteps, float amps, float holdPct);
// Shorts, overheating, lost 24 V or a restarted driver (which has forgotten its settings and its position). Empty = ok.
std::string check();
bool read(uint8_t addr, uint8_t reg, uint32_t &v);
bool write(uint8_t addr, uint8_t reg, uint32_t v);         // true only if the driver counted it
void report(Print &out);

}  // namespace tmcbus
