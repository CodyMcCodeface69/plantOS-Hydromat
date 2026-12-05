# Test on device: first-flash checklist

The overhaul sprint (Nov 2026) was build-only. Nothing in it has run on the hardware yet. This file is the
checklist for the first flash, in the order to do it. Every change that can behave differently on real hardware has
a row below; add a row in the same commit as any later change of that kind (deletions of unreferenced files,
comment and doc changes need none).

Firmware to flash: `main` at or after `86fc5f0` (production build, no debug package). Device firmware today: `99a181e`.

## 1. Before flashing

- [ ] `source .venv/bin/activate`, `git status` clean, `plantOS.yaml` has the `debug:` package line **commented**
      and `flash_size` / `partitions:` **commented** (4 MB layout; never OTA an 8 MB build).
- [ ] `task test` green, `task build` green.
- [ ] Note the current values from the web UI (screenshot): Current Grow Day, pH K-Factor, EC target multiplier,
      pump PWM sliders, night mode times, auto switches. They must be the same after the flash.
- [ ] Pick a quiet moment: tank level between LOW and HIGH, no pH correction or feeding running, daytime
      (so night mode does not hide the auto checks).
- [ ] Prefer USB (`task run`): you see the boot log from the first line. OTA (`task run OTA=true`) also works.

## 2. Boot and the first 10 minutes

Watch the `task run` log. Checks in order of appearance:

- [ ] No boot loop, no `abort()` / `Guru Meditation`.
- [ ] Only `[I]` / `[W]` / `[E]` lines (production log level INFO).
- [ ] `Max duration set: ...` for all actuators, `Cycling periods set for AirPump`. (`setPumpPwm(...)` never shows: `plantos_hal: WARN`; the pump-test line `... at N% PWM` shows the PWM instead.)
- [ ] `Migrated old calendar state into Haupt: day N, ...` once, then `Active Haupt day N (...)` with **the day from
      before the flash**.
- [ ] `Preset Haupt: tank 27.4 L ... / 47.5 L ..., functions Nutrients + Water Fill + Drain + Air Pump + Grow Light`.
- [ ] No `blocked by preset` and no `Recovery:` lines (unless the power was cut mid-operation).
- [ ] WiFi joins, MQTT connects (no TLS handshake errors), `plantos/vitals` arrives in Grafana / on the desk display.
- [ ] Web UI at http://192.168.0.201: all groups there, the "Preset" group shows Haupt, values match the screenshot.
- [ ] "Nutrient Solution pH" updates every ~5 s and matches the last known value; the web UI feels faster.
- [ ] Press "Print Status Report": all lines present, values match the web UI.

Details:

