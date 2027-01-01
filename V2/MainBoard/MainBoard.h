// MainBoard.h - V2 main board: every pin, address and fixed hardware fact in one place.
// Board: ESP32-S3-WROOM-1-N8R2 (GPIO 33-37 are free on this module, 26-32 are the flash).
#pragma once
#include <Arduino.h>

constexpr uint16_t FW_VERSION = 0x0200;           // 2.0

namespace pins {
// X and Y motors: three TMC2209 StepSticks. YL and YR drive the two sides of the gantry.
constexpr int X_STEP = 4,  X_DIR = 5;
constexpr int YL_STEP = 6, YL_DIR = 7;
constexpr int YR_STEP = 15, YR_DIR = 16;
constexpr int DRV_EN = 17;                        // all three, active low, pulled up: off until firmware says so
constexpr int TMC_TX = 18, TMC_RX = 3;            // one shared wire, TX through 1k, so everything sent comes back
constexpr int DIAG_X = 8, DIAG_YL = 9, DIAG_YR = 10;     // only wired when the jumpers are fitted; not used
// Home switches, normally closed: HIGH = pressed, unplugged or broken. Must stay 11, 12, 13 (Motion.cpp).
constexpr int HOME_X = 11, HOME_YL = 12, HOME_YR = 13;
constexpr int SDA = 1, SCL = 2;
constexpr int EXP_INT = 14;                       // both expanders, open drain: low = an input changed
constexpr int SD_CLK = 39, SD_CMD = 38, SD_D0 = 40;
constexpr int HEAD_TX = 43, HEAD_RX = 44;         // UART0 -> RS-485 -> printhead
constexpr int HEAD_OK = 21;                       // from the head, high = healthy; pulled down, so unplugged = not ok
constexpr int ESTOP = 41;                         // normally closed: HIGH = stop (or unplugged)
constexpr int BUZZER = 42;                        // passive, needs a tone
constexpr int NEOPIXEL = 48;
}

namespace i2caddr {
constexpr uint8_t IO = 0x20;                      // MCP23017 on the board: relays, fan, far-end switches, card detect
constexpr uint8_t PANEL = 0x21;                   // MCP23017 on the front panel: buttons
constexpr uint8_t OLED = 0x3C;
constexpr uint8_t LIGHT = 0x74;                   // AS7331 UV sensor in the bed; optional
}

// Motor driver addresses on the shared wire, set by MS1/MS2 on the board
constexpr uint8_t TMC_ADDR[3] = {0, 1, 2};        // X, YL, YR
constexpr float TMC_RSENSE = 0.11f;
constexpr float MOTOR_MAX_A = 1.0f;               // the motors' rating
