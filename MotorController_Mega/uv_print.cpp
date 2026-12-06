#include "uv_print.h"
#include "uv_menu.h" // For UI hooks (oledHeader, drawStatusRow, etc.) during printing
#include "uv_sd.h"

// --- Internal BMP Structures ---
#pragma pack(push,1)
struct BMPFILEHEADER {
  uint16_t bfType;
  uint32_t bfSize;
  uint16_t bfReserved1;
  uint16_t bfReserved2;
  uint32_t bfOffBits;
};

struct BMPINFOHEADER {
  uint32_t biSize;
  int32_t  biWidth;
  int32_t  biHeight;
  uint16_t biPlanes;
  uint16_t biBitCount;
  uint32_t biCompression;
  uint32_t biSizeImage;
  int32_t  biXPelsPerMeter;
  int32_t  biYPelsPerMeter;
  uint32_t biClrUsed;
  uint32_t biClrImportant;
};
#pragma pack(pop)

struct BMPMeta {
  BMPFILEHEADER fh;
  BMPINFOHEADER ih;
  bool bottomUp;
  int H;
  int W;
  int rowStride;
};

// Must fit a full raw BMP row for the widest supported image: 150px * 3 bytes/px (24-bit),
// padded to a 4-byte stride, is 452 bytes -- 512 leaves headroom.
const int MAX_ROWBUF = 512;

// ---------- UART API (Printhead) ----------
void sendBatchToPrinthead(uint32_t durations[4]) {
  uint8_t mask = 0;
  for (int i = 0; i < 4; i++) { if (durations[i] > 0) bitSet(mask, i); }
  if (mask == 0) return;
  // Fixed buffer + snprintf instead of chained String concatenation -- this is called
  // once per firing pixel column (tens of thousands of times on a full print), and
  // String concatenation's repeated heap alloc/free was fragmenting the Mega's 8KB SRAM
  // over the course of long prints.
  char buf[48];
  snprintf(buf, sizeof(buf), "F:%u,%lu,%lu,%lu,%lu\n", mask,
           (unsigned long)durations[0], (unsigned long)durations[1],
           (unsigned long)durations[2], (unsigned long)durations[3]);
  PRINTHEAD_SERIAL.print(buf);
}

void waitForPrinthead() {
  // Bounded by the longest dose the LUT can produce (LUT16[15]) plus slack for
  // round-trip/poll overhead -- long enough that a legitimately long exposure never
  // trips this, but short enough that a Nano that stops replying (dropped byte,
  // firmware hang, etc.) surfaces as a diagnosable error instead of an indefinite
  // freeze the operator can only escape by hitting Back.
  const unsigned long timeoutMs = (unsigned long)(LUT16[15] * 1000.0f) + 3000;
  unsigned long waitStart = millis();
  String lastResponse = F("(none)");
  bool isBusy = true;
  while (isBusy) {
    if (checkEStop() || checkCancel()) return;
    if (millis() - waitStart > timeoutMs) {
      Serial.print(F("[PRINTHEAD] no S:0 ack after "));
      Serial.print(millis() - waitStart);
      Serial.print(F("ms, last reply='")); Serial.print(lastResponse); Serial.println(F("'"));
      return;
    }
    // Drain any stale bytes before asking again -- without this, a reply that missed the
    // 10ms window below gets left sitting in the RX buffer, and the next iteration's
    // single-line read picks up THAT stale reply instead of the one for the query it's
    // about to send. Since there's no request/response ID, that stale "S:0" gets treated
    // as if it answered the current query, ending the wait before the Nano is actually done.
    while (PRINTHEAD_SERIAL.available()) PRINTHEAD_SERIAL.read();
    PRINTHEAD_SERIAL.print(F("S\n"));
    unsigned long timeout = millis();
    while (!PRINTHEAD_SERIAL.available() && millis() - timeout < 10) {}
    if (PRINTHEAD_SERIAL.available()) {
      String response = PRINTHEAD_SERIAL.readStringUntil('\n');
      response.trim();
      lastResponse = response;
      if (response == F("S:0")) isBusy = false;
    }
  }
}

bool isProbeTriggered() {
  PRINTHEAD_SERIAL.print(F("P\n"));
  unsigned long timeout = millis();
  while (!PRINTHEAD_SERIAL.available() && millis() - timeout < 100) {
    // Don't classify/query the Nano from inside this wait -- that would overlap two
    // outstanding requests on the same UART. Just bail out; the caller's stepping loop
    // calls checkEStop() on its next iteration, once this exchange has finished.
    if (emergencyStopTriggered) break;
  }
  if (PRINTHEAD_SERIAL.available()) {
    String response = PRINTHEAD_SERIAL.readStringUntil('\n'); response.trim();
    if (response == F("P:1")) return true;
  }
  return false;
}

bool isZMaxSwitchPressed() {
  // PIN_PROBE_SIG on the Nano IS the Z limit switch (same signal isProbeTriggered() reads);
  // there's no separate Mega-side pin for it any more, so just reuse that query.
  return isProbeTriggered();
}

// ---------- Emergency Stop ----------
// emergencyStopTriggered (volatile, ISR-set) is a raw, unclassified signal: the Nano ORs
// its Z limit, Y limit, and thermal cutoff onto one line, so a rising/falling edge alone
// doesn't say which one fired, or whether it was an *expected* touch (e.g. Z homing).
// eStopLatched is the classified, operator-visible result: once true, all motion stops
// until clearEmergencyStop() is called from the menu.
static bool eStopAnnounced = false;

int queryNanoLimitMask() {
  PRINTHEAD_SERIAL.print(F("L\n"));
  unsigned long timeout = millis();
  while (!PRINTHEAD_SERIAL.available() && millis() - timeout < 100) {}
  if (PRINTHEAD_SERIAL.available()) {
    String resp = PRINTHEAD_SERIAL.readStringUntil('\n'); resp.trim();
    if (resp.startsWith(F("L:"))) return resp.substring(2).toInt();
  }
  return -1; // Nano not responding -- never assume this means "safe".
}

// Tells the ESP32 the printer's idle state (never call this while actually PRINTING --
// that's sent separately). Reports OFFLINE even if espOnline is still true whenever an
// e-stop is latched, since the machine can't accept a new job until it's cleared.
void reportEspIdleState() {
  ESP_SERIAL.println((espOnline && !eStopLatched) ? F("STATE:ONLINE") : F("STATE:OFFLINE"));
}

static String describeEStopCause(int mask) {
  if (mask < 0) return F("NANO OFFLINE");
  if (mask == 0) return F("UNKNOWN");
  String s;
  if (mask & 0x1) s += F("Z ");
  if (mask & 0x2) s += F("Y ");
  if (mask & 0x4) s += F("OVERTEMP ");
  return s;
}

