# V2 firmware

New firmware for the V2 electronics. V1 (Mega, Nano, CNC shield) is untouched in the other folders.

| Folder | What it is |
|---|---|
| `MainBoard/` | Main board, ESP32-S3: X/Y motion, SD card, panel, web page, runs the print |
| `PrintHead/` | Printhead board, ESP32-S3: LEDs, Z, CR Touch. This is the HeadSelfCheck bench firmware carried over; its commands still work |
| `tests/` | `run.sh` checks the calculations, `sim/run.sh` runs both boards' real code against each other on a PC |
| `testprints/` | Two pictures that show LED matching, square size and seams |
| `LESSONS.md` | What V1 taught, and where each lesson is handled |

**State: it compiles for both boards and passes the PC tests. The main board firmware has never run on a main board, and
the head changes have not been on the real head yet.** Treat the first power-up as a test.

## Build

Arduino IDE, ESP32 core **3.3.8**, library **U8g2**. Open `MainBoard/MainBoard.ino` or `PrintHead/PrintHead.ino`. Board
*ESP32S3 Dev Module* with USB CDC On Boot *Enabled*, Flash Size *8MB*, Partition Scheme *8M with spiffs*, PSRAM *QSPI PSRAM*.

    arduino-cli compile -b esp32:esp32:esp32s3:CDCOnBoot=cdc,FlashSize=8M,PartitionScheme=default_8MB,PSRAM=enabled V2/MainBoard

Both boards must run the same link version. If they do not, the main board says so and refuses to print. The
self-check firmware that is on the head now is an older version, so flash the head as well.

## Measure these first

The defaults are safe guesses, not measurements. The printer refuses to print until X and Y travel are known.

| What | Where | Default | How |
|---|---|---|---|
| Z steps per mm | head: `CONFIG usteps_per_mm` | 3200 | Right for the Tr8x1 screw with equal pulleys on its belt; otherwise times the pulley ratio. **A head that ran the self-check may still have 400 stored: set it.** Check with a ruler: `MOVE` |
| Probe height | head: `CONFIG probe_offset_um` | 3000 | LED aperture to paper at the moment the probe clicks |
| Z search limit | head: `CONFIG z_travel_um` | 25000 | The head keeps old values: one that ran the self-check may still have 60000 |
| Print gap | `z_gap_um` | 500 | Aperture to paper. Print `squares.bmp` at a few gaps and measure: see below |
| Lowest Z | head: `CONFIG z_min_um` | 300 | Above the lowest paper found. An older head may have 500 stored |
| X steps per mm | `steps_per_mm_x` | 1600 | 3200 / mm per turn (Tr8x2) |
| Y steps per mm | `steps_per_mm_y` | 320 | V1's value |
| LED positions | `led_x_mm`, `led_y_mm` | 0,8,16,24 / 0,2,4,6 | As they sit on the machine, X then Y, any zero point |
| Probe position | `probe_dx_mm`, `probe_dy_mm` | 0, 0 | From that same zero point |
| X/Y travel | `travel_x_mm`, `travel_y_mm` | 0 = refuse | Panel: Machine, Measure travel |

## Print quality

The priorities, in order: LEDs that match, so that one pass is enough; an even 2 mm square; a square whose size never
changes; prints up to 800 x 800 mm. What the firmware does for them:

- **One pass** (`passes` 1). Each pixel gets all its light from one LED, so the LEDs have to match. `passes` 4 averages
  them out instead, at four times the number of moves.
- **Same size everywhere.** All lines are printed in the same direction (`bidirectional` 0), Y only moves forward, and Z
  always arrives going up, so play in the screws shifts every square by the same amount and never changes the gap.
- **Large prints.** Paper height is measured at most `map_spacing_mm` (150) apart, up to 9 x 9 points.

**Matching the LEDs with the light sensor.** An AS7331 UV sensor (on its own small board, I2C 0x74) sits in the bed under a
0.3 mm pinhole. The firmware moves each LED's square across the pinhole in 0.25 mm steps, which gives all the light in
the square, its size, where it sits, and how even it is.

1. Wire the board's 3.3V, GND, SDA and SCL to the main board's I2C bus. `check` should say *light sensor found*.
2. Measure where the pinhole is and set `sensor_x_mm` and `sensor_y_mm`: the X and Y at which the head's zero point (the
   one `led_x_mm` is measured from) is over it. 2 mm off is fine, it is found and corrected. Every LED and the probe must be
   able to get there, so it needs about 31 mm from the home side in X and 13 in Y with the LEDs at their present places.
