# Battery & standby notes (Waveshare ESP32-S3-Touch-LCD-3.49)

Working notes on power use and the standby improvements. Datasheet-level figures are estimates until measured on
hardware; the one real measurement is marked below. Written Dec 2026, updated when a tier lands.

## Hardware

- Board: Waveshare ESP32-S3-Touch-LCD-3.49 (ESP32-S3, dual-core LX7, 240 MHz). In-repo hardware reference: the header
  comment in `firmware/src/boards/touch349/Touch349Board.h`.
- PWM backlight (active low), AXS15231B panel + touch over QSPI/I2C, PCF85063 external RTC (keeps time offline, synced
  from NTP), battery ADC on GPIO4, TCA9554 expander (EXIO6 = battery power latch), PWR button GPIO16, BOOT GPIO0.
- On battery, power is held by the latch: firmware opens it on PWR hold 3 s (hard power cut, ~0 mA). On USB the latch
  does not matter, so USB always boots far enough to recover a bad build.

## ESP32-S3 low power capabilities

| Mode | Current (datasheet) | Notes |
|---|---|---|
| Wi-Fi modem sleep, STA | ~20+ mA avg (`WIFI_PS_MIN_MODEM`), ~2–5 mA (`WIFI_PS_MAX_MODEM`) | arduino-esp32 defaults to min modem sleep. Average depends on the router's DTIM interval. Streaming needs min. |
| Light sleep | ~0.2 mA | CPU pauses; invasive for the always-on HTTP server. Not planned. |
| Deep sleep | ~8–10 µA | Wake = reboot. Wake sources: RTC timer, RTC GPIOs (GPIO0–21, so PWR/GPIO16 qualifies, `esp_deep_sleep_enable_gpio_wakeup`), touch pad. |

Before Dec 2026 the firmware used none of these (no `WiFi.setSleep`, no `esp_wifi_stop`, no sleep APIs, no CPU
frequency scaling).

## What "screen off" used to mean

A PWR tap only fades the backlight and stops pushing frames. It kept running at full tilt:

- Wi-Fi STA connected, HTTP server + mDNS + NTP (`Net_Loop()`)
- Main loop at 240 MHz, `delay(5)`, RTC read over I2C every pass
- Touch controller polled over I2C every 30 ms, ADC battery reads every 5 s
- A full 640x172 frame composed every second/animation tick even though `show()` dropped it while dark

## Measured data point

Stock firmware, battery powered, screen mostly lit: **100% → ~20% in 12–13 h**. On a standard 18650 (3000 mAh) that
is ~190 mA average (160–225 for a 2500–3500 mAh cell) — consistent with the screen-on estimate of ~150–250 mA, where
the backlight dominates. Screen-on has **no idle timeout**: the display stays lit until PWR is pressed (night mode only
dims). Estimated dark standby before the changes below: ~50–65 mA (Wi-Fi ~25, CPU ~15–20, panel + touch ~5, board
~3–5).

## Runtime estimates on a standard 18650 (3000 mAh, ~90% converter efficiency)

| Scenario | Draw | Runtime |
|---|---|---|
| Screen on, stock | ~150–250 mA | ~12–20 h |
| Dark standby, stock | ~50–65 mA | ~2–3 days |
| Dark standby, Tier 1 | ~35–40 mA | ~3.5–4 days |
| Dark standby, Tier 2 | ~8–12 mA | ~10–15 days |
| Deep sleep (Tier 3) | ~0.1–1 mA, floored by the board's charger/boost quiescent, not the S3 | months; 18650 self-discharge is the limit |
| Radio playing, screen off | Wi-Fi at min modem sleep + decode | ~1–2 days |

## Tiers

### Tier 1 — cheap dark standby (implemented Dec 2026)

Changes, all gated on the screen being dark:

- `firmware/firmware.ino`: render block skipped while dark; loop delay 5 ms → 40 ms (`DARK_LOOP_DELAY_MS`); the clock
  follows the state via `slowCpu()`: 240 with the screen on, `STANDBY_MHZ` (80) dark with the radio off,
  `RADIO_DARK_MHZ` (160, experiment) dark with the radio on — restored to 240 before the unfold animation on wake.
  (Lesson: the first version gated the low clock on `Audio_Playing()`, but the core PCM queue never runs on this
  board — the board does not implement `audioStart` — so it was always false and the stream glitched at 80 MHz when
  the screen went dark. The stream decodes in the radio task via ESP32-audioI2S; `Radio_On()` covers playing,
  connecting, and failed-until-stopped.)