void handleEmergencyStop() {
  digitalWrite(PIN_EN, HIGH); // Always keep drivers disabled while a stop condition is live.

  if (eStopLatched) return; // Already latched; callers check eStopLatched/checkEStop() to abort.

  int mask = queryNanoLimitMask();
  bool zOnly = (mask == 0x1);
  bool expectedTouch = zHomingActive && zOnly;

  emergencyStopTriggered = false; // Consumed either way; classification below decides the outcome.

  if (expectedTouch) return; // Intentional Z contact during homing/probing -- not a real stop.

  eStopLatched = true;
  eStopCause = describeEStopCause(mask);

  if (!eStopAnnounced) {
    eStopAnnounced = true;
    Serial.print(F("E-STOP LATCHED: ")); Serial.println(eStopCause);
  }
}

bool checkEStop() {
  if (emergencyStopTriggered) handleEmergencyStop();
  return eStopLatched;
}

void clearEmergencyStop() {
  eStopLatched = false;
  eStopAnnounced = false;
  eStopCause = "";
  emergencyStopTriggered = false;
  digitalWrite(PIN_EN, HIGH); // Stay disabled; the next intentional move re-enables it.
}

bool checkCancel() {
  if (readButton(btnBack)) cancelRequested = true;
  return cancelRequested;
}

void moveZStepsRelative(long deltaSteps) {
  if (deltaSteps == 0) return;
  bool dir = deltaSteps > 0;
  long steps = abs(deltaSteps);
  digitalWrite(PIN_Z_DIR, dir ? HIGH : LOW);
  delayMicroseconds(5); // Setup time for DIR pin
  
  // Z-axis lead screws need to run slower than X/Y belts to avoid stalling.
  int zDelay = max(1000, Z_STEP_PERIOD_US * 4);
  
  for (long i = 0; i < steps; ++i) {
    if (checkEStop() || checkCancel()) break;
    digitalWrite(PIN_Z_STEP, HIGH);
    delayMicroseconds(STEP_PULSE_US);
    digitalWrite(PIN_Z_STEP, LOW);
    currentStepsZ += dir ? 1 : -1;
    delayMicroseconds(zDelay);
  }
}

void deployProbe() {
  PRINTHEAD_SERIAL.print(F("D\n"));
  delay(500);
}

void stowProbe() {
  PRINTHEAD_SERIAL.print(F("U\n"));
  delay(500);
}

void moveZSteps(long targetStepsZ) {
  long delta = targetStepsZ - currentStepsZ;
  if (delta == 0) return;
  bool dir = delta > 0;
  long steps = abs(delta);
  digitalWrite(PIN_Z_DIR, dir ? HIGH : LOW);
  delayMicroseconds(5);
  
  int zDelay = max(1000, Z_STEP_PERIOD_US * 4);

  for (long i = 0; i < steps; ++i) {
    if (checkEStop() || checkCancel()) break;
    digitalWrite(PIN_Z_STEP, HIGH);
    delayMicroseconds(STEP_PULSE_US);
    digitalWrite(PIN_Z_STEP, LOW);
    currentStepsZ += dir ? 1 : -1;
    delayMicroseconds(zDelay);
  }
}

void homeZ() {
  zHomingActive = true;
  int zDelay = max(1000, Z_STEP_PERIOD_US * 4);

  digitalWrite(PIN_Z_DIR, LOW);
  delayMicroseconds(5);
  while (!isZMaxSwitchPressed()) {
    if (checkEStop() || checkCancel()) { zHomingActive = false; return; }
    digitalWrite(PIN_Z_STEP, HIGH);
    delayMicroseconds(STEP_PULSE_US);
    digitalWrite(PIN_Z_STEP, LOW);
    currentStepsZ -= 1;
    delayMicroseconds(zDelay);
  }

  currentStepsZ = 0;

  long approachSteps = lround_double(Z_MAX_TO_CR_TOUCH_APPROACH_MM * STEPS_PER_MM_Z);
  moveZStepsRelative(approachSteps);
  if (eStopLatched || cancelRequested) { zHomingActive = false; return; }

  deployProbe();

  digitalWrite(PIN_Z_DIR, HIGH);
  delayMicroseconds(5);
  while (!isProbeTriggered()) {
    if (checkEStop() || checkCancel()) { zHomingActive = false; return; }
    digitalWrite(PIN_Z_STEP, HIGH);
    delayMicroseconds(STEP_PULSE_US);
    digitalWrite(PIN_Z_STEP, LOW);
    currentStepsZ += 1;
    delayMicroseconds(zDelay);
  }

  currentStepsZ = 0;
  stowProbe();
  zHomingActive = false;
}

bool setZDistanceFromPaper(float paperGapMM) {
  if (paperGapMM < 0.0f) return false;
  long targetSteps = lround_double((Z_HOME_SWITCH_TO_PAPER_MM - paperGapMM) * STEPS_PER_MM_Z);
  if (targetSteps < 0) return false;
  moveZSteps(targetSteps);
  return true;
}

float getInterpolatedZ(float x_mm, float y_mm) {
  if (!mesh_active) return 0.0f;
  x_mm = constrain(x_mm, 0.0f, MESH_MAX_X); y_mm = constrain(y_mm, 0.0f, MESH_MAX_Y);
  float spacing_x = MESH_MAX_X / (MESH_SIZE - 1);
  float spacing_y = MESH_MAX_Y / (MESH_SIZE - 1);
  int i = min((int)(x_mm / spacing_x), MESH_SIZE - 2);
  int j = min((int)(y_mm / spacing_y), MESH_SIZE - 2);
  float tx = (x_mm - (i * spacing_x)) / spacing_x;
  float ty = (y_mm - (j * spacing_y)) / spacing_y;
  float z00 = z_mesh[i][j], z10 = z_mesh[i+1][j], z01 = z_mesh[i][j+1], z11 = z_mesh[i+1][j+1];
  return (1 - tx)*(1 - ty)*z00 + tx*(1 - ty)*z10 + (1 - tx)*ty*z01 + tx*ty*z11;
}

void zPulse(bool dir) {
  digitalWrite(PIN_Z_DIR, dir ? HIGH : LOW); 
  delayMicroseconds(2);
  digitalWrite(PIN_Z_STEP, HIGH);
  delayMicroseconds(STEP_PULSE_US); 
  digitalWrite(PIN_Z_STEP, LOW);
  currentStepsZ += dir ? 1 : -1;
}