| Area | Change | Commit | How to check | Failure sign |
|---|---|---|---|---|
| Logging | Production compiles at log level INFO (was DEBUG); `ESP_LOGD/V` output is gone, incl. the `ezo_ph_uart` DEBUG lines that were on by default. The level is set by an inline package in `plantOS.yaml`; the debug build (uncomment the one `debug:` line) is back at DEBUG with the old per-tag limits | `f4b96ed` | `task snoop`: boot log shows INFO/WARN/ERROR lines only, no `[D]` lines; status report, FSM transitions and dose logs still appear. Debug build: `[D]` lines appear and the "Verbose: ..." switches change the output | No log output at all over USB/API, or `[D]` lines in a production build |
| ESP-IDF log | `logger: logs: esp-idf: WARN`. Found on the first flash (2026-11-29): the ADC driver logs `gpio: GPIO[0]\| InputEn: 0\| ...` at INFO on every TDS sample, 10 lines/s; the old production firmware silenced the tag through the boot OFF action of the switch "Verbose: ESP-IDF Framework", which now lives in the debug package | `31b40ab` | `task snoop` / Grafana: no `[esp-idf]` `gpio: GPIO[0]` lines | 10 `gpio: GPIO[0]` lines per second |
| Boot config | The `on_boot` lambda is gone: max durations are `actuator_safety_gate: max_durations:` (same values, set before any component setup), the AirPump cycling defaults (120 s / 60 s, cycling OFF) are applied in `ActuatorSafetyGate::setup()` (after the switches restored, as before), the PWM sliders feed the HAL through a state callback (restored value at boot, each change at once), and K-factor updates reach the "pH K-Factor" slider via `ph_k_factor_number:` | `e405ad6` | Boot log: `Max duration set: WaterValve = 600 seconds` ... `WastewaterPump = 1800`, `Cycling periods set for AirPump: ON=120s, OFF=60s`, `setPumpPwm(AcidPump) -> <slider>%` for the 4 pumps. Move "Grow Pump PWM" to 50: one `setPumpPwm(NutrientPumpA) -> 50%` line, then "Test Grow Pump (10s)" logs 50% PWM. After the next pH correction the "pH K-Factor" slider shows the new K | Missing `Max duration set` lines, a pump test at the wrong PWM after a reboot, or a slider that no longer changes the PWM |
| Calendar | Phase tables replace `schedule_json`; Haupt = 18 phases | `bf6659b` | Boot log line "Active Haupt day N (<phase>): pH …, EC …" shows the same pH/EC/doses/light as before for today's day | Day or values differ from before the flash, "No calendar tables" error |
| Calendar NVS | Day + sync date move to per-calendar slots; the old keys migrate into Haupt once | `bf6659b` | First boot log "Migrated old calendar state into Haupt: day N, sync date D"; "Current Grow Day" equals the pre-flash day; after a reboot still the same (no second migration line) | Day back to 1 after the flash or after a reboot |
| Presets: first boot | Preset store in the controller (`setupPresets()` in `setup()`); nothing in NVS → Haupt with the YAML values. Tank volumes moved from `plantos_hal:` to `plantos_controller: presets:` and reach the HAL from the controller | `8521ee2` | Boot log: `Preset Haupt: tank 27.4 L (LOW->HIGH) / 47.5 L (EMPTY->HIGH), functions Nutrients + Water Fill + Drain + Air Pump + Grow Light (YAML defaults)`; "Tank Volume" text `Delta: 27.4L ... Total: 47.5L`; "Current Grow Day" = the day before the flash; next feed/pH dose logs use 27.4 L | Another preset after the flash, volumes 10.0 L (HAL default), or `Switched to` in the boot log before `Active Haupt day N` |
| Presets: safety gate block | The gate rejects ON / air pattern / "air pump on" for actuators the active preset lacks (`REJECTED: X - not available in the active preset`); OFF always passes. The HAL's 30 s "AirPump OFF but Normal mode desired" re-activation only runs with Function Air Pump | `8521ee2` | Boot log in Haupt: no `blocked by preset` lines. In Mutter: `AirPump blocked by preset`, `GrowLight blocked by preset`; the air pump is not switched back on by the Shelly poll; "Air Pump" / "Grow Light" switches answer with a Last Refusal | Air pump turns itself on every 30 s in Mutter, or anything rejected in Haupt |
| Network | Removed the unused ESPHome `http_request` component (with it `CONFIG_ESP_TLS_INSECURE` / `SKIP_SERVER_CERT_VERIFY` are no longer set) and the unreferenced scripts `connectivity_check_timeout`, `wifi_reconnect` | `3870dcc` | Shelly sockets still switch and poll (air pump, grow light state in the UI); `plantos/vitals` arrives at the broker every 30 s; "WiFi Reconnect" button still works | Shelly commands fail with HTTP errors, or MQTT never connects (TLS error in the log) |
| MQTT / TLS | mbedTLS reduced to TLS 1.2 **client only**; curves secp192r1/224r1/192k1/224k1/256k1 and brainpool 256/384/512 removed (kept: secp256r1, secp384r1, secp521r1, Curve25519); static ECDH-ECDSA / ECDH-RSA key exchange removed (kept: ECDHE-ECDSA, ECDHE-RSA, RSA); PEM write and CRL/CSR parsing removed | `c63a159` | After boot the log shows the MQTT client connected; `plantos/vitals` arrives at the Hetzner broker every 30 s (desk display / Grafana update). WiFi still joins (WPA2/WPA3 use the same crypto library) | `mqtt` log shows TLS handshake errors (`mbedtls_ssl_handshake returned -0x...`) or repeated reconnects; no vitals in Grafana. Fix: remove the "Flash diet: TLS" block in `plantOS.yaml` and rebuild |
| WiFi / MQTT | sdkconfig: WPA-Enterprise, OWE, SAE-PK and WPA3 for the fallback AP switched off (the station keeps WPA2 + WPA3-SAE; the fallback AP `PlantOS-Fallback` stays, ESPHome runs it as WPA2-PSK); MQTT WebSocket transports switched off (MQTT uses plain TLS on 8883) | `ea53ffa` | Device joins the home WiFi after boot and after a router restart; `plantos/vitals` arrives every 30 s. Optional: with the router off for > 1 min the `PlantOS-Fallback` AP appears and accepts `debug123` | WiFi never connects (`wifi` WARN lines with auth failures), or the fallback AP rejects the password. Fix: remove the "Flash diet: MQTT and WiFi" block in `plantOS.yaml` |
| pH probe: reading cadence | The periodic EZO read (T,<temp> then R every 5 s) reads the answers across `loop()` calls instead of blocking up to 1 s per answer; commands, the 300 ms wait, the 1 s timeout and the echo handling are the same | `4caad97` | Debug build (`ezo_ph_uart` at DEBUG): a `pH: x.xx` line about every 5 s, "Nutrient Solution pH" in the web UI updates every 5 s and matches a hand-held meter as before. The web UI reacts noticeably faster (before: the loop stood still ~1.6 s of every 5 s) | No `pH:` lines, `Failed to parse pH value` / `Failed to read pH value` WARNs every cycle, or "pH probe not ready" after ~30 s |
| Presets: web UI | New group "Preset" (after Status): select "Preset", numbers "Tank Volume LOW→HIGH" / "EMPTY→HIGH", switches "Function Nutrients / Water Fill / Drain / Air Pump / Grow Light" (`restore_mode: DISABLED`, no boot action), button "Restart Grow (Day 1)", text "Preset Status"; "Last Refusal" in Status; script `refresh_preset_ui` republishes after each action; "Calendar Day +1/-1" also refresh "Preset Status". `plantos/vitals` gets `"preset": "Haupt"` as the last key. Flash +28.9 KB (select + script components and the preset code), RAM +320 B | `d0ad899` | Web UI: the Preset group shows `Haupt · Day N/120 · <phase> (pH a-b, EC c)`, 27.4 / 47.5 L, five functions ON. Switch to Mutter and back (in IDLE): numbers and switches follow at once. Press "Fresh Fill with Nutrients" (was "Feed") in NIGHT: "Last Refusal" `HH:MM fresh fill: night mode` within 10 s. Grafana / desk display still update (extra key ignored) | A preset entity missing or showing the wrong preset after a switch, functions changing by themselves at boot, vitals consumers failing on the new key |
| Status report | `CentralStatusLogger` cut to the alert book + I2C scan; the report is ~12 lines from `status_report.cpp`, values read at print time. New: air (BME280 via HAL `readAir()`, YAML `air_*_sensor` keys in `plantos_hal:`), actuator states, K-factors, last refusal, heap. Gone: water level / 420 ASCII art (420 = one line at 4:20), alert banner (root cause / context / recovery of an alert are only in the `ALERT:` log lines when it is raised, tag now `status.logger`), YAML keys `enable_status_reports`, `status_report_interval`, `verbose_mode`, `enable_420_mode`. Supersedes the `--- CALENDAR ---` check of the "Status report / grow day" row (now `State: ... | Haupt · Day N/120 · <phase>`) | `155af76` | Press "Print Status Report": lines `=== PlantOS status <date time> \| up .. \| heap .. \| IP 192.168.0.201 ===`, `State: IDLE for N s \| Haupt · Day N/120 · ...`, `Calendar: pH a-b \| A .. B .. C .. mL/L \| EC target ...`, `Sensors: pH x \| EC y uS/cm \| water z C \| level H/L/E 0/1/1 NORMAL \| air t C h % p hPa`, `Actuators: ... air 1 ... light 1`, `Hardware: EZO pH ok \| DS18B20 ok \| level sensors ok \| I2C 0x76 BME280 Air Sensor ok \| Shelly online, up ..`, `K: ...`, `PSM: ...`, `Last refusal: ...`, `Alerts: none` or the list; values match the web UI. "Alert State" text unchanged. Debug build: "System Status Reports" on → one report every 60 s, off → none | A missing line, `air -` while the web UI shows air values, `heap 0 free`, actuator flags that disagree with the web UI switches, or a reboot when the button is pressed |
| Alerts as events | `AlertService` is the alert book (raise/resolve/notify, level table); every raise and resolve is logged (`ALERT:` / `[RESOLVED]`, tag `alert`) and published to `plantos/alerts`, plus a retained snapshot `plantos/alerts/active`; the 13 health-check alerts that were silent (TEMP_*, EC_HIGH/LOW, PH_CRITICAL, SHELLY_OFFLINE, calibration due, ...) now report; `DURATION_ADAPTED` is a notice; "Alert State" shows the most severe alert first. Supersedes the alert-book part of the "Status report" row | `534f243` | Within a minute of boot Telegram shows "ℹ️ Hydromat neu gestartet" (from the `System rebooted` notice) and, if a calibration is overdue, "EC Calibration Due: ..." once; on kelso `docker exec plantos-logging-mosquitto-1 mosquitto_sub -u debuglog -P ... -t 'plantos/alerts/#' -v` or `alerts/alertctl.py status` shows the events and the retained snapshot; `hydroq.py events -15m` has `ALERT:` lines with tag `alert`. Pull the DS18B20 or warm it above 28 °C: "Temp High" arrives, back in range: "... behoben". "Alert State" in the web UI matches | No message after the reboot, `ALERT:` lines in the log but nothing on `plantos/alerts` (MQTT backend not registered: check `AlertService ready (2 backends, MQTT plantos/alerts)` in the boot log), or one Telegram message per health check (raise not de-duplicated) |
| Clear Alerts button | Web UI "Clear" next to "Alert State" (`/app`) and the ESPHome button "Clear Alerts" (was "Clear PSM Alerts") resolve all active alerts; a PSM event is cleared only in IDLE/NIGHT/SHUTDOWN/PAUSE/ERROR | `b140499` | With an alert active (e.g. calibration due) press "Clear" on `/app`: "Alert State" shows "Clear", the log has `Operator cleared N alert(s)` and `[RESOLVED]` lines, Telegram the matching "... behoben". A condition still present comes back within its next check without a new Telegram message (10 min repeat window) | "Alert State" unchanged after the press (button name in `ui/app.html` `ENTITIES` does not match), or the PSM event of a running fill is gone |
| pH dosing / K-factor (2026-12-05) | K: one range 0.05-2.0, slider saves to NVS and shows the controller's K; NVS K out of range → YAML 0.25 + `PH_K_OUT_OF_RANGE`. Dose ×0.6, max 0.5 mL/L (5.5 L → 2.75 mL). K learns on overshoot (`PH_OVERDOSE`, α 0.5) and after 5 attempts (`PH_MAX_ATTEMPTS`). PH_TOO_LOW/PH_CRITICAL/PH_OVERDOSE resolve after 10 min good live pH in IDLE | this commit | K is per preset (NVS `PhK0` Anzucht, `PhK1` Mutter, `PhK` Haupt). First boot in Mutter: no `PhK1` yet → log `pH K 0.2500 (preset Mutter, default)`, slider 0.25 (in Haupt: `PhK` still holds 3.38 → `pH K 3.3800 (Haupt) in NVS outside`, alert). Set slider 0.9 → log `pH K set by operator: 0.2500 -> 0.9000 (preset Mutter, saved)`; switch to Haupt and back → 0.9 again; reboot → slider still 0.9 (`K: pH 0.9000` in the status report). Next correction log `Acid dose: ... x K 0.9000 x 0.6 = ... (limits 0.5-2.75)` | Slider back at the old value after reboot, dose above 2.75 mL in the Mutter preset, or no `pH K update` line after a dosed cycle |
| Acid leak alert (2026-12-05) | `ACID_LEAK` warning when the live pH falls steadily (≥ 0.015 pH/h, ≥ 0.08 pH, 4-6 h) with no pump or valve ON; window reset by any tank actuator ON, calibration, preset switch | this commit | Nothing at boot. Hours later, without dosing: no false alert while pH rises or is flat. If pH falls like 25.-28.11. (≈0.015-0.02 pH/h): `Acid leak suspected: pH falls without dosing: a -> b in x h` after ~6 h, Telegram "Acid Leak?" | Alert right after a pH correction or a fill (reset missing), or an alert on a flat pH |
| pH calibration guided (2026-12-05) | Text "pH Calibration" says which buffer; each point waits for "pH Calibration: Next" (30 min max); stable reading > 1.0 off the buffer is refused and prompted again; "pH Calibration: Cancel"; no verbose UART spam, verbose off on any exit | this commit | Start → text "Step 1/3: rinse the probe, put it into pH 7.00 buffer, then press 'pH Calibration: Next'". Leave the probe in the tank and press Next → after ~2 min "Probe read 4.8, expected 7.00 - wrong buffer…", no EZO command. In the buffers: 3 × ~2 min, text "Done dd.mm. hh:mm: 3 points saved". No `TX:`/`RX:` lines in the log | Measuring starts without Next, a calibration saved from tank water, or `TX:`/`RX:` lines after the run |
| PAUSE for probe cleaning (2026-12-05) | pH/EC calibration can start from PAUSE and return to PAUSE; Resume forgets the sensor history (no EC/pH jump alert, acid leak window reset); kelso: no alerts in PAUSE, hourly reminder | this commit | PAUSE → Telegram "⏸️ Hydromat in PAUSE: Alerts stumm". Pull the probes, clean: no Telegram. "Start pH Calibration" in PAUSE works; after "Done" the state is PAUSE again. After 1 h "⏸️ … seit 1 h 00 min in PAUSE". Resume → "▶️ PAUSE beendet", no EC_PLAUSIBILITY | Telegram alerts during PAUSE, calibration refused in PAUSE ("busy"), state IDLE after a calibration started in PAUSE |
| pH measured until settled after a dose (2026-12-05) | After a dose PH_MEASURING runs on until ≤ 0.015 pH/min (max 30 min); PH_CRITICAL only on the measured value | this commit | Next correction in Mutter: `pH not settled yet after … s` about once a minute, then `pH settled after ~600 s`, `pH measured: 6.1-6.2 (trimmed mean of the last 6 of …)`; no PH_OVERDOSE / PH_CRITICAL from the plume; `pH K update` near 0.9-1.2 | `pH measured` right after the 30 s again, or a PH_OVERDOSE while Influx shows the tank settling in range |
| pH end value predicted after a dose, settle watch learns K and τ (2026-12-05) | PH_MEASURING after a dose predicts the end value (τ 2 / 18 min to start); 60 min later the settle watch fits τ1/τ2 and learns K | this commit | Next correction in Mutter: `pH … s after the dose: now …, end so far …` once a minute, then `pH end predicted ~540-1100 s after the dose: …` close to where Influx settles; `pH measured: … (predicted end value …)`; 60 min after the last dose `pH settle fit …` (rms < 0.02), `pH settle tau update` and `pH K update` | Prediction far from where Influx settles (> 0.1), `pH end not predictable`, or the watch aborted without a pump/valve running |
| Acid pump runs exactly the dose, pulse calibration (2026-12-05) | No +200 ms on the acid pump; mL counted from the run time; buttons "Acid Pulse Test: 10 x 0.3 s / 10 x 1 s", volumes, Apply → flow + dead time (NVS) | this commit | Next dose: `Acid pump ON: x mL, y ms (flow …, dead time …)`, `Acid dosed: x mL (planned x, pump ran ~y ms …)`. Calibration: 10 pulses each (3 s apart) into a cylinder, text "Acid Pump Calibration" leads; Apply → `Acid pump calibrated: …`, after reboot `Acid pump: … (pulse calibration …)` | Pump runs ≥ 200 ms longer than `y`, pulse count ≠ 10, Apply saves absurd values |

