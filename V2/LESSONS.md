# What V1 taught

Every problem found in the V1 firmware (Mega + Nano, including the unmerged branches) and the July 2026 V2 scaffold,
and what V2 does about it. "Tested" means a PC test covers it, not that it ran on the machine.

## Light where it should not be

| V1 | V2 | Tested |
|---|---|---|
| Cancelling or timing out left the LEDs on: the Mega never sent the "off" command | Every way out of a print sends ABORT first. The head also switches off by itself 200 ms after the main board goes quiet, and a separate timer ends every exposure even if the head's program hangs. `Printer.cpp`, `HeadProtocol.cpp` | cancel, cut cable, emergency stop |
| Blank pixels were exposed when a table did not start at 0 (PR 5) | Blank is always dark. `PrintPlan.cpp` | yes |
| LEDs glowed faintly when off | Hardware: bleed resistors and clamp on the new driver. The head checks for current with everything off, at boot and when faults are cleared, and refuses to work if there is any | no |
| (self-check firmware) the boot check flashed the LEDs: with paper loaded that fogs it | Boot runs only the checks that light nothing | no |
| The Nano switched off when hot but did not tell the Mega, which printed on | Too hot is a latched fault the main board sees at once. Before that point the print pauses between exposures until the LEDs have cooled | pause |

## Wrong exposure

| V1 | V2 | Tested |
|---|---|---|
| The two boards disagreed about the "done" message (`S:0` or `S:0,temp`), so every exposure waited for a time-out | One file, `HeadLink.h`, defines every message. It is in both folders and the tests fail if the copies differ. Different versions refuse to print | yes |
| A late answer could be taken for the next one; a lost one ended the print | Requests are numbered and repeated until answered, and the head carries each out once: a lost answer cannot expose twice | noisy cable |
| LED scales were loaded and never used (PR 9) | `led_trim` is part of the plan | yes |
| The last rows got too few passes | The plan runs on until the last LED has passed the last row | yes |
| The head reported done without saying what it did | It returns the time and the measured current of each LED; both are checked | times |

## Wrong place

| V1 | V2 | Tested |
|---|---|---|
| No X/Y switches: zero was wherever the head was at power-up, and saved offsets went stale | Every print homes first. Old offsets are not imported | yes |
| Motor power could drop while the program went on counting | Switching the motors off, an emergency stop, or a driver that restarted all throw the position away | emergency stop |
| The second Y motor had to copy the first by hand | One timer steps both; each finds its own switch, and the search ends if the sides get more than 5 mm apart | yes, and a stuck switch |
| Changing the connector reversed the LED order, and 2 mm pixels and 7 mm spacing were built in | LED positions are plain numbers in the settings, in any order | yes |
| The head could go off the end of the axis | Far-end switches, a measured travel, and a check that the print fits before anything moves | yes |
| (July scaffold) a pressed home switch also blocked moving away from it | Only moves towards the switch look at it | yes |

## Uneven squares

| V1 | V2 | Tested |
|---|---|---|
| Neighbouring lines ran in opposite directions, so play in the screw moved every other line | One print direction by default, and every line is approached from the same side | yes, with 0.1 mm play |
| The gap depended on whether the head had come from above or below | Z always arrives going up | yes, with 0.06 mm play |
| LEDs were uneven, so a pixel needed several passes | One pass, a trim per LED set by measuring each square over a light sensor in the bed, and a test picture that shows each LED by itself. `LightScan.h` | match, dim |

## Z

| V1 | V2 | Tested |
|---|---|---|
| Searching for the bed had no limit | The search ends after `z_travel_um`; once homed, 3 mm below where the paper was | no |
| Stopping dead from speed loses steps | Z slows down after a switch or the probe trips and uses the exact position of that moment | yes |
| The head moved sideways while low | X and Y move for homing and parking only after the head has confirmed it is up | no |

## Speed

| V1 | V2 |
|---|---|
| Stepping with decimal arithmetic made Y slow | Whole-number ramps inside a timer interrupt |
| It stopped at every 1 mm, also where nothing was to be exposed | It stops only where an LED fires and skips empty lines |
| Setting up an exposure waited for the move to end | The head loads the next exposure, and adjusts Z, while X moves |
| For speed, the emergency stop was no longer looked at during moves | The interrupt looks at it before every step, at no cost in speed |

## Program trouble

| V1 | V2 |
|---|---|
| A "back" press was stored and cancelled the next move | One job at a time; keys pressed earlier are thrown away. Stopping takes BACK, then ENTER |
| A 64-byte receive buffer overflowed, and slow work came before the acknowledgement | Large buffers, and a separate task for the link |
| Text buffers without a limit ate the memory | The picture sits in PSRAM, messages have a fixed size |
| Saving settings added lines, so a key could be there several times | Written to a second file, checked, then swapped |
| Wi-Fi searched and restarted in a loop | It joins once at start, or opens its own network |
| Nobody could tell which version was running | Both boards print version and build date at start; the panel shows it |
| A print could be started from the web with nobody near | The web page only offers a print; the panel confirms |