float probeZ() {
  deployProbe();
  int zDelay = max(1000, Z_STEP_PERIOD_US * 4);
  digitalWrite(PIN_Z_DIR, HIGH);
  delayMicroseconds(5);
  zHomingActive = true; // The probe touch here is expected -- don't let it trip a full e-stop.
  while (!isProbeTriggered()) {
    if (checkEStop() || checkCancel()) { zHomingActive = false; stowProbe(); return 0.0f; }
    digitalWrite(PIN_Z_STEP, HIGH);
    delayMicroseconds(STEP_PULSE_US);
    digitalWrite(PIN_Z_STEP, LOW);
    currentStepsZ += 1;
    delayMicroseconds(zDelay);
  }
  zHomingActive = false;
  float trigger_height = currentStepsZ / STEPS_PER_MM_Z;
  stowProbe();

  digitalWrite(PIN_Z_DIR, LOW);
  delayMicroseconds(5);
  for (int i = 0; i < (2.0f * STEPS_PER_MM_Z); i++) {
    if (checkEStop() || checkCancel()) return trigger_height;
    digitalWrite(PIN_Z_STEP, HIGH);
    delayMicroseconds(STEP_PULSE_US);
    digitalWrite(PIN_Z_STEP, LOW);
    currentStepsZ -= 1;
    delayMicroseconds(zDelay);
  }
  return trigger_height;
}

void stepN(long n, bool dir) {
  if (n <= 0) return;
  // yStepPair (below) self-enables the driver the same way; stepN never did, so any X
  // move issued while something upstream last left PIN_EN disabled (e.g. doPrintBMPSlice-
  // Serpentine's own cleanup, which sets it HIGH when a print finishes) pulsed PIN_STEP
  // and advanced currentSteps in software with the driver never actually energized -- the
  // motor didn't turn, but the tracked position still claimed it had. This was the real
  // cause of X silently "reaching 0" after a print without physically moving.
  digitalWrite(PIN_EN, LOW);
  float currentY_mm = currentStepsY / STEPS_PER_MM_Y;
  float targetX_mm = (currentSteps + (dir ? n : -n)) / STEPS_PER_MM_X;
  long startZ = currentStepsZ;
  long targetZ = lround_double(getInterpolatedZ(targetX_mm, currentY_mm) * STEPS_PER_MM_Z);
  long dz = targetZ - startZ; bool zDir = (dz > 0);
  dz = abs(dz);
  long err = n / 2;

  // AccelStepper paces the actual pulses (with an acceleration ramp instead of the old
  // fixed STEP_PERIOD_US); currentPosition() changing is our "a step just fired" signal,
  // replacing the old for-loop index for both currentSteps bookkeeping and the mesh
  // Z-interleave Bresenham below (that math only ever depended on step count, not timing).
  stepperX.move(dir ? n : -n);
  long lastPos = stepperX.currentPosition();
  while (stepperX.distanceToGo() != 0) {
    if (checkEStop() || checkCancel()) break;
    stepperX.run();
    long pos = stepperX.currentPosition();
    if (pos != lastPos) {
      lastPos = pos;
      currentSteps += dir ? 1 : -1;
      if (mesh_active && dz > 0) { err -= dz;
        if (err < 0) { zPulse(zDir); err += n; } }
    }
  }
}

void yStepPair(long stepsL, long stepsR, bool dir) {
  if (stepsL <= 0 && stepsR <= 0) return;
  digitalWrite(PIN_EN, LOW);
  long N = max(stepsL, stepsR);
  float currentX_mm = currentSteps / STEPS_PER_MM_X;
  float targetY_mm = (currentStepsY + (dir ? N : -N)) / STEPS_PER_MM_Y;
  long startZ = currentStepsZ;
  long targetZ = lround_double(getInterpolatedZ(currentX_mm, targetY_mm) * STEPS_PER_MM_Z);
  long dz = targetZ - startZ;
  bool zDir = (dz > 0); dz = abs(dz);
  long err = N / 2;

  // When stepsL != stepsR (yMoveSkewMM), scale the shorter axis's speed/accel down by its
  // share of the longer axis's distance so both motors' trapezoid profiles take the same
  // elapsed time and finish together -- otherwise the shorter side would idle early while
  // the other kept moving, racking the gantry beam that bridges both lead screws.
  float ratioL = (float)stepsL / (float)N;
  float ratioR = (float)stepsR / (float)N;
  float baseSpeed = CFG.maxSpeedYmm * STEPS_PER_MM_Y;
  float baseAccel = CFG.accelYmm * STEPS_PER_MM_Y;
  stepperYL.setMaxSpeed(baseSpeed * ratioL); stepperYL.setAcceleration(baseAccel * ratioL);
  stepperYR.setMaxSpeed(baseSpeed * ratioR); stepperYR.setAcceleration(baseAccel * ratioR);

  stepperYL.move(dir ? stepsL : -stepsL);
  stepperYR.move(dir ? stepsR : -stepsR);

  // Whichever side got the unscaled (ratio 1.0) distance always takes exactly N steps --
  // same as the old loop's iteration count -- so it's the reference for currentStepsY and
  // the mesh Z-interleave, exactly mirroring the previous loop-index-based Bresenham.
  AccelStepper &ref = (stepsL >= stepsR) ? stepperYL : stepperYR;
  long lastPos = ref.currentPosition();

  while (stepperYL.distanceToGo() != 0 || stepperYR.distanceToGo() != 0) {
    if (checkEStop() || checkCancel()) break;
    stepperYL.run();
    stepperYR.run();
    long pos = ref.currentPosition();
    if (pos != lastPos) {
      lastPos = pos;
      currentStepsY += dir ? 1 : -1;
      if (mesh_active && dz > 0) { err -= dz; if (err < 0) { zPulse(zDir); err += N; } }
    }
  }

  // Restore full speed/accel so the next (presumably unskewed) call isn't left scaled down.
  stepperYL.setMaxSpeed(baseSpeed); stepperYL.setAcceleration(baseAccel);
  stepperYR.setMaxSpeed(baseSpeed); stepperYR.setAcceleration(baseAccel);
}


float lutExposureFromByte(uint8_t v) {
  if (v <= 0)   return LUT16[0];
  if (v >= 255) return LUT16[15];
  int idx = v / 17; if (idx >= 15) return LUT16[15];
  int base = idx * 17;
  float t = float(v - base) / 17.0f;
  return LUT16[idx] + t*(LUT16[idx+1] - LUT16[idx]);
}

void moveToSteps(long target) {
  long d = target - currentSteps;
  if (d) stepN(labs(d), d > 0);
}

