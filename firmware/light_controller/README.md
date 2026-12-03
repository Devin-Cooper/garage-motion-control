# Garage light controller manual

This sketch runs on a ProMicro-style nRF52840 board and is built in one of two roles:

- The **primary** is the light controller. It reads an LD2420 radar, a JP button and a bypass switch, and controls the lights by transmitting the light remote's 2407 MHz packets itself.
- The optional **secondary** carries a second radar for a blind spot. It reports presence to the primary over a private 2476 MHz link, stays plugged into a computer, and acts as the console and data logger for both boards.

The primary is meant to be the only transmitter for the lights: the handheld remote is not used alongside it. Every packet it sends uses group byte `30` (all groups), and its packet counter starts at 0 at boot.

**Status.** The single-board controller has run on a bench. The link, the remote console, saved settings and logging build and pass their native tests but have not yet run on hardware, and adding the link rewrote the light transmit driver, so the current primary image has not been run on hardware either. The [first power-up checklist](#first-power-up-checklist) at the end of this manual is the set of checks that still needs real boards.

| | Primary | Secondary |
| --- | --- | --- |
| Radar and presence detector | Yes | Yes |
| Light machine, transmitter, JP button, bypass switch, status pixel | Yes | No |
| Link | Listens and answers polls | Polls every 100 ms |
| USB console | Its own commands | Its own commands, plus `p <command>` forwarded to the primary |
| Log rows | Queued and sent in answers | Printed on USB with the primary's |

## Wiring

### The board

Front view of the board, components facing you and USB-C at the top. The labels are the board's silkscreen: `008` is Nordic P0.08, and so on. [board_profile.h](board_profile.h) uses these native Nordic GPIO numbers; the [board variant](variant/variant.cpp) maps them to Arduino pin indices, adds P0.31 for the pixel, and skips the Feather LED and power initialisation.

```text
                       USB-C
                 ┌─────────────┐
                 B-           B+
 to radar RX ◄── 006         RAW
 radar OT1 ────► 008         GND ── common ground
                 GND         RST
                 GND         VCC ── check regulated 3.3 V
 spare           017         031 ──► status pixel DIN
 spare           020         029 ◄── radar OT2
 JP button ────► 022         002
 bypass ───────► 024         115
                 100         113
                 011         111
                 104         010
                 └─────────────┘
```

The compile target is the Adafruit Feather nRF52840 with this variant. It uses the Adafruit core's USB stack and its SoftDevice memory layout; the SoftDevice is never enabled, and [radio_nrf.cpp](radio_nrf.cpp) drives the radio registers directly. The boards used here carry the nice!nano build of the Adafruit nRF52 bootloader (UF2 bootloader 0.6.0) with SoftDevice S140 6.1.1. Confirm your board and its bootloader before flashing.

### Primary

| Function | Pad | Connection |
| --- | --- | --- |
| Radar data | 008 / P0.08 | LD2420 J2 OT1 to the controller, 115200 baud on module firmware v1.6.1 |
| Radar commands | 006 / P0.06 | Controller TX to LD2420 J2 pin 4 (RX) |
| Radar OT2 | 029 / P0.29 | LD2420 J2 pin 5 to the controller. Presence level on v1.6.1, serial on older firmware. |
| JP button | 022 / P0.22 | Momentary, normally open, to GND. An internal pull-up makes a press read LOW. |
| Bypass switch | 024 / P0.24 | Maintained contact to GND. Closed (LOW) selects normal timeouts, open (HIGH) selects extended timeouts. |
| Status pixel | 031 / P0.31 | Data in of one WS2812-type pixel. Share GND. See the caution below. |
| Spare | 017, 020 | Leave open. |

```mermaid
flowchart LR
    Supply["Regulated 3.3 V"] -->|"J2 pin 1 / 3V3"| Radar["LD2420"]
    Ground["Common GND"] ---|"J2 pin 2 / GND"| Radar
    Ground ---|"GND"| MCU["nRF52840 board"]
    Radar -->|"J2 pin 3 / OT1 to 008, UART 115200"| MCU
    MCU -->|"006 TX to J2 pin 4 / RX, commands"| Radar
    Radar -->|"J2 pin 5 / OT2 to 029, presence on v1.6.1"| MCU
    Ground --- JP["Momentary JP button"] ---|"022, internal pull-up"| MCU
    Ground --- Bypass["Bypass switch"] ---|"024, internal pull-up"| MCU
    MCU -->|"031 to DIN"| Pixel["Status pixel"]
    Ground ---|"GND"| Pixel
```

- Power the board over USB for bring-up. Measure VCC to GND on your board before connecting the radar. Power the radar from VCC only after confirming 3.3 V and enough regulator capacity, or use a separate regulated 3.3 V supply that shares GND.
- Connect all five J2 pins. On module firmware v1.6.1 (the module used here), OT1 carries serial reports and command replies and OT2 the presence level. On firmware v1.5.2 and older, OT2 carries serial at 256000 baud and OT1 the presence level; the controller tries both. The module takes commands on RX either way. ESPHome's LD2420 documentation lists the [pin roles by firmware](https://esphome.io/components/sensor/ld2420/#module-pinouts).
- Without a bypass switch, fit a jumper from 024 to GND for normal timeouts.
- **Status pixel caution.** The pixel output has not been tested with a pixel fitted. In the one attempt, with the pixel powered from `RAW` (5 V), the board dropped off USB the moment the firmware first drove 031 low and needed its bootloader to recover. This was not diagnosed. If you fit a pixel, power it from `VCC` (3.3 V), not `RAW`, and check the data line is not at 5 V before connecting it. The controller runs normally with 031 left unconnected.

### Secondary

The secondary's radar is wired exactly like the primary's, to the same five pins: 3.3 V, GND, OT1 to 008, OT2 to 029 and RX from 006. Nothing is connected to 022, 024 or 031 on the secondary. It is powered from USB and stays plugged into the computer that runs the logging tool.

## Building and flashing

### Prerequisites

Arduino CLI with the Adafruit nRF52 core 1.7.0 and the Adafruit NeoPixel library. On Apple silicon the core's compilers are Intel binaries and need Rosetta. The DFU upload tool, `adafruit-nrfutil`, comes with the core.

### Build

From the repository root, the first argument selects the role. Any further arguments pass through to `arduino-cli compile`, for example `-j 4` to limit parallel jobs.

```sh
sh firmware/light_controller/build.sh primary
sh firmware/light_controller/build.sh secondary
```

Objects go to `build/primary` or `build/secondary` (ignored by git). After a successful compile the script copies the DFU package to `build/<role>/garage-<role>.zip` (and the `.hex`, and a `.uf2` if the core made one, under the same name) and prints the paths. Without a role it prints a usage line and exits 2.

### Native tests

```sh
sh firmware/light_controller/tests/run.sh
SANITIZE=1 sh firmware/light_controller/tests/run.sh
```

`tests/run.sh` builds and runs one native test per pure unit, from the frame builder and the light machine to the link packets, the radio owner and a simulated pair of boards over a lossy channel, and prints `all native tests ok`. With `SANITIZE=1` every test is also built with AddressSanitizer and UndefinedBehaviorSanitizer. Run it on its own, not while a firmware build is running. Neither command touches a board.

### Flash

The two boards run different images built from this one sketch. **The primary image transmits to the lights at power-up** (it sends the boot Off at once), so never flash it to the secondary. Plug in one board at a time, find its port with `arduino-cli board list`, and flash its own package with the Adafruit serial DFU method:

```sh
NRFUTIL="$HOME/Library/Arduino15/packages/adafruit/hardware/nrf52/1.7.0/tools/adafruit-nrfutil/macos/adafruit-nrfutil"

# The primary (the board wired to JP, bypass and the pixel): only its port, only its package.
NRF_PORT=/dev/cu.usbmodemPRIMARY
"$NRFUTIL" dfu serial --package build/primary/garage-primary.zip --port "$NRF_PORT" \
  --baudrate 115200 --singlebank --touch 1200

# The secondary (radar only): its own port and package.
NRF_PORT=/dev/cu.usbmodemSECONDARY
"$NRFUTIL" dfu serial --package build/secondary/garage-secondary.zip --port "$NRF_PORT" \
  --baudrate 115200 --singlebank --touch 1200
```

The `NRFUTIL` path is where Arduino CLI installs the core on macOS; replace the two port names with the ones `arduino-cli board list` shows. If the port disappears during the reset, run `arduino-cli board list` again and repeat the upload on the bootloader's port without `--touch 1200`. The boards used here have no reset button: touching the `RST` pad to the `GND` pad twice in quick succession enters the bootloader. Check for `Device programmed`.

Then open the board's USB console at 115200 baud with any serial terminal (for example `arduino-cli monitor -p <port> --config baudrate=115200`) and send `status`. The first line must be `role=primary` on the primary and `role=secondary` on the secondary; each board also prints its `role=` line at the end of start-up. If a board shows the wrong role, move it out of the lights' reach and flash the right package before doing anything else.

## Operation

### Light states

The light machine has one state at a time. A state changes when its sequence is requested, so the state means "what has been commanded".

| State | Sends on entry | Leaves when |
| --- | --- | --- |
| `booting` | Off | The Off finishes: `off`. A JP press goes to `jp` and replaces the boot Off. Presence is ignored until the boot Off is done. |
| `off` | nothing | Presence: `bright` (sends On). JP press: `jp`. |
| `bright` | On from `off` or `settling`, Confirm from `dim` | Idle reaches the dim threshold: `dim`. Idle reaches the off threshold: `shutting-down`. JP press: `jp`. |
| `dim` | Nightlight | Presence: `bright`. Idle reaches the off threshold: `shutting-down`. JP press: `jp`. |
| `jp` | Nightlight, 300 ms gap, Temperature Down held 5 s | Idle reaches the off threshold: `shutting-down`. Presence and further JP presses refresh the idle clock. |
| `shutting-down` | Confirm, 500 ms gap, Off | The sequence finishes: `settling`. JP press: `shutting-down-then-jp`. |
| `shutting-down-then-jp` | nothing new; the shutdown continues | The sequence finishes: `jp`. |
| `settling` | nothing | After 3 s: sends Off and becomes `off`. Presence before then: `bright`. JP press: `jp`. |
| `lockout` | Confirm, 500 ms gap, Off | The sequence finishes: `lockout-wait`. Presence is ignored. JP press: `jp`. |
| `lockout-wait` | nothing | After 5 s: sends Off and becomes `off`. Presence is ignored. JP press: `jp`. |
| `paused` | whatever the manual command asked for | `resume`, a JP press, or bypass switched to normal: `booting`. A pause started over the link also ends this way after 5 min without a further link command. |

### Timeouts

"Idle" is the time since the idle clock was last refreshed. Presence refreshes it continuously and every JP press refreshes it. The thresholds depend on the bypass switch at the moment they are checked, and the off threshold is checked before the dim threshold.

| | Normal (switch closed) | Extended (switch open) |
| --- | --- | --- |
| Dim after idle | 60 s | 50 min |
| Off after idle | 120 s | 60 min |

### JP button and bypass switch

- **JP** asks for a warm nightlight: Nightlight, then Temperature Down held for 5 s. It stays in `jp` until the off threshold passes with no presence or JP press.
- **Bypass switched to normal** from `bright`, `dim` or `jp` goes to `lockout` and replaces any sequence in progress with the shutdown. From `shutting-down` or `shutting-down-then-jp` it goes to `lockout` and lets the shutdown in flight finish; a pending JP is dropped. From `settling` it goes to `lockout-wait` with nothing sent. Elsewhere it does nothing. Switching to extended only changes the thresholds.
- **Debounce.** Both inputs debounce for 35 ms (`Debouncer::SettleMs` in [inputs.h](inputs.h), the one constant for both): a level change counts once the raw signal has held for 35 ms. The level read at boot is the starting level and raises no event, so JP held at power-up does not start JP mode; it must be released and pressed again.
- In one loop pass a finished sequence is handled first, then a bypass edge, then a JP edge. One input event is handled per pass; a queue of 8 holds the rest, and a full queue drops and counts the new event.
- JP presses, bypass to normal and manual commands replace the sequence in progress after the frame in flight. Other sending transitions wait until the transmitter is idle.

### Transmitting

- Each step is sent as repeated frames every 3.906 ms: 60 repeats for a tap (0.23 s) and 1280 for the Temperature Down hold (5 s). If the radio has not finished a frame 10 ms after it started, it is reset, `radio_faults` counts it, and sending continues.
- The radio needs the crystal clock to transmit on frequency. The USB stack stops that clock when USB is unplugged, so before each frame the radio checks it. If it is stopped, the radio restarts it, counts the restart in `hfclk_restarts`, and sends the held frame as soon as the clock runs. If the clock does not come back within the 10 ms frame watchdog, the frame is dropped and counted in `radio_faults`. Unplugging USB while the controller keeps running from another supply is expected to add one. A frame already in flight at the moment the crystal stops is sent off frequency and is not counted.

### Presence

The controller asks the radar for energy mode and decides presence from the per-gate energies of gates 0 to 12; the module's own presence flag is only a cross-check (`disagreements`). A frame is active when any gate exceeds its trigger (see [Detector triggers](#detector-triggers)). Presence becomes true when 3 of the last 5 frames are active, and false when no gate has exceeded 75% of its trigger for 2 s. No valid report for 2.5 s makes the radar stale and presence false. If reports arrive that are not energy frames, energy mode is requested again, at most once every 5 s, and only while the radar link is locked and no `radar` command is waiting for its reply. The radar task queues up to 16 reports for the main loop and counts the ones it has to drop.

On the primary, presence from the secondary (see [The radio link](#the-radio-link)) is merged with its own: either one counts.

### Status pixel

The pixel runs at 50% brightness and is updated only between radio frames.

| State | Colour |
| --- | --- |
| `booting` | White |
| `off` | Green |
| `bright` | Blue |
| `dim` | Yellow |
| `jp` | Magenta |
| `shutting-down`, `shutting-down-then-jp`, `settling` | Orange |
| `lockout`, `lockout-wait` | Red |
| `paused` | Cyan |

With extended thresholds active the colour blinks 1 s on and 1 s off. With the radar stale or not in energy mode the colour alternates with red every 250 ms (with dark when the colour is already red); this overrides the slow blink.

## USB console

Open the board's USB serial port at 115200 baud and send one command per line. The primary takes the light commands, `remote`, `status`, `radar ...` and `detect ...`. The secondary takes `status`, `radar ...`, `detect ...` and `p <command>`, which runs a command on the primary. A line the board does not recognise gets a reply starting with `error` (`error unknown command; commands: ...`), and so does every other failure (a line too long for the console buffer gets `error command too long`), so a program can tell success from failure by the first word. On the primary each state change prints one line such as `61234 state bright -> dim (tick)`, naming the cause: an event (`JpPressed`, `BypassToNormal`, `BypassToExtended`, `SequenceDone`, `Resume`), `tick` for presence and time, or `manual`. USB output is buffered and never blocks; a slow or absent reader loses whole lines, which are counted in `dropped_usb_lines`.

### Light commands (primary)

| Command | Effect |
| --- | --- |
| `cancel` or `0` | Stop after the frame in flight and pause automation |
| `off` or `2` | Tap Off and pause automation |
| `resume` or `a` | Leave the pause: the machine restarts at `booting`, which sends Off |
| `1`, `3` to `9` | Tap a button and pause automation: On, Confirm, BrightnessUp, BrightnessDown, TemperatureUp, TemperatureDown, Cycle, Nightlight |
| `10` to `14` | Reply `error group buttons were removed` |

TemperatureDown (`7`) holds for 5 s (1280 repeats); the others are 60-repeat taps. A manual command replaces any sequence in progress. A JP press or switching bypass to normal also leaves the pause. The numbering follows the original relay sketch in `References/garage_remote/`.

### `remote on` and `remote off` (primary)

Use or ignore the secondary's presence. The change takes effect at once and marks the settings `overrides`; `detect save` keeps it across a reset, otherwise remote presence is on again after a reset. On the secondary these reply `error remote is a primary command`.

### `status`

On the primary:

```text
role=primary
state=<name> deadline_ms=<n> override=<0|1> jp=<0|1>
sequencer=<idle|sending|gap> step=<n> counter=<n> radio_faults=<n> dropped_events=<n> rejected_starts=<n> hfclk_restarts=<n>
radar=<live|stale> energy_mode=<0|1> presence=<0|1> trigger_gate=<n> trigger_energy=<n>
frames=<n> dropped_reports=<n> disagreements=<n> dropped_usb_lines=<n>
remote=<on|off> heard_ms=<n|never> remote_presence=<0|1> remote_gate=<n> remote_energy=<n>
accepted=<n> answers=<n> rej_length=<n> rej_version=<n> rej_kind=<n> rej_check=<n> stale=<n> retired=<n> rssi=<dBm> crc_rejects=<n> link_faults=<n> rearms=<n> max_switch_us=<n>
max_pass_us=<n> dropped_radar_results=<n> answers_late=<n> answers_abandoned=<n> answers_refused=<n>
clear_peak_g0_to_g15=<16 values>
uart=OT<1|2> baud=<n> lock=<0|1> ot1_level=<0|1> ot2_level=<0|1>
energy_g0_to_g15=<16 values, or unavailable>
```

On the secondary:

```text
role=secondary
radar=<live|stale> energy_mode=<0|1> presence=<0|1> trigger_gate=<n> trigger_energy=<n>
frames=<n> dropped_reports=<n> disagreements=<n> dropped_usb_lines=<n>
link=<up|lost> polls=<n> answers=<n>
accepted=<n> rej_length=<n> rej_version=<n> rej_kind=<n> rej_check=<n> stale=<n> retired=<n> rssi=<dBm> crc_rejects=<n> link_faults=<n> rearms=<n> max_switch_us=<n>
p_inflight=<0|1> dropped_replies=<n> max_pass_us=<n> dropped_radar_results=<n>
primary_state=<state> primary_flags=0x<hex>      (or primary=unknown before the first answer)
uart=OT<1|2> baud=<n> lock=<0|1> ot1_level=<0|1> ot2_level=<0|1>
energy_g0_to_g15=<16 values, or unavailable>
```

| Field | Meaning |
| --- | --- |
| `state`, `deadline_ms` | Light state, and milliseconds to its next time-driven step (0 if none) |
| `override`, `jp` | Bypass switch open (extended timeouts), JP button pressed |
| `sequencer`, `step`, `counter` | Transmitter state, step within the sequence, the packet counter |
| `radio_faults` | Frames the 10 ms watchdog had to reset or drop |
| `dropped_events` | Input events lost because the queue of 8 was full |
| `rejected_starts` | Sequences the transmitter refused because it was busy; should stay 0 |
| `hfclk_restarts` | Times the crystal clock was found stopped and restarted |
| `radar`, `energy_mode`, `presence` | Radar reports arriving, in energy mode, and the detector's decision |
| `trigger_gate`, `trigger_energy` | The gate and energy of the frame that last asserted presence |
| `frames`, `dropped_reports`, `disagreements` | Energy frames seen, reports the radar task had to drop, frames where the module's own flag disagreed |
| `dropped_usb_lines` | Lines lost because USB had no room |
| `remote`, `heard_ms` | Remote presence enabled; milliseconds since the last accepted poll, or `never` |
| `remote_presence`, `remote_gate`, `remote_energy` | The secondary's presence as used now, and its last trigger gate and energy |
| `polls` (secondary) | Polls built |
| `answers` | Primary: answers handed to the radio. Secondary: answers accepted (the same count as `accepted` on the next line). |
| `accepted` | Packets that passed every check: polls on the primary, answers on the secondary |
| `rej_length`, `rej_version`, `rej_kind`, `rej_check` | Packets that failed the length, version, kind or CRC-16 check |
| `stale`, `retired` | Packets with an old counter; packets from a replaced session |
| `rssi` | Signal strength of the last accepted packet |
| `crc_rejects` | Packets the radio's hardware CRC refused |
| `link_faults` | Radio resets the link needed |
| `rearms` | Times the receiver had waited 1 s without a packet and was stopped and armed again. Not a fault; on the primary it is expected while the secondary is off. |
| `max_switch_us` | Longest time a light frame waited for the radio to leave the link; should stay under 2000 |
| `max_pass_us` | Longest interval between the starts of two main-loop passes since it was last reset. A `status` typed on the board's own USB resets it; a forwarded `p status` reads it without resetting. |
| `dropped_radar_results` | Radar replies for USB replaced by a newer one before USB had room |
| `answers_late`, `answers_abandoned`, `answers_refused` | Answers built but not sent: still waiting at the 10 ms deadline, given up because light work started, or the radio was not free when due |
| `p_inflight`, `dropped_replies` | A forwarded command is in flight; framed replies dropped because USB had no room for the whole reply |
| `primary_state`, `primary_flags` | From the last answer. Flag bits: 0x01 local presence, 0x02 remote presence in use, 0x04 radar live, 0x08 energy mode, 0x10 override, 0x20 JP, 0x40 remote enabled, 0x80 paused. |
| `clear_peak_g0_to_g15` | Per-gate peak energy while presence was false |
| `uart`, `baud`, `lock` | Which OT pin and baud rate carry valid reports, and whether the stream is locked |
| `ot1_level`, `ot2_level` | Instant digital level of each OT pin; the non-serial one is the module's presence output |
| `energy_g0_to_g15` | Latest per-gate energies |

`max_pass_us` and `max_switch_us` come from the fine clock and have a resolution of about 31 us. If the board profile is invalid or the radar task cannot start, the primary's `status` prints `role=primary`, then `control=stopped reason=<invalid_profile|radar_service_failed> dropped_usb_lines=<n> max_pass_us=<n>` and the radar lines, and the controller does not transmit.

### Radar commands

`status` shows which OT pin carries valid reports. The controller starts on OT1 at 115200 and alternates with OT2 at nominal 256000 every 1.8 s until it sees a valid report; after 2.5 s without reports it searches again. Commands use the locked port's baud rate on pad 006.

| Command | Result |
| --- | --- |
| `radar read` | Module firmware, active gate range, hold time, and moving and still thresholds for all 16 gates. Save this output before changing anything. |
| `radar mode energy` | Ask for per-gate energies (module firmware 1.5.4 or newer). The controller also asks for this itself. |
| `radar mode simple` | Return to simple presence and range reports. The controller then treats the radar as unhealthy and asks for energy mode again within 5 s. |
| `radar window MIN MAX HOLD_S` | Set the module's gate window and hold time. MIN below MAX, both 0 to 15. |
| `radar gate N MOVE STILL` | Set the module's moving and still thresholds for gate N (0 to 15) |

A radar command replies `radar command accepted` at once and prints the radar's result when it arrives; `error radar busy` means another radar command is still running, and `error no locked radar stream` means there is no radar to talk to. While a radar command runs, that board's ordinary radar reports stop (up to about 7 s for `radar read`). Window and threshold writes check the values the module reads back; if a reply or readback fails, run `radar read` before retrying. If reports arrive but commands time out, check continuity from 006 to J2 RX and the shared ground. If neither OT pin produces reports, check 3.3 V, ground and both OT connections.

The module's own thresholds only affect its cross-check flag in energy mode. What decides presence is the detector triggers below.

### Detector triggers

The detector triggers are the per-gate energy table in [presence_detector.h](presence_detector.h). The table starts from the compiled-in defaults and can be changed at run time on either board. The release level (75% of each trigger), the 3-of-5 assert rule and the 2 s release time stay compiled in.

| Command | Result |
| --- | --- |
| `detect show` | Four lines: `source=` (`defaults`, `overrides` or `saved`), `range=FIRST-LAST`, `trigger_g0_to_g15=` with the 16 triggers, and `saved_record=` (see [Saved settings](#saved-settings)) |
| `detect gate N TRIGGER` | Set gate N (0 to 15) to TRIGGER (1 to 65535). Takes effect at once; kept in RAM only. Replies `detect ok`. |
| `detect range FIRST LAST` | Set the gates considered, 0 to 15, FIRST not above LAST. RAM only. Replies `detect ok`. |
| `detect defaults` | Restore the compiled-in table and range in RAM. Replies `detect ok`. |
| `detect save` | Write the current triggers and range (and on the primary the `remote` setting) to this board's flash. Replies `saved`, `error save failed`, or `error busy, retry`. |

Numbers are plain decimal digits. A malformed or out-of-range command replies `error use detect ...` or `error detect settings rejected` and changes nothing. A change restarts the 3-of-5 assert window but not the current presence state, and is lost at reset unless saved. From the secondary's console, `p detect ...` tunes the primary's detector and `detect ...` the secondary's own.

## The radio link

The secondary polls the primary every 100 ms on 2476 MHz, separate from the light frames on 2407 MHz. Packets are Nordic proprietary 1 Mbit/s with a 24-bit hardware CRC, and every payload also carries a CRC-16 that the firmware checks; a packet that fails any check is discarded whole and counted. There is no encryption or authentication.

- **Answers.** The primary takes a poll on the first loop pass after it ends and answers 1.5 ms later, so the secondary's receiver is ready. An answer not started within 10 ms of taking its poll is dropped. The secondary listens for 20 ms after each poll and prints `link up` or `link lost` when the link changes (lost after 3 s without an accepted answer).
- **Remote presence.** While the secondary's last accepted poll is under 3 s old and reports presence with its radar live and in energy mode, the primary treats the garage as occupied. With the secondary absent or `remote off`, the primary behaves as it does on its own.
- **Light frames come first.** The radio leaves the link for the whole of every light sequence, so polls during a sequence are not heard. A light frame due while the radio is on the link starts within 2 ms. After the 5.5 s JP sequence the secondary reads as absent for about 0.1 s, which does not affect the lights.

What to expect on a working link: `accepted` rising on both boards, the `rej_` counters and `crc_rejects` near zero, `link_faults` and `radio_faults` at 0, `max_switch_us` under 2000, and on the secondary `answers` close to `polls`. If answers lag well behind polls while the primary's `answers` keeps rising, the secondary's main loop is taking longer than about 1.4 ms per pass, and the primary's answer delay (`AnswerHold::DelayUs` in [answer_hold.h](answer_hold.h)) needs raising.

### Commands over the link

On the secondary, `p <command>` runs `<command>` (at most 80 characters) on the primary as if typed at the primary's console. Every primary command works this way, including `p status`, `p radar read`, `p detect ...`, `p remote off` and the light buttons. One `p` command runs at a time, and a command runs at most once. As soon as the line is accepted the secondary prints `R,<n>,sent`, where `<n>` is its command number (1, 2, ... since it started). The whole reply comes back over the link and is printed framed:

```text
R,<n>,begin
<the reply lines, as the primary's console would print them>
R,<n>,end,<byte count>,<CRC>
```

The byte count and CRC (CRC-16/KERMIT, four uppercase hex digits) cover the reply text exactly as the primary produced it, each line ending in a newline; a command with no output gives `R,<n>,begin` then `R,<n>,end,0,0000`. A reply line that would itself read as a frame or log line (`R,` or `L,` after any leading spaces) is printed with one extra leading space; remove it before checking the CRC. A reply that is printed is always whole: if the USB buffer cannot take it, the secondary waits up to 2 s for room, then drops it and counts it in `dropped_replies`. State-change lines on the primary are never part of a reply.

**Tagged form.** A program can send `p:<tag> <command>`, where `<tag>` is 1 to 8 characters from `0-9`, `A-Z` and `a-z` followed by exactly one space. It then gets `R,<n>,sent,<tag>` when the line is accepted or `R,0,refused,<tag>,<message>` when it is not, so it can tie the acceptance to the line it sent and take only frames numbered `<n>`. The tag is not sent to the primary and does not count toward the 80 characters. A malformed tag gets `error use p <command> or p:<tag> <command>` and nothing is sent. The logging tool uses this form. A bare `p` is not forwarded and gets the local unknown-command line.

A command that fails after it was sent prints one line `R,<n>,error,<message>`:

| Message | Meaning |
| --- | --- |
| `error no reply from primary` | No answer named the command for 10 s. It may or may not have run. |
| `error primary command timed out` | The command was in flight for 30 s. It may or may not have run. |
| `error primary restarted, outcome unknown` | The primary's session changed. It may or may not have run; it is not resent. |
| `error primary rejected the command` | The primary refused it (an older or reused command number, or unprintable text). |
| `error reply damaged` | The reply failed its CRC. |

A `p` line that cannot be sent prints `R,0,error,<message>` (or `R,0,refused,<tag>,<message>` for a tagged line; 0 is never a command number). The message is `error primary command in progress`, `error no link to primary` (no answer accepted in the last 3 s), `error command too long`, `error command text not allowed` (empty or not printable ASCII), or `error restart the secondary` (65535 commands sent). A command the primary does not recognise, or a light button it refuses (`p 10`), comes back as a normal framed reply whose text starts with `error`.

A forwarded `radar ...` command replies `radar command accepted` and then the radar's result in the same reply. The result of the primary's own automatic energy-mode request is printed on the primary's USB only when it starts with `error`.

**Pauses over the link.** A manual light command over the link (`p 1`, `p off`, `p cancel` and the other buttons) pauses automation exactly as over USB. Because nobody may be at the primary to type `resume`, a pause started by a link command ends by itself 5 minutes after the last link command of any kind, with the same `Resume` event (the machine sends Off and starts again from `booting`). A later manual command from the primary's own USB turns this off; that pause waits for `resume`, a JP press or bypass to normal.

## Log lines

Both boards make log rows. The secondary prints its own and the primary's on its USB, one per line:

```text
L,<unit>,<counter>,<uptime_ms>,<kind>[,<field>...]*<CRC>
```

`<unit>` is `P` (primary) or `S` (secondary). `<counter>` is that unit's own row counter (0 to 65535, then 0 again), shared by every kind; a jump means rows were lost. `<uptime_ms>` is that unit's `millis()`. `<CRC>` is CRC-16/KERMIT of every character before the `*`, in four uppercase hex digits; a line that fails it, or does not have this shape, is to be discarded whole. Example: `L,S,5,1234,off*9E52`.

| Kind | When | Fields |
| --- | --- | --- |
| `sec` | Every second | `present` (0/1), `frames` (radar energy frames in the second, at most 255), then the peak energy of gates 0 to 15 in the second (18 fields) |
| `on` | Presence asserted | trigger gate, trigger energy |
| `off` | Presence released | none |
| `radar` | Radar link changes | `live` or `stale` |
| `light` | Primary light state change | from state, to state (the names `status` uses), cause: `tick`, `manual`, `JpPressed`, `BypassToNormal`, `BypassToExtended`, `SequenceDone` or `Resume` |
| `link` | Secondary link up or lost | `up` or `lost` |
| `set` | A setting changed | one field: `gate N T`, `range F L`, `defaults`, `saved`, and on the primary `remote on` or `remote off` |
| `stats` | Every 60 s | `accepted`, `answers` (answers handed to the radio), `rej_length`, `rej_version`, `rej_kind`, `rej_check`, `stale`, `queue_dropped`, `rssi` (signed dBm of the last accepted packet), `polls` (polls built), `crc_rejects`, `link_faults`, `retired` (13 fields; each counter is the low 16 bits of its value). `answers` and `queue_dropped` are 0 on the secondary, `polls` is 0 on the primary. |
| `boot` | Start-up | `primary` or `secondary`, the link session in 8 hex digits, settings source `defaults`, `overrides` or `saved` |

The primary prints none of these on its own USB. It queues up to 16 rows (roughly 10 to 16 s on an idle primary, which makes one `sec` row a second), dropping the oldest when full (`queue_dropped`), and puts as many as fit into each answer after the reply chunk. A row is sent once: a row in an answer that is not heard is lost and shows as a jump in the `P` counter. The secondary checks every record before printing it, and a record that fails discards the rest of that answer's records.

The primary makes its `boot` row once the JP power-up hold is decided (in the first loop pass, or up to 0.5 s after power-up while JP is held), so its settings source is the one in use. The secondary makes its `boot` row at the end of start-up, after its saved record is read. At start a board makes `on` if presence is already asserted and `radar live` if the radar is already live; after that `on`, `off` and `radar` appear only on a change. The first `sec` row comes 1 s and the first `stats` row 60 s after the first loop pass. A log line the USB buffer cannot take is dropped whole and counted in `dropped_usb_lines`.

The root README describes the [logging tool](../../README.md#the-link-logging-tool) that records these lines on a computer.

## Saved settings

Each board keeps one record in one page of its own flash (0xED000, the first page of the core's user-data region; the core's file system is not used). Nothing writes it except `detect save`. `detect defaults` followed by `detect save` makes the compiled-in table permanent again.

At boot each board starts on the compiled-in defaults and reads the page without writing anything. A record is used only if it has the expected format version and role (a primary never loads a secondary's record), passes the range checks and matches its CRC. The boot line `settings source=... saved_record=...` and the last line of `detect show` report what happened: `ok`, `blank` (never saved), `bad_version`, `bad_role`, `bad_range`, `bad_check`, and on the primary also `ignored` (JP held, below), `pending` (the hold is not decided yet) or `skipped` (a valid record was not applied because the settings had already been changed from the console). With anything but `ok` the board runs on the defaults.

**A save stalls the whole board** for one page erase and a short write, up to about 0.1 s, with interrupts blocked: no light frame, input or radar byte is serviced, and the radar frame in flight is lost and resynchronised. A JP press or bypass change still held, or presence still asserted, when the stall ends is seen then; one that starts and ends entirely inside the stall is missed. The primary therefore refuses `detect save` with `error busy, retry` while a light sequence is running and in any state other than `off`, `bright`, `dim` and `jp`. The secondary saves at any time. On either board a second `detect save` within 2 s of the last attempt is refused with `error busy, retry`, so saves cannot stack their stalls. A failed save replies `error save failed`, leaves either the previous valid record or none, and never replies `saved`.

The stall has not been measured on a board yet. Stage 2 of the [first power-up checklist](#first-power-up-checklist) measures it; if it is 150 ms or more, or anything fails to recover by itself, do not use `detect save` on that board.

**JP held at power-up** ignores the primary's saved record for that boot. This is the way out of a bad saved setting without USB. It never delays start-up: the primary starts on the defaults and sends the boot Off at once either way. If JP is not pressed at power-up, the saved record is applied in the first loop pass. If it is pressed and then released, the record is applied once JP has read released continuously for 35 ms. If it is still pressed at 500 ms, the record is ignored (`saved_record=ignored`) and the board runs on the defaults until the next reset; the record stays in flash. A setting changed from the console before the hold is decided is kept, and the saved record is then not applied (`saved_record=skipped`).

## Placing two radars in one room

Both LD2420 modules sweep the same 24 GHz band and have no channel setting, and a false positive on either board lights the garage. So:

- Never mount the two units facing each other, and keep each out of the other's beam. Angle them apart where you can.
- Trim each unit's gate range (`detect range FIRST LAST`) so it stops short of the other unit and the far wall.
- Compare each unit's empty-room peaks with the other radar off and on (stage 3 of the checklist below). A gate whose peak rises when the other radar is on needs its trigger raised or its range trimmed.

## Known limitations

- **Not yet run on hardware:** the link, merged presence, the remote console, saved settings, logging, and the rewritten light transmit driver that lets the link share the radio. A native test checks the driver makes the same hardware calls as before, but only real boards can show what goes on air. See the [first power-up checklist](#first-power-up-checklist).
- **Single-board bench checks still open:** the JP button and bypass switch have only had their idle levels read; JP mode, the bypass lockout, unplugging USB on external power (`hfclk_restarts`), and range at the installed distance have not been exercised.
- **Open report, unverified:** after the lights dim and are restored by presence, the next timeout may turn them off instead of dimming again.
- **Detector triggers are placeholders.** On the bench, gates 0 and 1 peaked near 64,000 against triggers of 60,000 and 30,000, so presence stays on with anything close to the radar. Set the triggers from an empty-room baseline at the installed position.
- **Saving settings** stalls the board for up to about 0.1 s and has not been measured; see [Saved settings](#saved-settings).
- **Status pixel** untested with a pixel fitted; see the caution under [Wiring](#wiring).
- **Group byte.** Every packet uses group `30` (all groups). The group buttons were removed.
- **No security.** The lights accept any transmitter with the right bytes, and the link has no encryption or authentication.
- **One secondary** only; no firmware updates over the air; the secondary needs USB power.
- **Clock wrap.** The tick counter behind `millis()` and `micros()` counts at 1024 Hz and wraps after about 48.5 days of uptime, when both clocks jump. Every elapsed-time test sees that as one large step, so about every 48.5 days a light timeout or a link timeout may fire early once. The link's latches keep this harmless for the link itself.
- **Fine clock.** `micros()` on this core steps by 976.6 us, too coarse for the link's 1.5 ms answer delay and for pass timing, so the link, the radio owner and `max_pass_us` use RTC2 counting the 32768 Hz low-frequency clock (30.5 us resolution), extended in software. RTC2 is therefore not available to other code added to this sketch. The light sequencer and the control loop still use `millis()` and `micros()`.
- **Fine clock rate.** This variant runs the low-frequency clock from the internal RC oscillator (`USE_LFRC`), which the core does not calibrate, so the fine clock is accurate only to that oscillator's tolerance (a fraction of a percent calibrated, up to a few percent uncalibrated). That is ample for the 1.5 ms answer delay and pass timing.

## First power-up checklist

These are the checks the firmware still needs on real hardware. Do them in order, and keep the `status` output from both boards for anything that fails. Each stage assumes the previous one passed.

### Stage 1: the link and merged presence

1. **Check the second board.** Confirm its bootloader and SoftDevice match the first board (UF2 bootloader 0.6.0, S140 6.1.1 on the boards used here) before flashing.
2. **Primary alone.** Flash the primary package and leave the secondary unpowered. Confirm the boot Off, On with presence, dim, restore by presence, shutdown, JP mode and the bypass lockout all behave as described under [Operation](#operation), and that `status` shows `radio_faults=0`. This is the check on the rewritten transmit driver; do it before anything else.
3. **Link up.** Flash the secondary package and power it. On the secondary, `status` shows `link=up`; on the primary, `heard_ms` is small, `accepted` rises and the `rej_` counters stay near zero.
4. **Answers arriving.** On the secondary, `answers` stays close to `polls`. If answers lag well behind while the primary's `answers` keeps rising, see [The radio link](#the-radio-link) about `AnswerHold::DelayUs`.
5. **Remote presence.** Trigger only the secondary's radar: the lights come on, and `status` on the primary shows `remote_presence=1`.
6. **Secondary lost.** Unplug the secondary: `remote_presence` drops to 0 within 3 s and the primary carries on from its own radar. Plug it back in and the link returns by itself.
7. **Light commands during polling.** With the link running, send `1` and `off` several times on the primary's USB: the lights respond every time, `max_switch_us` stays under 2000, and `radio_faults` and `link_faults` stay 0.
8. **USB removal.** With the primary on external power and linked, unplug its USB: `hfclk_restarts` rises and the link returns.
9. **Installed positions.** With both boards where they will be mounted, note `rssi` and the loss (polls against answers).

### Stage 2: console, thresholds and saving

1. **Loop time.** With the link running, send `status` twice a few seconds apart on the secondary. `max_pass_us` in the second reply should be well under 1400. If it is not, the primary's answer delay needs raising (stage 1, step 4).
2. **Remote commands.** From the secondary, `p status`, `p detect show` and `p radar read` each return a complete framed reply. `p radar read` takes several seconds.
3. **Primary lost mid-command.** Send `p radar read` and unplug the primary while it runs: the secondary prints an `R,<n>,error,...` line within 30 s and accepts the next `p` command once the primary is back.
4. **Remote light command and auto-resume.** Send `p 9`: the nightlight comes on and the primary's state is `paused` (check it on the primary's own USB, or with one `p status` straight away). The 5 minutes count from the last `p` command of any kind, and `p status` is one, so then send no `p` command at all for 5 minutes: the primary sends Off and returns to automatic control by itself. Check afterwards with `p status`.
5. **Flash save.** This measurement decides whether saving is safe on each board. On each board in turn:
   1. Send `status`, then `detect gate 12 251`, then `detect save`, then `status` again.
   2. Expect `saved`. An immediate `error save failed` means the flash calls are refused on this board.
   3. The second `status` shows the stall as `max_pass_us`. **It must be under 150000.**
   4. Without touching anything, confirm afterwards that the radar is still `live`, the link is `up` again, `radio_faults` and `link_faults` have not climbed, and the lights still respond.
   5. On the primary, if you can time it, press JP and walk into view during a save, and note how late the response is.
   6. Power-cycle the board: `detect show` reports `source=saved`, `saved_record=ok` and gate 12 at 251.
   7. A second `detect save` straight after the first replies `error busy, retry`. That is intended.
   8. **If the stall is 150000 us or more, or anything did not recover by itself, do not use `detect save` on that board.** Keep changes in RAM (they last until power-down) or change the compiled-in table in [presence_detector.h](presence_detector.h). The record already written stays in use at each boot; one more `detect defaults` and `detect save`, with the lights settled, replaces it with the defaults.
6. **JP escape.** On the primary, save a deliberately bad trigger (`detect gate 5 1`, `detect save`), then power-cycle while holding JP for a full second. `detect show` reports `source=defaults` and `saved_record=ignored`, and JP mode did not start. Power-cycle normally and the saved value returns. Then `detect defaults` and `detect save` to clear it.
7. **Restore.** Finish with `detect defaults` then `detect save` on any board you changed, unless you want to keep the values.

### Stage 3: logging and radar interference

1. **Logger.** With the secondary on the computer, start the [logging tool](../../README.md#the-link-logging-tool) (`log`). Within a minute `.garage/link/` gains an hourly file with `L,S,...` and `L,P,...` rows, `H,S,triggers,...` and `H,P,triggers,...` host rows, and a `stats` row from each unit after 60 s.
2. **Commands through the logger.** From a second terminal, `send "p status"` prints the primary's status and `send "detect show"` the secondary's table.
3. **Summary.** After at least 20 minutes of logging with both boards running and the link undisturbed, `summary --hours 1` shows `sec` rows near 100% for both units, no unexpected row gaps, `link down: 0 outage(s)` (or only the ones you caused; a JP press or a held Temperature Down shows as a short outage of about 6 or 7 s, because the primary does not answer during a light sequence), and poll and answer loss figures with their uncertainty (a figure needs 15 minutes of common time; before that it reads `n/a`). The loss figures cover only time when both boards were reporting and linked; outages are listed separately on the `link down` line.
4. **Unplug and replug** the secondary while logging: the logger waits, reopens the port and carries on. The secondary is off while unplugged and restarts when plugged back in; that stretch shows as a row gap and a `boot` row, and is left out of the loss figures rather than counted as loss. Do this after reading the loss figures in step 3, not during that run.
5. **Radar interference comparison.** With the garage empty and both boards on the link, keep the logger running and note the UTC times:
   1. Unpower the secondary's radar module for an hour, leaving the secondary board on (the primary's rows reach the computer only through it). At the end of the hour run `summary --hours 1` and keep the primary's (`P`) empty-room peaks.
   2. Power the radar again for an hour, garage still empty, and run `summary --hours 1` again.
   3. Compare the primary's empty-room peaks gate by gate between the two runs. Then measure the secondary the same way with the primary's radar unpowered (the secondary records its own rows even with the link down, so unpowering the whole primary also works).
   4. A gate whose peak rises when the other radar is on needs its trigger raised (`p detect gate N T` for the primary, `detect gate N T` for the secondary, then `detect save` if stage 2 allowed it) or its range trimmed (`detect range FIRST LAST`). Repeat until no gate is flagged `ABOVE 75%`.