- `firmware/src/boards/touch349/Touch349Board.cpp`: touch I2C poll 30 ms → 100 ms while dark
  (`DARK_TOUCH_POLL_MS`); only the wake tap is watched then.

Kept working while dark: radio at full speed, alarm/timer ring (`Gadget_Tick` still runs; `startAlarm()` turns the
screen on itself), tap/PWR wake in ~40–140 ms, HTTP API and OTA (served at 80 MHz, slightly slower). Wi-Fi stays
connected. Expected dark draw ~35–40 mA. Verify by repeating the 100→20% battery test with the screen dark, or a USB
power meter between battery and board.

### Tier 1.5 — event-driven loop and touch INT (implemented Dec 2026, measured on a V2)

Two changes ported from an upstream fork; numbers below measured on this device (USB power, RSSI -40):

- `firmware/firmware.ino`: the loop no longer wakes on a fixed timer (5 ms lit, 40 ms dark). It waits on a task
  notification — BOOT/PWR button ISRs, and the touch INT on V2 — or for the nearest of its own deadlines (page
  timeout, sensor read, animation frame), at most `board().idleMs()`: 50 ms on the 3.49, because
  `server.handleClient()` runs in this loop. `now()` caches the RTC and re-reads only once the shown second is over.
  Clock page: 20 loop passes/s (was ~200) and 1 RTC read/s (was ~200). `/status` median 52 ms (was 41; worst case
  ~100 ms, the wait cap). RSSI unchanged (-40 → -39).
- `firmware/src/boards/touch349/Touch349Board.cpp`: on V2 the touch controller's INT pulses (~70/s while a finger is
  down, silent otherwise) arrive as edges of the expander INT# on GPIO8 (the V1 backlight pad). An ISR counts edges
  and wakes the loop; the controller is read only after an edge, while a finger is down (to see the release), or
  while the line sits low — then the expander input port (`TCA_REG_INPUT 0x00`) is read too, clearing a latch
  another input left that would hide further edges. V1 polls as before. Measured: 0 touch reads in 10 s idle (the
  30 ms poll made ~330); a round of taps, swipes and a hold: 152 INT pulses → 106 reads, no edges or reads left over
  once idle again; a tap wakes the dark screen.

- `firmware/src/boards/touch349/gadget/Motion.cpp`: the accelerometer task coasts at 50 Hz while the screen is dark
  (was 500 Hz around the clock, 500 I2C reads and task wakeups a second) — nothing consumes the samples dark, and the
  gravity/baseline filters re-converge within ~100 ms of the light returning. Measured: 500 samples/s lit, 51/s dark.

Draw effect: a few mA in screen-on idle (the CPU mostly idled in `delay()` before); the real gain is the wakeup
count and an event-driven loop that idle auto-standby and Tier 2 can build on.

### Radio streaming quality (measured Dec 2026)

"Synth station" stutters were **not** decode: every affected station is plain MP3 44.1 kHz, decode load 6–13% of a
core. NIGHTRIDE FM (the only 320 kbps station in the list) starved because Wi-Fi **modem sleep** caps sustained TCP
at ~25 KB/s — the lib warns "slow stream, dropouts are possible", the input buffer sits at 0%, then the stall
watchdog kills and retries the stream. Fix: `Net_WifiPowerSave()` — modem sleep off while `Radio_On()`, back on when
it stops; the same 320 kbps stream then fills the buffer to ~76% and climbing (~70 KB/s). Cost: ~20–30 mA extra
while listening only; dark standby without radio keeps modem sleep.

Diagnostics live in /status: `radio_cpu` (decode load, 2 s window), `radio_buf` (input buffer fill: draining =
network, full-while-stuttering = decode), `radio_retry` (stall reconnects since boot), `radio_msg` (last audio-lib
message — bitrate, log, errors). The serial log prints the full audio-lib log and every stall retry.