void moveToPixel(long p) { moveToSteps(p * (long)STEPS_PER_PIXEL); }

void yMoveMM(float mm, bool forward) {
  long s = lround_double(mm * STEPS_PER_MM_Y);
  yStepPair(s, s, forward);
}

void yMoveSkewMM(float baseMM, float deltaRightMM, bool forward) {
  long sL = lround_double(baseMM * STEPS_PER_MM_Y);
  long sR = lround_double((baseMM + deltaRightMM) * STEPS_PER_MM_Y);
  if (sR < 0) sR = 0;
  yStepPair(sL, sR, forward);
}

// Y-axis counterpart to moveToSteps() for X: moves to an absolute Y step target from
// wherever currentStepsY currently tracks.
void moveYToSteps(long target) {
  long d = target - currentStepsY;
  if (d) yStepPair(labs(d), labs(d), d > 0);
}

void moveYToZero() { moveYToSteps(0); }

// Shared by homeXY() (target 0,0) and moveToOffset() (target CFG.offsetXmm/offsetYmm):
// moves X then Y to an absolute step target. Two related bugs used to live in this
// sequence, both stemming from checkCancel()/checkEStop() being read at the *top* of
// stepN's/yStepPair's loop:
//  1) If the X leg got cut short (Back button, or an unrelated e-stop like the printhead
//     thermal cutoff), cancelRequested/eStopLatched was still set when the Y leg started,
//     so Y's very first check aborted it before a single step ran -- only X moved.
//  2) Callers like runIncomingPrint() run a ~1s success chime (buzzPrintSuccess(), pure
//     tone()+delay(), no button polling) right before calling this. A Back press landing
//     during that window sits queued on the button and gets picked up by *this* function's
//     very first checkCancel() instead -- silently aborting the X leg before it moves at
//     all, with nothing having actually asked to cancel homing itself.
// Discarding any queued Back-button press and clearing cancelRequested immediately before
// each leg closes both gaps (eStopLatched is left alone -- that's a real safety fault and
// must still block whichever leg hasn't run yet).
void moveToXYSteps(long targetX, long targetY, const __FlashStringHelper* title, const __FlashStringHelper* subtitle) {
  oledHeader(title); display.setCursor(0, 20); display.print(subtitle); display.sendBuffer();
  readButton(btnBack);
  cancelRequested = false;
  moveToSteps(targetX);
  if (!eStopLatched) {
    readButton(btnBack);
    cancelRequested = false;
    moveYToSteps(targetY);
  }
  cancelRequested = false;
}

// Returns the carriage to true X=0, Y=0 (neither axis has a hardware home switch --
// only Z does; this is purely the tracked step counts).
void homeXY() {
  moveToXYSteps(0, 0, F("Homing"), F("Returning to origin"));
}

// Moves to the configured print-start position (CFG.offsetXmm/offsetYmm from true home)
// instead of true home -- lets the operator center a print on paper that isn't aligned
// to the machine's absolute origin. See Calib > Offset (SetX/SetY) for setting these.
void moveToOffset() {
  long targetX = lround_double(CFG.offsetXmm * STEPS_PER_MM_X);
  long targetY = lround_double(CFG.offsetYmm * STEPS_PER_MM_Y);
  moveToXYSteps(targetX, targetY, F("Positioning"), F("Moving to print pos"));
}

// Parks the carriage clear of the bed: X at true home, Y at the paper-load line
// (PAPER_LOAD_Y_MM from true home, absolute -- NOT relative to wherever the carriage
// happens to sit). Used both after a print finishes (so the gantry isn't parked on top
// of the fresh print and it can be grabbed straight off the bed) and by the paper-load
// step (so a new sheet can be placed). Same physical spot for both, which means the
// post-print park position doubles as the next job's load position with zero extra travel.
void moveClearOfBed() {
  moveToXYSteps(0, lround_double(PAPER_LOAD_Y_MM * STEPS_PER_MM_Y), F("Clearing Bed"), F("Moving clear of print"));
}

void xMoveMM(float mm, bool right) {
  long s = lround_double(mm * STEPS_PER_MM_X);
  stepN(s, right);
}

void zMoveMM(float mm, bool down) { 
  long s = lround_double(mm * STEPS_PER_MM_Z); 
  if (s == 0) return; 
  moveZStepsRelative(down ? s : -s); 
}

// ---------- BMP Parsing Logic ----------

/**
 * @brief Reads the first 4 visual rows of a BMP image file into an Image4x buffer.
 * 
 * Opens a BMP file from the SD card, parses the file and info headers to validate 
 * the format (supports uncompressed 8-bit grayscale and 24-bit RGB), and extracts 
 * the first 4 visual rows. Automatically handles bottom-up and top-down BMP row 
 * orientations and converts 24-bit RGB data into 8-bit grayscale on the fly.
 * 
 * @param path The absolute path to the BMP file on the SD card.
 * @param img  Reference to an Image4x struct where the extracted width and pixel 
 *             row data will be stored.
 * @return true if the file was successfully read and parsed, false otherwise.
 */
bool readFirst4RowsBMP(const String &path, Image4x &img) {
  img.width = 0;
  for (int r = 0; r < 4; r++)
    for (int c = 0; c < MAX_IMG_WIDTH; c++)
      img.row[r][c] = 0;
  File f = SD.open(path);
  if (!f) return false;

  BMPFILEHEADER fh;
  if (f.read((uint8_t*)&fh, sizeof(fh)) != sizeof(fh)) { f.close(); return false; }
  if (fh.bfType != 0x4D42) { f.close(); return false; }

  BMPINFOHEADER ih;
  if (f.read((uint8_t*)&ih, sizeof(ih)) != sizeof(ih)) { f.close(); return false; }
  if (ih.biCompression != 0 || (ih.biBitCount != 24 && ih.biBitCount != 8)) {
    f.close(); return false;
  }

  const bool bottomUp = (ih.biHeight > 0);
  const int H = abs(ih.biHeight);
  const int W = ih.biWidth;

  const int rowBytesRaw = (ih.biBitCount * W + 7) / 8;
  const int rowStride   = (rowBytesRaw + 3) & ~3;

  const int cols = min(MAX_IMG_WIDTH, W);
  img.width = cols;
  f.seek(fh.bfOffBits);

  uint8_t rowbuf[MAX_ROWBUF];
  if (rowStride > (int)sizeof(rowbuf)) { f.close(); return false; }

  for (int visual = 0; visual < 4; ++visual) {
    const int srcRow = bottomUp ? (H - 1 - visual) : visual;
    if (srcRow < 0 || srcRow >= H) break;
    const uint32_t rowOffset = fh.bfOffBits + (uint32_t)srcRow * rowStride;
    f.seek(rowOffset);
    if (f.read(rowbuf, rowStride) != (int)rowStride) { f.close(); return false; }

    if (ih.biBitCount == 24) {
      for (int c = 0; c < cols; c++) {
        const int idx = c * 3;
        const uint8_t B = rowbuf[idx + 0];
        const uint8_t G = rowbuf[idx + 1];
        const uint8_t R = rowbuf[idx + 2];
        img.row[visual][c] = (uint8_t)(0.299f*R + 0.587f*G + 0.114f*B);
      }
    } else {
      for (int c = 0; c < cols; c++) img.row[visual][c] = rowbuf[c];
    }
  }

  f.close();
  return true;
}