## 3. First day (passive)

Let it run; read the log afterwards (`task log DURATION=...` or `task snoop`).

- [ ] Automatic pH checks happen in their slots, outside night mode; doses and causes readable in the log.
- [ ] Grow light switches on and off on schedule.
- [ ] At most one auto-feed per day (none twice after a reboot).
- [ ] **EC feeding (new formula):** the first automatic EC step doses **less than before** (about ΔEC × 0.0025 mL/L,
      e.g. 0.5 mL/L for 200 µS/cm, instead of the full calendar dose). Watch `[EC_CALCULATING]` and `EC K update`.
- [ ] No unexpected reboot (uptime keeps growing in vitals).

Details:

| Area | Change | Commit | How to check | Failure sign |
|---|---|---|---|---|
| Auto-feed | "Fed today" is stored in its own NVS key `AutoFeedDay` (was a PSM marker that the feed itself overwrote). One-time edge: on the day of the update the key is empty, so one extra auto-feed is possible that day | `6cff4b4` | Let auto-feed fire (level LOW in IDLE, light on), then reboot the same day while the level is still LOW | A second `Auto-feed` line / FEED_FILLING after the reboot on the same day |
| Auto reservoir change | Weekday and week number come from the local date (was UTC); "done this week" is stored in NVS key `AutoResWeek` | `9cf2287` | Switch on, weekday set to tomorrow: the trigger comes after local midnight once the light schedule leaves "night", and only once that week (also after a reboot) | It fires 1-2 h late (UTC weekday) or a second time the same week |
| Presets: per-preset feed / reservoir markers | Auto-feed day and auto reservoir week per preset: Haupt keeps `AutoFeedDay` / `AutoResWeek`, Mutter `...1`, Anzucht `...0` | `8521ee2` | Haupt after the flash: no extra auto-feed on a day it already fed (same key as before). Mutter: its first auto-feed is allowed the same day Haupt fed | Haupt feeds twice on the day of the flash, or Mutter never auto-feeds on a Haupt feed day |
| EC feeding | Dose = ΔEC × K (was ΔEC / K, which always gave the full calendar dose); start K 0.0025 mL/L per µS/cm, clamp 0.0005-0.01, new NVS key `EcKv3`; the cycle dose is counted once for K learning | `86fc5f0` | Next auto EC feeding: `[EC_CALCULATING] dEC ... K 0.002500 -> X mL/L` with X ≈ dEC × 0.0025 (e.g. 200 µS/cm → 0.5 mL/L), less than the calendar dose; after mixing `EC K update: observed ..., new ...`. Over a few cycles EC reaches the window in ≤ 3 attempts | Doses always equal the calendar dose, K stuck at a clamp (0.000500 or 0.010000) for several cycles, or EC overshoots the window (EC_HIGH alert) right after a feeding |
| IDLE / loop | Split into named parts; statics became members | `98e1fcb` | Pause, reboot (must come back in PAUSE); wait for an automatic pH check slot; grow light schedule on | IDLE ignores a persisted PAUSE, pH slots missed, light not switched |
| Logs | Controller INFO/WARN/ERROR calls 489 → 179: banners, per-reading chatter and LED change logs gone or at DEBUG; transitions read `State A -> B (after Ns)` | `fcbbbbe`..`b32243d` | Read one full pH correction and one feed in `task snoop` | A step whose cause or dose amount cannot be told from the log |
| Log diet | EC reading line (`tds_sensor`, every 5 s) INFO → DEBUG; `REJECTED: X - Debouncing - state already requested` WARN → DEBUG (other gate rejections stay WARN); `[CALIB_REMINDER] ... overdue` WARN once per overdue day (plus once after boot) instead of on every health check; the alert itself is unchanged | `dde477a` | Production build, one day in Grafana "PlantOS Debug" (or `task snoop`): no `EC: ... uS/cm` lines, no `Debouncing` lines around a pH measurement, one `[CALIB_REMINDER]` per kind and day; the "Log volume by level" panel drops from ~36k lines/day to a few hundred. "Alert State" still shows the calibration due | `[CALIB_REMINDER]` every few minutes, `Debouncing` WARNs, EC lines in a production build, or no reminder at all while a calibration is overdue |
| Crash diagnostics | sdkconfig: assertions silent (`CONFIG_COMPILER_OPTIMIZATION_ASSERTIONS_SILENT`). A failed `assert()` still aborts and reboots; the panic text no longer names file/line/expression | `a81d478` | Normal operation: nothing to see (boot, WiFi, MQTT, web UI, API, OTA as before). Only if a crash happens: the USB log shows `abort() was called at PC 0x...` plus a backtrace; `task decode -- 0x...` gives file:line | A crash that is not followed by a reboot, or no PC/backtrace in the panic output. Fix: remove the "silent assertions" lines in `plantOS.yaml` |