### Idle auto-standby (not implemented — biggest real-world win)

Firmware has no idle timeout; for the measured usage (screen lit most of the day) this dwarfs everything else:

- On battery, not charging (`state.charging`), radio not playing, no touch/PWR for N minutes → `setDisplayOn(false)`.
- Pieces exist: `setDisplayOn` + touch wake (`Touch349Board.cpp`), charging inference, brightness/dim stack.
- Projection for a ~10 h desk day with ~1 h of actual viewing: stock ~1900 mAh/day; auto-standby on stock dark
  ~690 mAh/day (~4 days/charge); + Tier 2 dark ~280 mAh/day (~10 days/charge).
- Decide: timeout length, exempt pages (lamp, radio), whether an alarm/timer running blocks it.

### Tier 2 — Wi-Fi standby (not implemented)

- When dark: `WIFI_PS_MAX_MODEM` (or `WiFi.setSleep(true)`), a few mA instead of ~25. Latency only matters for the
  HTTP API and streaming; streaming is exempt via the radio check.
- After long idle (~15–30 min) on battery: `esp_wifi_stop()` / `WIFI_OFF`. Clock rides on the PCF85063 RTC
  (`syncClockFromBuild()` handles the stale clock at boot). Reconnect on wake, same path as the existing
  auto-reconnect.
- Consequences: HTTP/OTA/mDNS unavailable while asleep; an alarm that wakes the radio needs the reconnect delay
  accounted for; expect ~8–12 mA dark → ~10–15 days per charge.

### Tier 3 — deep sleep (implemented Dec 2026, configurable)

- Settings > DEEP SLEEP on the board (5-minute steps, 0 = off, `sleep=` minutes via /api/settings): after the screen
  has been dark and nothing is running for that long, the chip deep sleeps. Blocked while an alarm is armed or
  ringing, the countdown runs (even paused), a pomodoro round/break runs, the radio is on, an app is open, an OTA is
  in flight, or PWR is held down.
- Wake: pressing PWR only (GPIO16, RTC wake line, low level). Wake is a full reboot — HTTP/OTA/mDNS are dead while
  asleep, and the boot flow re-runs (~seconds to Wi-Fi). BOOT is deliberately not a wake line: GPIO0 held low
  through the wake reboot straps the chip into the serial bootloader. The TCA9554 keeps its registers (the battery
  latch stays closed) and begin() re-asserts it after wake; /status reports reset reason "deep sleep".
- The panel and board stay powered, so the practical draw is a few mA, not the chip's ~8-10 µA — the win over Tier 1
  is Wi-Fi (~25 mA) + CPU. Still the only option for "leave it in a drawer" with a countdown armed.
- Cosmetic: `prepareDeepSleep()` pushes a black frame over the panel's RAM and holds the backlight line dark through
  sleep (LEDC dies with the CPU; the floating line used to leak the collapse dot back on). The V2 backlight enable on
  the expander drops as well and is re-asserted by begin() after the wake.

## Recovery if a build is bad

- The ESP32-S3 ROM bootloader cannot be bricked by firmware (no Secure Boot/flash encryption here): hold BOOT while
  plugging USB, then `esptool --chip esp32s3 write_flash 0x0 phosphor-full.bin` with any previous release's merged
  image. Settings (nvs + ffat) survive unless erased.
- 40 s task watchdog reboots a hung loop (`Watchdog.h`); reset reason visible in `/status`.
- OTA slots (app0/app1) are updates, not rollback: a bad-but-bootable OTA image stays selected. Serial recovery is
  the reliable path.
- USB power bypasses the battery latch, so a build that crashes before latching can still boot for recovery.

## References

- Board pins, latch, buttons: `firmware/src/boards/touch349/Touch349Board.h` and `Touch349Board.cpp`
- Standby pacing: `firmware/firmware.ino` (`slowCpu`, `DARK_LOOP_DELAY_MS`)
- Wi-Fi/NTP/HTTP: `firmware/src/core/net.cpp`
- Alarm/timer/night dim: `firmware/src/boards/touch349/gadget/Gadget.cpp`
- Display off/on, latch: `Touch349Board::setDisplayOn`, `Touch349Board::powerOff`