bool loadBMPMeta(const String &path, BMPMeta &m) {
  File f = SD.open(path);
  if (!f) return false;

  if (f.read((uint8_t*)&m.fh, sizeof(m.fh)) != sizeof(m.fh)) { f.close(); return false; }
  if (m.fh.bfType != 0x4D42) { f.close(); return false; }
  if (f.read((uint8_t*)&m.ih, sizeof(m.ih)) != sizeof(m.ih)) { f.close(); return false; }
  if (m.ih.biCompression != 0 || (m.ih.biBitCount != 24 && m.ih.biBitCount != 8)) {
    f.close(); return false;
  }

  m.bottomUp  = (m.ih.biHeight > 0);
  m.H         = abs(m.ih.biHeight);
  m.W         = m.ih.biWidth;
  const int rowBytesRaw = (m.ih.biBitCount * m.W + 7) / 8;
  m.rowStride = (rowBytesRaw + 3) & ~3;

  f.close();
  return true;
}

bool readFourRowsAt(const String &path, const BMPMeta &m, int visualStart, Image4x &img) {
  img.width = min(MAX_IMG_WIDTH, m.W);
  for (int r = 0; r < 4; r++) {
    img.valid[r] = false;
    for (int c = 0; c < MAX_IMG_WIDTH; c++)
      img.row[r][c] = 0;
  }
  File f = SD.open(path);
  if (!f) return false;

  uint8_t rowbuf[MAX_ROWBUF];
  if (m.rowStride > (int)sizeof(rowbuf)) { f.close(); return false; }

  for (int vr = 0; vr < 4; ++vr) {
    const int visualRow = visualStart + vr;
    if (visualRow >= m.H) break;
    img.valid[vr] = true;

    const int srcRow = m.bottomUp ? (m.H - 1 - visualRow) : visualRow;
    const uint32_t rowOffset = m.fh.bfOffBits + (uint32_t)srcRow * m.rowStride;

    f.seek(rowOffset);
    if (f.read(rowbuf, m.rowStride) != (int)m.rowStride) { f.close(); return false; }

    if (m.ih.biBitCount == 24) {
      for (int c = 0; c < img.width; ++c) {
        const int idx = c * 3;
        const uint8_t B = rowbuf[idx + 0], G = rowbuf[idx + 1], R = rowbuf[idx + 2];
        img.row[vr][c] = (uint8_t)(0.299f*R + 0.587f*G + 0.114f*B);
      }
    } else {
      for (int c = 0; c < img.width; ++c) img.row[vr][c] = rowbuf[c];
    }
  }

  f.close();
  return true;
}

/**
 * @brief Reads a rolling window of 4 visual rows from a BMP file into an Image4x buffer.
 * 
 * Unlike readFourRowsAt (which reads forward starting from visualStart), this function 
 * reads 4 rows *ending* at visualStart (specifically rows: visualStart-3, visualStart-2, 
 * visualStart-1, and visualStart). This is used for staggered/interlaced printing passes
 * where physical printhead LEDs are offset by rows. Any row indices that fall below 0 
 * are left as blank (0). Automatically converts 24-bit RGB data into 8-bit grayscale.
 * 
 * @param path        The absolute path to the BMP file on the SD card.
 * @param m           Pre-loaded BMP metadata (dimensions, stride, orientation).
 * @param visualStart The visual row index corresponding to the final row in the 4-row window.
 * @param img         Reference to an Image4x struct where the extracted pixel data is stored.
 * @return true if the file was successfully read and parsed, false on file/read errors.
 */
// ---------- Row source abstraction ----------
// Lets the 4-pass print engine (printFromRowSource, below) pull rows from either an SD
// BMP file or the ESP32's in-memory hex string, without buffering more than a few rows
// at a time -- the Mega's 8KB SRAM can't hold a full print image either way.
class RowSource {
public:
  int width = 0;
  int height = 0;
  // Whether CFG.invertImage should apply to this source. BMP files use it (their
  // grayscale convention needs inverting for correct UV exposure); the ESP32's hex
  // payload already encodes intensity directly -- higher value the operator drew
  // darker, which should mean *more* exposure -- so it must never be inverted.
  bool wantsInvert = true;
  virtual bool readRow(int row, uint8_t *out, int cols) = 0; // fills out[0..cols-1], cols <= width
  virtual ~RowSource() {}
};

class BMPFileRowSource : public RowSource {
  File f;
  BMPFILEHEADER fh;
  BMPINFOHEADER ih;
  bool bottomUp = false;
  int rowStride = 0;
public:
  bool open(const String &path) {
    f = SD.open(path);
    if (!f) return false;
    if (f.read((uint8_t*)&fh, sizeof(fh)) != sizeof(fh) || fh.bfType != 0x4D42) { f.close(); return false; }
    if (f.read((uint8_t*)&ih, sizeof(ih)) != sizeof(ih)) { f.close(); return false; }
    if (ih.biCompression != 0 || (ih.biBitCount != 24 && ih.biBitCount != 8)) { f.close(); return false; }

    bottomUp = (ih.biHeight > 0);
    height   = abs(ih.biHeight);
    width    = ih.biWidth;
    const int rowBytesRaw = (ih.biBitCount * width + 7) / 8;
    rowStride = (rowBytesRaw + 3) & ~3;
    if (rowStride > MAX_ROWBUF) { f.close(); return false; }
    return true;
  }

  bool readRow(int row, uint8_t *out, int cols) override {
    if (!f) return false;
    const int srcRow = bottomUp ? (height - 1 - row) : row;
    const uint32_t rowOffset = fh.bfOffBits + (uint32_t)srcRow * rowStride;
    uint8_t rowbuf[MAX_ROWBUF];
    f.seek(rowOffset);
    if (f.read(rowbuf, rowStride) != rowStride) return false;
    if (ih.biBitCount == 24) {
      for (int c = 0; c < cols; c++) {
        const int idx = c * 3;
        const uint8_t B = rowbuf[idx + 0], G = rowbuf[idx + 1], R = rowbuf[idx + 2];
        out[c] = (uint8_t)(0.299f*R + 0.587f*G + 0.114f*B);
      }
    } else {
      for (int c = 0; c < cols; c++) out[c] = rowbuf[c];
    }
    return true;
  }

