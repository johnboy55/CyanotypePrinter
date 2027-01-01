// HeadBoard.h - head MCU board pin map and fixed constants (from Printhead_MCU schematic, RJ45 revision)
#pragma once
#include <Arduino.h>

namespace pins {
constexpr int SDA       = 12;   // R18 4.7k pull-up on the head board; shared by J10 (LED board) and J11 (driver)
constexpr int SCL       = 13;   // R19 4.7k pull-up
constexpr int LED_EN    = 10;   // LED_EN_MCU -> R15 1k -> LED_EN (J11 pin 5), R16 100k pull-down
constexpr int TMP_ALERT = 3;    // TMP75 ALERT, open-drain, R17 10k pull-up; pulls LED_EN low through D3 (BAT54)
constexpr int NEOPIXEL  = 48;   // via U4 74AHCT1G125 level shifter
// Z axis: TMC2209 StepStick (U5), motor on J6, 24 V on J2
constexpr int Z_STEP    = 14;
constexpr int Z_DIR     = 15;
constexpr int Z_EN      = 16;   // active low, R11 10k pull-up keeps the driver off until firmware enables it
constexpr int Z_UART    = 17;   // single wire: GPIO 17 -> R12 1k -> PDN_UART; run open-drain half-duplex
constexpr int Z_MAX     = 18;   // J5 via R9 1k, R10 10k pull-up, C11 100nF
constexpr int PROBE_IN  = 21;   // CR Touch signal (J4 pin 5)
constexpr int SERVO     = 47;   // CR Touch control (J4 pin 3)
constexpr int LINK_TX   = 43;   // UART0 TX -> U6 MAX3490 DI -> RJ45 pins 1/2 (head to main)
constexpr int LINK_RX   = 44;   // UART0 RX <- U6 MAX3490 RO <- RJ45 pins 3/6 (main to head)
constexpr int HEAD_OK   = 11;   // via R14 to RJ45 pin 4; high = head healthy
// J11 carries 8 gate/sense pairs; the current driver board uses channels 1-4
constexpr int GATE[8]  = {35, 36, 37, 38, 39, 40, 41, 42};   // R22-R29 100k pull-downs
constexpr int SENSE[8] = {1, 2, 4, 5, 6, 7, 8, 9};           // ADC1
}

namespace i2caddr {
constexpr uint8_t POT     = 0x2C;   // MCP4451 on the driver board
constexpr uint8_t TMP75   = 0x48;   // on the LED board, via J10
constexpr uint8_t EMC2101 = 0x4C;   // fan controller on the head board
}

constexpr int LED_CHANNELS = 4;