3. `sensor_probe_dx_mm` (8) is where the probe touches the plate, beside the pinhole.
4. No paper over it, room light low and steady. `light` measures all four and changes nothing. `lightmatch`, or Machine,
   *Match the LEDs* on the panel, measures them twice and sets `led_trim`. It changes nothing if the two rounds disagree by more
   than 1.5 %. It takes a few minutes.

The USB console shows a line for each LED; the whole map is `/light.csv` on the card and on the web page. Above 90 % for the
darkest spot is good. A square that *leans* (brighter to one side) has its LED beside its aperture. `light 0.8` measures
at a 0.8 mm gap, which shows how much the size depends on Z.

The first matching stores the weakest LED's dose as `light_ref`, and later ones match to that, so a print keeps its
exposure as the LEDs age. Set `light_ref 0` after changing the sensor, the diffuser, the LEDs, the aperture or the gap.
The sensor compares LEDs of the same type only: with another type, make a new exposure table.

**Matching by eye**, or to check the sensor. Print `led_match.bmp` (copy `testprints/*.bmp` to `/prints`) with a table that leaves the middle
gray well short of full density. The four columns are LED 1 to 4 on their own, and the patch on the right is all four
together. Scan it. If a column is too light, raise that LED's `led_trim`; too dark, lower it. Repeat until the stripes in
the patch are gone. Trim is finer than current: one current step is about 4 mA. Do it again after changing an LED, the
aperture or the LED height.

**Square size.** Print `squares.bmp` at gaps of 0.4, 0.5 and 0.6 mm. A square should be 2.0 mm, and a touching pair
should show neither a light nor a dark line. By geometry the square is aperture x (h + gap) / h, with h the LED to
aperture distance: for 2.0 mm at a 0.5 mm gap that is a 1.85 mm aperture at h = 6, 1.88 at 8, 1.90 at 10.

## First power-up of the main board

Motors unplugged and no paper until the step that says otherwise. Use the USB serial monitor; `help` lists the commands.

1. No 24 V yet. `check` should find both expanders, the display, the SD card and PSRAM. Drivers fail without 24 V: correct.
2. Press every button, every switch and the emergency stop, and look at `check`. Unplugged switches must show as *pressed*.
3. Plug in the head. `check` should pass *printhead*; `status` should show no bad frames.
4. 24 V on. `check` should pass *motor drivers*. `drivers` shows their registers.
5. Plug in X only, carriage in the middle. `home`, with a hand on the emergency stop. Wrong way: `set invert_x 1`.
   It stops only at the home switch, so stop it yourself if it runs away from it.
6. Plug in YL and YR. Both must drive the gantry the same way **before** it is attached: try them with the gantry
   loose, and use `invert_yl` / `invert_yr`. They are homed one by one, which squares the gantry.
7. `measure`, then check `jog x 100` against a ruler.
8. Head: `HOME` and `PROBE` on its own console with something soft under it, then `zprobe` from the main board.
9. Print a small picture with the LED supply off. Then with it on.

## Using it

The SD card is the V1 card: `/prints` (.bmp, 8 or 24 bit), `/calibrations` (16 exposure times in seconds),
`/config/uv.cfg`. A V1 `uv.cfg` is kept as `uv_v1.cfg` and a new one is written; its LED spacing, LED scales and offsets
describe the old head and are not taken over. **The old exposure tables load, but the LEDs are new: make new ones.**

The web page is at http://cyanotype.local (set `wifi_ssid` and `wifi_pass`), or on the printer's own network
*CyanoPrinter*, password `cyanotype`. Anyone on the network can use it unless `web_password` is set (user name
`printer`). It can offer a print and stop one. Starting takes ENTER on the panel, so somebody has looked at the bed.

If the Wi-Fi does not connect, the serial log says why: the reason, the signal, and whether the network was seen at all.
Type `wifi` on the main board to read it again. The head does the same for its own console. The password is never shown.
Both boards only have 2.4 GHz. They try once at start-up, so restart after changing a setting.

## Not done yet

Updates over Wi-Fi, the pixel editor, PNG files, exposing while moving.