  ~BMPFileRowSource() override { if (f) f.close(); }
};

class HexRowSource : public RowSource {
  const String *hexData;
public:
  void init(int w, int h, const String &hex) { width = w; height = h; hexData = &hex; wantsInvert = false; }
  bool readRow(int row, uint8_t *out, int cols) override {
    for (int c = 0; c < cols; c++) {
      const int idx = row * width + c;
      out[c] = (idx < (int)hexData->length()) ? (uint8_t)(hexCharToVal((*hexData)[idx]) * 17) : 0;
    }
    return true;
  }
};

bool readFourRowsBy(RowSource &src, int visualStart, Image4x &img) {
  img.width = min(MAX_IMG_WIDTH, src.width);
  for (int r = 0; r < 4; r++) {
    img.valid[r] = false;
    for (int c = 0; c < MAX_IMG_WIDTH; c++)
      img.row[r][c] = 0;
  }

  for (int vr = 0; vr < 4; ++vr) {
    const int visualRow = visualStart - (3 - vr);
    // Outside the image (before row 0, or past the last row while the trailing
    // slices finish exposing it): leave this slot blank/invalid, not an error.
    if (visualRow < 0 || visualRow >= src.height) continue;
    if (!src.readRow(visualRow, img.row[vr], img.width)) return false;
    img.valid[vr] = true;
  }
  return true;
}

void countdown_1s_tenths(const __FlashStringHelper* label) {
  oledHeader(label);
  display.setCursor(0, 20); display.print(F("Starting in:"));
  display.sendBuffer();
  for (int i = 10; i >= 0; --i) {
    display.setDrawColor(0); display.drawBox(0, 35, 128, 20); display.setDrawColor(1);
    display.setCursor(20, 35);
    // Closest u8g2 stand-in for Adafruit GFX's setTextSize(2); may need retuning to fit
    // the 20px-tall cleared box once you see it on the actual panel.
    display.setFont(u8g2_font_ncenB14_tr);
    displayPrintf(display, F("%d.%d s"), i/10, i%10);
    display.setFont(u8g2_font_6x10_tf);
    display.sendBuffer();
    delay(100);
  }
}

// ---------- Print Execution ----------

/**
 * @brief Prints a BMP image by processing it in non-overlapping horizontal bands (4 rows per band).
 * 
 * Displays a UI prompt to start, then iterates through the image in slices of 4 rows.
 * The printhead moves in a serpentine pattern (alternating left-to-right and right-to-left)
 * to save travel time. After each band, the Y-axis advances by the configured band width.
 * 
 * @param path The absolute path to the BMP file on the SD card.
 */
void printEntireBMP(const String &path) {
  BMPMeta meta;
  if (!loadBMPMeta(path, meta)) {
    oledHeader(F("BMP")); display.setCursor(0,20); display.print(F("Header error"));
    display.setCursor(0,32); display.print(path); display.sendBuffer(); delay(1200);
    return;
  }

  const int totalSlices = (meta.H + 3) / 4;

  oledHeader(F("Print (Serpentine)"));
  display.setCursor(0, 16); display.print(path);
  display.setCursor(0, 28);
  displayPrintf(display, F("W=%d  H=%d"), meta.W, meta.H);
  display.setCursor(0, 40); displayPrintf(display, F("%d slices (4 rows ea.)"), totalSlices);
  display.setCursor(0, 54); display.print(F("[Enter] Start  [-] Back"));
  display.sendBuffer();

  while (true) {
    if (checkEStop()) return;
    if (readButton(btnEnter)) break;
    if (readButton(btnMinus)) return;
    delay(10);
  }

  countdown_1s_tenths(F("Starting Print"));
  for (int slice = 0; slice < totalSlices; ++slice) {
    if (eStopLatched || cancelRequested) return;
    const int visualStart = slice * 4;
    Image4x img;
    if (!readFourRowsAt(path, meta, visualStart, img)) {
      oledHeader(F("BMP"));
      display.setCursor(0, 20);
      display.print(F("Read error at slice "));
      display.print(slice+1); display.sendBuffer(); delay(1200);
      return;
    }

    oledHeader(F("Printing..."));
    display.setCursor(0, 18); display.print(path);
    display.setCursor(0, 30);
    displayPrintf(display, F("Slice %d/%d"), slice+1, totalSlices);
    display.setCursor(0, 42); displayPrintf(display, F("Rows %d..%d"), visualStart, min(meta.H-1, visualStart+3));
    display.sendBuffer();
    const bool forward = (slice % 2 == 0);
    doPrintBMPSliceSerpentine(img, forward, false, true);
    if (slice < totalSlices - 1) {
      bool none[4] = {false,false,false,false};
      // String(float,N) rather than snprintf's %f: this build has no -lprintf_flt, so
      // avr-libc's snprintf renders %f as a literal '?' instead of a number.
      String buf = String(F("Y +")) + String(CFG.yBandAdvanceMM, 2) + F("mm");

/**
 * @brief Prints a BMP image using an interlaced/staggered approach, advancing one row at a time.
 * 
 * Unlike the banded approach, this function advances the Y-axis by exactly one pixel (CFG.mmPerPixel)
 * after each X-axis pass. It uses a rolling window of 4 rows to accommodate the physical staggered 
 * layout of the UV LEDs. Each physical pixel receives 1/4th of its required exposure per pass, 
 * totaling full exposure over 4 passes. Includes visual debugging checkpoints on the OLED.
 * 
 * @param path The absolute path to the BMP file on the SD card.
 */
      drawStatusRow(none, buf);
      yMoveMM(CFG.yBandAdvanceMM, true);
    }
  }

  oledHeader(F("Print"));
  display.setCursor(0, 22); display.print(F("Entire image done."));
  display.sendBuffer();
  delay(1200);
}
// The validated 4-pass interlaced print sequence -- shared by SD-file prints and
// ESP32-triggered prints, driven purely off the RowSource interface so it doesn't care
// which one it's got.
static void printFromRowSource(RowSource &src, const String &label, bool skipStartPrompt) {
  if (src.width <= 0 || src.height <= 0) {
    oledHeader(F("Print Error")); display.setCursor(0, 20);
    display.print(F("Bad image")); display.sendBuffer(); delay(2000);
    return;
  }

  // The 4-row rolling window needs 3 extra trailing slices past the last real row so
  // that row also accumulates its full 4x0.25 exposure (otherwise the last 3 rows of
  // every print fade out, only receiving 75%/50%/25% of their dose).
  const int totalSlices = src.height + 3;

  if (!skipStartPrompt) {
    oledHeader(F("Print (Four Passes)"));
    display.setCursor(0, 16); display.print(label);
    display.setCursor(0, 28);
    displayPrintf(display, F("W=%d  H=%d"), src.width, src.height);
    display.setCursor(0, 40); displayPrintf(display, F("%d passes (1 rows ea.)"), totalSlices);
    display.setCursor(0, 54); display.print(F("[Enter] Start  [-] Back"));
    display.sendBuffer();

    while (true) {
      if (checkEStop()) return;
      if (readButton(btnEnter)) break;
      if (readButton(btnMinus)) return;
      delay(10);
    }
  }

  countdown_1s_tenths(F("Starting Print"));

  for (int slice = 0; slice < totalSlices; ++slice) {
    if (eStopLatched || cancelRequested) return;
    const int visualStart = slice;
    Image4x img;

    if (!readFourRowsBy(src, visualStart, img)) {
      oledHeader(F("Print Error"));
      display.setCursor(0, 16); display.print(F("Read failed"));
      display.setCursor(0, 28); display.print(F("Slice: ")); display.print(slice);
      display.sendBuffer(); delay(2000);
      return;
    }

    // Row is steady for the whole slice, so redraw it once here rather than on every
    // column -- doPrintBMPSliceSerpentine only touches the footer LED/col row.
    const int rowShown = min(slice + 1, src.height);
    ESP_SERIAL.print(F("PROGRESS:")); ESP_SERIAL.print(rowShown); ESP_SERIAL.print(F(","));
    ESP_SERIAL.print(src.height); ESP_SERIAL.print(F("\n"));
    oledHeader(F("Printing"));
    display.setCursor(0, 12); displayPrintf(display, F("Row %d/%d"), rowShown, src.height);
    display.setCursor(0, 24); display.print(label);
    display.sendBuffer();

    const bool forward = (slice % 2 == 0);
    doPrintBMPSliceSerpentine(img, forward, true, src.wantsInvert);

    if (slice < totalSlices - 1) {
      bool none[4] = {false,false,false,false};
      drawStatusRow(none, String(F("Y +")) + String(CFG.mmPerPixel, 2) + F("mm"));
      yMoveMM(CFG.mmPerPixel, true);
    }
  }

  oledHeader(F("Print"));
  display.setCursor(0, 22); display.print(F("Entire image done."));
  display.sendBuffer();
  delay(1200);
}