## 4. Active checks by feature

Do these when you are at the device. They are ordered from harmless to disruptive; the last two sections
(power loss, unplugged probe) are optional.

### Web UI and actuators

| Area | Change | Commit | How to check | Failure sign |
|---|---|---|---|---|
| Web UI actions | All button / switch / number lambdas are one call into the controller (`operator_api.cpp` and the existing start*/set* methods); the per-lambda log banners are gone (the method logs one line). Manual actuator switches go through `commandActuator()` (same gate command). Text sensors Uptime, TDS, Tank Volume, Current Time, Current Grow Day come from controller getters (same text, host-tested). Night mode changes now log `Night mode ON (22:00-8:00)`; changing "Mother Mix Volume" or the air pump periods no longer logs. "WiFi Scan" (blocks the loop) moved to the debug package, and with it `includes/wifi_scan.h` | `ccaa4e2` | Every button once in the web UI; each logs at most one controller line, and the action happens as before (Feed / Fill / Empty refused in NIGHT with `Cannot start ...`). Uptime, Current Time, TDS, Tank Volume and Grow Day text look as before; "Calendar Day +1/-1" changes the day text at once. Toggle the Grow Pump switch: pump on/off | A button without effect, a text sensor showing an empty string, or a pump switch that no longer switches |
| Actuator tests | "Test pH/Grow/Micro/Bloom Pump (10s)" and "(2cl = 20mL)" called the HAL directly (bypassing the safety gate, so Emergency Stop could not stop them). They now run Controller -> SafetyGate -> HAL with a timer in the controller loop (`startPumpTest` / `startPumpDoseTest`); "Test Magnetic Valve (3s)" too. A second press while a test runs is refused (`Test X already running`), the gate refuses a test for a pump it already has ON, and Emergency Stop / any `turnOffAllPumps()` ends a running test | `ccaa4e2` | Press "Test Grow Pump (10s)": log `Pump test NutrientPumpA: 10 s at 100% PWM ...`, `Test NutrientPumpA ON for 10.00 s`, the pump runs ~10 s, `Test NutrientPumpA OFF after 10.00 s`. Press "Test pH Pump (2cl = 20mL)" and measure ~20 mL. Start a 10 s test and press Emergency Stop: the pump stops at once | Pump does not start (look for `REJECTED: <pump>` from `actuator.safety`), runs longer than the time, or keeps running after Emergency Stop |
| Air pump | Turning cycling off goes through the safety gate, so the tracked state updates at once | `59262c5` | Cycling switch on, then off: AirPump shows ON at once, one `AirPump sequence stop` log | AirPump shows OFF until the next Shelly poll, or a second HTTP command |
| Start guards | One `canStart()` check for all ten start actions | `0550f68` | In NIGHT press Feed; with Shelly disabled press Empty Tank. NIGHT comes from "Night Mode Start/End Hour" only (until 2026-11-29 from the calendar's light times): test it inside that window | The operation starts, or no `Cannot start ...` warning |

### Water fill and drain

| Area | Change | Commit | How to check | Failure sign |
|---|---|---|---|---|
| Water fill / drain | WATER_FILLING / WATER_EMPTYING open the valve / start the pump on the first handler call of every entry (`state_entry_executed_`), no longer only within the first 100 ms and not skipped after a fill/drain cut short by emergency stop, shutdown or pause | `9a7c5a0` | Start "Fill Tank", press Emergency Stop while the valve is open, resume, start "Fill Tank" again: the valve opens again (`[WATER_FILLING] Valve open` line each time). Same with "Empty Tank" and Pause | The second fill logs no `Valve open` and ends with `HIGH not reached in 600 s` (or the drain with `EMPTY not cleared`) |
| Water fill / drain / feed fill | Shared helpers; function statics became members | `ee678f5` | One manual fill, one drain, one feed or reservoir change; watch valve/pump close and the next state | Valve/pump not opened on entry, or still on after the HIGH / EMPTY signal |

### Calendar and status

| Area | Change | Commit | How to check | Failure sign |
|---|---|---|---|---|
| Calendar day counter | No wrap at 120: sync/advance count on and Haupt holds the flush values after 120; "Previous Day" stops at day 1 | `bf6659b` | "Next Day" at 120 → 121 with flush values; "Previous Day" at day 1 stays 1 | 120 → 1 wrap, or day 121 shows EC 0 / no doses |
| Status report / grow day | Grow day kept as `uint16_t` everywhere (was copied into `uint8_t`); "Current Grow Day" and the status report take the length from the calendar (`Day 69 / 120`, open-ended `Day 400`); the report line reads `Haupt day: 69/120` | `8521ee2` | "Print Status Report": `--- CALENDAR ---` line `Haupt day: N/120`; "Current Grow Day" `Day N / 120` | Day wraps or shows a wrong length |

### Presets (switch back to Haupt afterwards)

| Area | Change | Commit | How to check | Failure sign |
|---|---|---|---|---|
| Presets: capability gate | `canStart()` also checks the preset's functions (table `operationFunctions()`); auto-feed / auto-fill / auto reservoir change skip silently without them; post-fill EC check skips to pH without Nutrients. Haupt has every function → no change | `8521ee2` | In Haupt: every button works as before. Switch to Mutter, press "Empty Tank" with Function Drain off: log `Cannot start tank drain: not available in preset Mutter (needs Drain)`, "Last Refusal" shows it | An operation starts that the preset lacks, or Haupt refuses something |
| Presets: switch | "Preset" select: allowed in IDLE/NIGHT/SHUTDOWN/PAUSE/ERROR, else refused. Dosing pumps, valve, drain pump off; air pump / light off only if the new preset lacks them; per-tank cycle state reset; calendar index + date sync at once; index persisted | `8521ee2` | In IDLE select Mutter: one line `Preset Haupt -> Mutter: tank 10.0 / 15.0 L, functions ..., day N`, Shelly air pump and light go OFF, "Preset Status" shows `Mutter · Day ...`. Reboot: still Mutter. Back to Haupt: day = Haupt's day (counted on by date), air pump ON again within seconds. During a pH correction select Mutter: refused, select snaps back | Switch while an operation runs, Haupt day changed after the round trip, air pump stays off in Haupt |
| Presets: mixing without air pump | pH and EC mixing × `no_air_pump_settle_factor` (2.0, max 20 min) when the preset lacks the air pump. Haupt unchanged | `8521ee2` | In Mutter run "Start pH Correction" with pH above range: `pH mixing N s (no air pump: settle by time)` with N = 2 × the Haupt value for that volume | Same mixing time as with air pump, or > 1200 s |

### pH probe and calibration

| Area | Change | Commit | How to check | Failure sign |
|---|---|---|---|---|
| pH probe: temperature compensation | Periodic `T,<water temp>` before each R unchanged (one decimal) | `4caad97` | Set "Verbose" UART logging via pH calibration start or debug build with `ezo_ph_uart` at VERBOSE: `Sending UART command: T,21.3` equals the "Water Temperature" sensor; `Cal,?`-button still prints `Calibration status: ?Cal,3` | T value missing or different from the DS18B20 value |
| pH probe: calibration | `take_single_reading` / `Cal,mid/low/high` paths unchanged (still blocking, operator-triggered); they now share the UART with a periodic read that may be pending for up to ~1.3 s instead of being finished inside one loop(); since `75fafd5` a blocking command drops that pending periodic read (one 5 s reading is lost, answers cannot mix) | `4caad97`, `75fafd5` | Run the 3-point calibration: 3 x `Calibration successful`, batches of 20 readings with plausible values, `Calibration status: ?Cal,3` at the end | Calibration step fails with `No response from sensor`, or batch means jump (a periodic answer taken as a calibration reading) |
| pH calibration | Three copied blocks became one table-driven step function. The never-working "30 s wait between batches" check was removed (timing identical) | `79d5528` | Run the 3-point calibration from the web UI | Not exactly one prompt per point, a wrong buffer value in the `pH calibration <point> point` line, or not about 110 s per point |

### Disruptive (optional): power loss and unplugged probe

| Area | Change | Commit | How to check | Failure sign |
|---|---|---|---|---|
| PSM recovery | Event names are shared constants: a crash during fill / drain / feed / reservoir change is now recognised (recovery compared `WATER_FILLING` / `WATER_EMPTYING`, never logged). Recovery runs once at the end of INIT (3 s; was only within 100 ms of boot, usually missed): WaterValve and/or WastewaterPump forced OFF, PSM cleared, alert "Operation interrupted"; the drain OFF is repeated once when the Shelly answers. SHUTDOWN/PAUSE are restored from INIT with the "State restored" alert (before: by the IDLE hold check ~5 s later) | `652266c` | Start "Empty Tank", pull the ESP power while the drain pump runs, power on: log `Recovery: WATER_EMPTY interrupted (age N s), WastewaterPump OFF, PSM cleared`, alert `Operation interrupted`, then `Recovery: WastewaterPump OFF repeated (Shelly reachable)`; the Shelly socket 2 is OFF within ~30 s of WiFi. Same with "Fill Tank" (`WaterValve OFF`). Press Pause, reboot: boot log `Recovery: STATE_PAUSE in PSM`, alert `State restored: PAUSE`, state PAUSE | Drain pump keeps running after the reboot until the 1800 s gate limit, no `Recovery:` line, or a state other than PAUSE after the reboot in PAUSE |
| pH probe: unplugged | Probe / EZO circuit silent: each read times out after 1 s without blocking; after 6 failed reads the sensor is marked not ready (as before) | `4caad97` | Pull the EZO UART plug for ~40 s in IDLE: `Failed to read pH value from UART` WARN every 5 s, then `Too many consecutive errors`, web UI stays responsive; no reboot. (Recovery needs a reboot, as before) | Web UI freezes, task watchdog reset, or no error after 40 s |
| Error handling | Enhanced error handling is always compiled in (YAML already had it on); retry bookkeeping and unread sensor tiers removed; alert context text now reads `State <name>` | `e8d7783`, `fba85c4` | Pull the pH probe plug for a minute during IDLE | No alert, or a reboot |

### Results of the first flash (2026-11-29, `5d12c23` / `cb96b3a`)

- Pump tests (all four), double-press refusal, Emergency Stop during a test, PWM 50 %: pass.
- "Test pH Pump (2cl = 20mL)" ran the computed 8.51 s but gave ~11 mL twice: flow rates to be calibrated (TODO.md).
- Fill -> Emergency Stop -> Idle -> Fill: the valve opens again, HIGH reached after 13 s, valve closed: pass.
  Fill in SHUTDOWN refused (`busy`). All three level sensors ON at HIGH.
- Calendar Day +1/-1, preset capability refusal (Mutter without Drain), preset survives a reboot, Mutter -> Haupt
  back on day 35: pass. Found: the "Preset" select showed "Anzucht" until its first poll after boot; fixed in
  `cb96b3a` (on_boot refresh), verified ("Haupt" 6 s after boot).
- PAUSE survives a reboot: pass. "State restored: PAUSE" goes only to the log backend of `alert_service` and is
  logged before MQTT is up, so it is not visible over OTA.
- Empty Tank refused with Shelly disabled: pass. Feed in NIGHT: not tested (outside the calendar night window).
- Shelly: integration ON starts the air pump at once, cycling ON/OFF sends no second HTTP command: pass. The light
  stays off because "Grow Light Schedule" is OFF (Shelly scripts own the light).
- Not done: pH calibration, the disruptive section.
- Open: unexplained resets after the flash (8 between 12:09 and 14:09, one `Panic (exception)` at 14:48). Since
  `5d12c23` "Reset Reason" and "Last Crash" (System group) record the cause; none since.

## 5. Stop and roll back

Roll back at once if any of these happens:

- Boot loop, repeated watchdog resets, or a crash on a button press.
- Grow day reset to 1, or K-factors / pH calibration lost (NVS damaged).
- A pump or valve that does not stop: Emergency Stop has no effect, or the valve stays open after HIGH.
- The pH reading freezes, jumps, or "pH probe not ready" appears with the probe plugged in.
- EC overshoot (EC_HIGH alert) right after an automatic feeding, or doses far above the calendar dose.
- No MQTT / WiFi for more than 10 minutes.

**Rollback:** the old production firmware was built from commit `99a181e`:

```bash
git checkout 99a181e && task build && task flash   # or: task run OTA=true
git checkout main                                  # afterwards
```

The old firmware ignores the new NVS keys (preset store, `calendar_slot_*`, `EcKv3`, `AutoFeedDay`, `AutoResWeek`) and
still finds its own: the calendar migration left the old day keys in place (they hold the state at the time of the
flash, so check "Current Grow Day" after a rollback), and pH K-factor and calibration keys did not change. The old
EC K-factor (`EcKv2`) was never effective for dosing.