// The ESP32 (and its web UI) needs to know the printer is busy regardless of whether
// this particular print was triggered from the SD browser or from the web UI itself --
// otherwise a plain SD print would leave the web status bar showing stale "online" while
// the machine is actually running. PRINTING always reverts to whatever espOnline was
// beforehand once the print returns, by any of printFromRowSource's internal paths.
void printEntireBMP_4by(const String &path) {
  BMPFileRowSource src;
  if (!src.open(path)) {
    oledHeader(F("BMP ERROR")); display.setCursor(0,20); display.print(F("Header error"));
    display.sendBuffer(); delay(2000);
    return;
  }
  // Move to the configured print-start offset (Calib > Offset) instead of true home, so
  // the print lands centered on paper that isn't aligned to the machine's absolute origin
  // -- same as the ESP32-triggered path (runIncomingPrint), which this had no equivalent
  // of before.
  moveToOffset();
  printOriginStepsX = lround_double(CFG.offsetXmm * STEPS_PER_MM_X);
  ESP_SERIAL.println(F("STATE:PRINTING"));
  printFromRowSource(src, path, false);
  printOriginStepsX = 0;
  // Unlike the ESP32-triggered path (runIncomingPrint), nothing else moves this one
  // after it finishes -- without this, an SD-card print left the carriage wherever the
  // print ended. Park clear of the bed (not home) so the print can be grabbed.
  if (!eStopLatched) moveClearOfBed();
  reportEspIdleState();
}

void printHexData_4by(int w, int h, const String &hexData, bool skipStartPrompt) {
  HexRowSource src;
  src.init(w, h, hexData);
  ESP_SERIAL.println(F("STATE:PRINTING"));
  printFromRowSource(src, F("ESP32"), skipStartPrompt);
  reportEspIdleState();
}

/**
 * @brief Executes the physical movements and UV exposures for a single X-axis pass.
 * 
 * Moves the printhead pixel-by-pixel along the X-axis. At each pixel, calculates the 
 * appropriate exposure duration for each of the 4 LEDs based on their physical X-offsets.
 * The exposure values are looked up via a LUT, optionally inverted, scaled down if 
 * interlaced printing is active (byRow), and sent to the Nano printhead via serial. 
 * The function waits for the Nano to finish exposing before stepping to the next pixel.
 * 
 * @param img         The Image4x buffer containing the pixel data for the current rows.
 * @param forward     True to sweep forward (pixel 0 to end), false for reverse.
 * @param byRow       If true, reduces exposure by a factor of 4 (used for interlaced printing).
 * @param applyInvert Whether CFG.invertImage should apply to this data (see RowSource::wantsInvert).
 */

void doPrintBMPSliceSerpentine(Image4x &img, bool forward, bool byRow, bool applyInvert) {
  digitalWrite(PIN_EN, LOW);

  const float mm_per_pixel = MM_PER_PIXEL; 
  const float led_spacing = LED_SPACING_MM;
  const float step_mm = 1.0f;
  const long steps_per_1mm = lround_double(step_mm * STEPS_PER_MM_X);

  const float max_x_mm = (img.width - 1) * mm_per_pixel + 3.0f * led_spacing;
  const int total_steps = (int)(max_x_mm / step_mm) + 1;

  // printOriginStepsX shifts the whole sweep by the print-start offset (see
  // moveToOffset()) -- it's added here rather than relied on from wherever the carriage
  // physically sits, because every row re-drives X to this same absolute target.
  if (forward) moveToSteps(printOriginStepsX);
  else         moveToSteps(printOriginStepsX + lround_double(max_x_mm * STEPS_PER_MM_X));

  int sStart = forward ? 0 : total_steps - 1;
  int sEnd   = forward ? total_steps - 1 : 0;
  int sStep  = forward ? 1 : -1;

  const float expDiv = byRow ? 0.25f : 1.0f;

  for (int s = sStart; ; s += sStep) {
    if (eStopLatched || cancelRequested) break;
    float x_carriage = s * step_mm;
    uint32_t durations[4] = {0, 0, 0, 0};
    bool willFire[4] = {false, false, false, false};
    int activeCount = 0;

    for (int k = 0; k < 4; k++) {
      // (3 - k) ensures LED 3 has 0mm offset (Leading)
      // and LED 0 has a 21mm offset (Trailing)
      float x_led = x_carriage - (3 - k) * led_spacing;
      long x_led_mm = lround_double(x_led);
      
      // A pixel t is at t * mm_per_pixel.
      // We check if x_led matches any t * mm_per_pixel.
      // Since mm_per_pixel = 2.0, we check if x_led is even and >= 0.
      if (x_led_mm >= 0 && (x_led_mm % 2 == 0)) {
        int t = x_led_mm / 2;
        if (t < img.width && img.valid[ ROW_FOR_LED[k] ]) {
          uint8_t v = img.row[ ROW_FOR_LED[k] ][t];
          if (CFG.invertImage && applyInvert) v = 255 - v;
          // LED_SCALE compensates each LED's measured brightness difference (led_scales
          // in uv.cfg). It was loaded/saved/applied into the global but never actually
          // used in the exposure math, so the calibrated values silently did nothing --
          // each LED prints every 4th row, so a ~25% brightness spread shows up as
          // periodic row banding. Deliberately NOT applied in printCalibrationPattern:
          // that pattern exists to measure the raw per-LED response these scales are
          // derived from.
          const float dur_s = lutExposureFromByte(v) * LED_SCALE[k] * expDiv;
          if (dur_s > 0.0f) { 
            durations[k] = (uint32_t)(dur_s * 1000000.0f);
            willFire[k] = true; 
            ++activeCount; 
          }
        }
      }
    }

    if (activeCount > 0) {
      // LED 3 (k=3) is the leading LED with 0mm offset, so its target column is the
      // most representative "current column" for the whole sweep at this instant.
      int col = (int)(x_carriage / mm_per_pixel);
      if (col < 0) col = 0;
      if (col >= img.width) col = img.width - 1;
      char buf[32];
      snprintf(buf, sizeof(buf), "Col %d/%d", col + 1, img.width);
      drawStatusRow(willFire, String(buf));
      sendBatchToPrinthead(durations);
      waitForPrinthead();
    }

    if (s == sEnd) break;
    stepN(steps_per_1mm, forward);
  }

  digitalWrite(PIN_EN, HIGH);
}

/**
 * @brief Calibration pattern to isolate individual LEDs and reveal X-axis backlash.
 *
 * Rows 0-7: fires only LED 3 (the leading LED) at a fixed X target on alternating
 * forward/backward passes. Any offset between the forward-pass and backward-pass marks
 * is backlash. Rows 8-15: fires all 4 LEDs into 4 separate X bands (12mm apart) at
 * 33/66/100% of maxTimeSec, so each LED's exposure response can be read independently.
 *
 * @param maxTimeSec Exposure duration used as the 100% reference for the gradient test.
 */
void printCalibrationPattern(float maxTimeSec) {
  digitalWrite(PIN_EN, LOW);

  // Constants to match your machine's physical reality
  const float step_mm = 1.0f;
  const float max_x_mm = 65.0f; // Wide enough for all LEDs to clear their test zones
  const long steps_per_1mm = lround_double(step_mm * STEPS_PER_MM_X);
  const int total_steps = (int)(max_x_mm / step_mm) + 1;

  // We will print exactly 16 rows
  for (int row = 0; row < 16; ++row) {
    if (eStopLatched || cancelRequested) break;

    bool forward = (row % 2 == 0);

    if (forward) moveToSteps(0);
    else         moveToSteps(lround_double(max_x_mm * STEPS_PER_MM_X));

    int sStart = forward ? 0 : total_steps - 1;
    int sEnd   = forward ? total_steps - 1 : 0;
    int sStep  = forward ? 1 : -1;

    for (int s = sStart; ; s += sStep) {
      if (eStopLatched || cancelRequested) break;

      float x_carriage = s * step_mm;
      uint32_t durations[4] = {0, 0, 0, 0};
      bool willFire[4] = {false, false, false, false};
      int activeCount = 0;

      for (int k = 0; k < 4; k++) {
        // Using our confirmed physical X-axis mapping
        float x_led = x_carriage - (3 - k) * LED_SPACING_MM;
        long x_led_mm = lround_double(x_led);

        // ==========================================
        // TEST 1: THE BACKLASH "ZIPPER" (Rows 0-7)
        // ==========================================
        if (row < 8) {
          // We fire ONLY LED 3 (Top) at exactly X = 10mm.
          // Because we print bi-directionally, this will reveal backlash.
          if (k == 3 && x_led_mm == 10) {
            durations[k] = (uint32_t)(maxTimeSec * 1000000.0f);
            willFire[k] = true;
            activeCount++;
          }
        }
        // ==========================================
        // TEST 2: LED EXPOSURE GRADIENTS (Rows 8-15)
        // ==========================================
        else {
          // We space the LEDs out into 4 distinct blocks across the paper
          // LED 3 starts at 4mm, LED 2 at 16mm, LED 1 at 28mm, LED 0 at 40mm
          int target_base_x = 4 + (3 - k) * 12;

          // Print 3 pixels for each LED, scaling the exposure time based on maxTimeSec
          if (x_led_mm == target_base_x) {
            durations[k] = (uint32_t)(maxTimeSec * 0.33f * 1000000.0f); // 33% Density
            willFire[k] = true;
            activeCount++;
          }
          else if (x_led_mm == target_base_x + 2) {
            durations[k] = (uint32_t)(maxTimeSec * 0.66f * 1000000.0f); // 66% Density
            willFire[k] = true;
            activeCount++;
          }
          else if (x_led_mm == target_base_x + 4) {
            durations[k] = (uint32_t)(maxTimeSec * 1.00f * 1000000.0f); // 100% Density
            willFire[k] = true;
            activeCount++;
          }
        }
      }

      if (activeCount > 0) {
        drawStatusRow(willFire, String(F("R")) + String(row) + F(" X") + String(x_carriage, 0) + F("mm"));
        sendBatchToPrinthead(durations);
        waitForPrinthead();
      }

      if (s == sEnd) break;
      stepN(steps_per_1mm, forward);
    }

    if (eStopLatched || cancelRequested) break;

    // Move down 1 pixel (2mm) for the next row
    yMoveMM(MM_PER_PIXEL, true);
  }

  digitalWrite(PIN_EN, HIGH);
}