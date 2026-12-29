# CLAUDE.md / AGENTS.md

This file gives coding agents guidance for working in this repository.
`CLAUDE.md` is a symlink to `AGENTS.md`.
It was rewritten on 2026-10-04 and brought up to date after the Nov 2026 overhaul on 2026-11-28.
When this file disagrees with the code, **the code wins**. Fix this file when you notice drift.

> **Nov 2026 overhaul:** finished (`plan/README.md` has the result, `plan/LOG.md` the history). Its firmware is
> **not flashed yet**; the first flash follows `plan/TEST_ON_DEVICE.md` (checklist + rollback to `99a181e`).

## Project Overview

PlantOS ("Hydromat Mk.1") is an ESPHome firmware for an ESP32-C6 that runs a hydroponic
tank. It covers pH correction, EC-based nutrient feeding, water fill and empty, reservoir
change, night mode and grow-light scheduling over a 120-day grow calendar. The system is
**deployed and running in production**: on 2026-10-04 it had 168 h uptime, grow day 69/120.

- **Toolchain**: ESPHome **2025.4.2** (Nix flake or venv; do not upgrade: the frontend and disk space depend on it), framework ESP-IDF, single-core RISC-V
- **Board**: Waveshare ESP32-C6-DEV-KIT-N8. The YAML uses `esp32-c6-devkitc-1`.
- **Size**: `plantOS.yaml` has ~2350 lines (+ `packages/debug.yaml`, ~720); custom C++ is in `components/`
- **Branch**: `main`
- **Device**: `plantos` at http://192.168.0.201 (web_server v3, port 80)

### Documents: what to trust

| Doc | Trust |
|---|---|
| `FSMINFO.md` | **Authoritative for FSM behavior** (see below) |
| `PINOUT.md` | Current, verified against `plantOS.yaml` on 2026-11-14 |
| `docs/README.md` | Index of `docs/` with a trust level per file. Start there for topic docs. |
| `docs/CONTROL_LOGIC.md` | Current. Rationale for pH/EC control, spec-vs-code table, the EC K-factor definition. |
| `docs/LESSONS.md` | Current. RISC-V alignment, no logging from callbacks/tasks, watchdog. |
| `docs/WEBUI_PERFORMANCE_CLEANUP_PLAN.md` | Current. Web UI slowness analysis and options. |
| `docs/DESK_DISPLAY_FIRMWARE.md`, `docs/HETZNER_*.md` | Interface contracts (`plantos/vitals`, `plantos/debug`). Do not break. |
| `docs/archive/*` | Background only, not a description of the code |
| `TODO.md` | The owner's file, reorganized 2026-11-14. The user edits it by hand. |
| `CHANGELOG.md` | Historical, ends at 0.9.1 (2025-12-15) |

## Commands (Taskfile)

```bash
task build             # compile (minutes cold, ~30 s incremental)
task test              # host unit tests (~1 s incremental)
task flash             # flash via USB
task run               # build + flash + logs   (OTA=true for OTA, IDFMON=true for decoded backtraces)
task snoop             # attach to logs only (USB, OTA fallback)
task log DURATION=1800 # capture logs to a timestamped file
task config_validate   # validate plantOS.yaml
task decode -- 0x...   # addr2line for crash addresses (FW=<sha8>: archived ELF of that build)
task reboot | clean
task cam:build         # camera node (ESP32-S3); also cam:flash, cam:run, cam:snoop, cam:config_validate
task leafcam:build     # leaf camera (second ESP32-S3); same subtasks as cam:*
```

**Production logs** (the device's MQTT `plantos/debug` log in Loki on kelso, ~1 year): `tools/plantos-logs.py`
runs the query over `ssh kelso` and prints one compact line per event, repeats collapsed. Examples: no args = alerts,
state changes, boots and errors of the last 12 h; `-s 3d -t alert`; `--from "29.11 22:00" --to "30.11 02:00" -t state,night`;
`-s 7d -t warn --count` (text histogram); `--types` lists the event types. Raw files and Influx: `docs/HETZNER_DEBUG_LOG_CAPTURE.md`.

**Crash decoding needs the ELF of the flashed build.** `task flash` and `task run` (all modes) call
`tools/archive-elf.sh` after a successful upload. It stores `elf-archive/firmware-<sha8>.elf.xz` (gitignored,
local to the flashing machine) and a line in `elf-archive/INDEX.txt` (date, commit, dirty). `<sha8>` is the
`fw=` value of the crash record (`Last crash: ... fw=660360e0`), so `task decode FW=660360e0 -- <pc> <ra> <bt>`
decodes a crash of any archived build. Flashing by other means (`esphome run` directly, web OTA upload) skips
this; run `tools/archive-elf.sh` by hand then. Open crash: `docs/CRASH_2026-12-08_IDLE_MISALIGNED.md`.

Enter the environment with `direnv allow` or `nix develop`. Without Nix, use a venv with
`esphome==2025.4.2` (not in git): `source .venv/bin/activate`. On the owner's Ubuntu laptop `task` is in
`~/.local/bin`; on the MacBook the venv (Python 3.12 via uv) also holds `task` (`go-task-bin`) and `esp-idf-monitor`. Host-side unit tests for the pure logic live in `tests/` (`task test`).
Verify everything else on hardware through the logs, the web UI and the LED.

## Architecture: 3-layer HAL (mandatory)

```
Layer 1  plantos_controller   FSM, all business logic, LED behaviors, status report (alerts: alert_service)
           │  actuator commands
Layer 2  actuator_safety_gate debounce, max durations, soft-start/stop (PWM ramp), cycling, runtime tracking
           │
Layer 3  plantos_hal          ONLY place touching hardware: GPIO/PWM outputs, sensors, LED,
                              Shelly Plus 4PM over HTTP (192.168.0.130)
```

- **Do not** create standalone components or YAML lambdas that drive actuators directly.
  New hardware gets a HAL method first: an abstract virtual in `HAL`, implemented in
  `ESPHomeHAL`, plus a setter/getter/callback triplet. It is wired through ASG and then
  called by the Controller.
- **HAL DI**: add a `CONF_*` key, add it to `CONFIG_SCHEMA`, then call `get_variable` and
  `cg.add(setter)` in `to_code()` (`components/plantos_hal/__init__.py`).
- Services injected into the controller: PSM (`persistent_state_manager`), `calendar_manager`,
  `alert_service`, the SNTP time source, and the HAL and ASG.

### Actuators (ASG / HAL IDs)

| ID | Hardware | Path |
|---|---|---|
| `WaterValve` | GPIO1 (MagValve) | LEDC PWM |
| `AcidPump` | GPIO4 (PP_1) | LEDC PWM |
| `NutrientPumpA` (Grow) | GPIO5 (PP_2) | LEDC PWM |
| `NutrientPumpB` (Micro) | GPIO6 (PP_3) | LEDC PWM |
| `NutrientPumpC` (Bloom) | GPIO7 (PP_4) | LEDC PWM |
| `AirPump` | Shelly socket 0 | HTTP |
| `WastewaterPump` | Shelly socket 2 | HTTP |
| `GrowLight` | Shelly socket 3 | HTTP |

Max durations are set under `actuator_safety_gate: max_durations:`; the PWM sliders are bound through `plantos_hal: pump_*_pwm_number:`.
Pump flow rates (mL/s) are configured in the `plantos_hal:` block; the acid pump's flow and dead time are overridden by its pulse calibration (NVS `AcidFlow`/`AcidDead`, web UI "Acid Pulse Test"); tank volumes come from the active preset.

### Sensors and pins

| GPIO | Function |
|---|---|
| 0 | TDS/EC analog (KS0429) through the `tds_sensor` component. Raw ADC comes from the leon-v ESPHome fork, because the stock ADC fails to compile on the C6. |
| 3 | DS18B20 water temperature (1-Wire) |
| 8 | WS2812 system LED (RMT) |
| 17 / 23 / 22 | Water level HIGH / LOW / EMPTY (XKC-Y23-V) |
| 18 / 19 | EZO pH UART TX / RX, **9600 baud** (`ezo_ph_uart`) |
| 20 / 21 | I2C SDA / SCL, BME280 at 0x76 (air temp, humidity, pressure) |

pH path: `ezo_ph_uart` → `sensor_filter` (outlier rejection) → HAL `readPH()`.

## FSM (CRITICAL)

**`FSMINFO.md` is the authoritative source for controller FSM behavior.**
Consult it before you touch states, transitions, triggers, actuator actions, timeouts or
PSM recovery. **Update it** in the same change whenever you modify any of those things.

- 22 states: `enum class ControllerState` in `components/plantos_controller/controller.h` (~line 54).
  The groups are INIT/IDLE/NIGHT/SHUTDOWN/PAUSE/ERROR, PH_*, EC_*, FEEDING, WATER_FILLING/EMPTYING
  and FEED_FILLING.
- Dispatch switch in `controller.cpp` `loop()`; the `handleXxx()` handlers live in the role files (grep for them).
- Public API (start*/set*/is*, auto toggles, setToShutdown/Pause/Idle, emergencyStop): the `public:` section of
  `controller.h` (~lines 91-497); operator actions for the web UI are in `operator_api.cpp`.
- pH dosing uses a K-factor (EMA-updated, exposed as the `ph_k_factor_slider` number).
  EC feeding uses `ec_K_feed_` (mL/L per µS/cm, dose = ΔEC × K, capped at the calendar dose).

## Presets (Anzucht / Mutter / Haupt)

The active preset is chosen at runtime (web UI group "Preset") and kept in NVS; first boot = Haupt. A preset = tank
volumes + function mask (`NUTRIENTS`, `WATER_FILL`, `DRAIN`, `AIR_PUMP`, `GROW_LIGHT`; pH is always available) + the
calendar of the same name with its own grow day + its own pH K-factor (NVS `PhK0`/`PhK1`/`PhK`). Defaults live in `plantos_controller: presets:` (the only place for
tank volumes; `plantos_hal` no longer has them); UI edits override them per preset in NVS. Code:
`plantos_controller/preset_model.h` (pure, host-tested), `grow_profile.*` (NVS store), `presets.cpp` (switch, edits,
refusals). New operations must declare their functions in `operationFunctions()` (the only capability table) and start
through `startAllowed()`; automatic triggers check `operationAvailable()`; never write `if (preset == ...)`. The
ActuatorSafetyGate blocks ON commands for actuators the preset lacks (`setActuatorBlocked`). Switching and editing are
allowed only in IDLE/NIGHT/SHUTDOWN/PAUSE/ERROR. `FSMINFO.md` "Presets" is authoritative. Placeholder values the owner
still has to measure are listed in `plan/TO_MEASURE.md`.

## Component inventory (`components/`)

Components used in `plantOS.yaml`:

| Component | Notes |
|---|---|
| `plantos_controller` (~7.3k lines) | Split by role: `controller.cpp` (setup/loop/dispatch/API), `ph_control.cpp`, `ec_control.cpp`, `water_ops.cpp`, `scheduling.cpp`, `health_checks.cpp`, `presets.cpp` + `grow_profile.*` + `preset_model.h`, `camera_watch.cpp` + `camera_check.*` (asks the camera node, switch "Camera Check", default OFF; pure parser and alert policy), `operator_api.cpp` (web UI actions and text getters), `status_report.cpp` (the "Print Status Report" text, values read at print time); pure math in `dosing_math.*`, `schedule_math.*` and `ph_settle.*` (pH settle curve: prediction and τ fit) (no ESPHome includes, host-tested). LED behaviors are in flat `*.cpp` files (`breathing_green.cpp` etc.). `CentralStatusLogger.*` only holds the I2C scan result from `i2c_scanner`. Alerts: `alerts().raise/resolve/notify` (see `alert_service` below). |
| `plantos_hal` (~2.0k) | Shelly HTTP runs in a FreeRTOS worker task (`shellyTaskLoop`, `esp_http_client`, 2 s timeout, poll every 30 s). Main thread ↔ task only via two queues; results are applied in `ESPHomeHAL::loop()`. The runtime switch "Shelly Integration" (`setShellyEnabled`) turns it off. The camera request (`camera_host`) has its own task, so a hanging camera cannot delay Shelly commands. |
| `actuator_safety_gate` (~1.6k) | Max durations, air pump cycling, per-preset actuator block. |
| `ezo_ph_uart`, `sensor_filter`, `tds_sensor` | sensors. `ezo_ph_uart`: the periodic read (T, then R every 5 s) is non-blocking (`poll_line_()`); operator commands (calibration, status query) still block, see the map at the top of `ezo_ph_uart.cpp`. |
| `device_page` | Serves `ui/app.html` (the custom Shelly-style page, gzipped into flash at build time) at `/app`, next to the ESPHome page at `/`. It finds entities by `name:`: renaming an entity breaks the matching control there (fix the `ENTITIES` table at the top of the page script). |
| `calendar_manager` | Phase tables per preset (`calendars: anzucht / mutter / haupt`, each a list of phases from `from_day`; the last phase holds forever). Validated and turned into `const` tables at build time by `phase_tables.py`. Day and sync date are kept per calendar in NVS (`calendar_slot_0..2`). Doses in mL/L, EC in mS/cm in YAML and µS/cm in C++. |
| `alert_service` | The alert book (since 2026-11-30): `raise(type, reason)` / `resolve(type)` / `notify(level, title, msg)`; level and title per type in one table (`alert_service.cpp`), never at the call site. Every raise and resolve is an event (log `ALERT:` / `[RESOLVED]`, MQTT `plantos/alerts` + retained `plantos/alerts/active` → Telegram via kelso). New alert types: add a row to the table. Contract: `docs/TELEGRAM_ALERTS_PLAN.md`. |
| `persistent_state_manager`, `wdt_manager`, `i2c_scanner` | support services |

`includes/wifi_scan.h` is pulled in only by `packages/debug.yaml` (`esphome: includes:`) for its "WiFi Scan" button, which blocks the loop.

## plantOS.yaml layout (approximate line numbers, grep before trusting them)

```
22 packages · 26 esphome (no on_boot lambda) · 107 logger · 127 wifi · 178 ota · 183 web_server (11 sorting_groups)
236 api · 252 mqtt (TLS, Hetzner; publishes plantos/vitals every 30 s) · 268 time · 283 external_components · 309 uart
337 light (internal) · 372 output · 416 one_wire · 422 sensor · 585 binary_sensor · 651 text_sensor · 755 button
1086 plantos_hal · 1165 alert_service · 1168 plantos_controller (presets) · 1226 ASG · 1272 ezo_ph_uart · 1327 PSM
1358 wdt_manager · 1371 calendar_manager (phase tables) · 1650 switch · 2022 number · 2301 select · 2321 script
(refresh_preset_ui) · 2337 interval
```

YAML lambdas are one call each into `components/plantos_controller/operator_api.cpp` (manual actuator switches, pump and
valve tests, day change, text getters). Put new UI logic there, not into a lambda. Boot-time configuration is declarative:
`actuator_safety_gate: max_durations:` / `air_pump_cycling:`, `plantos_hal: pump_*_pwm_number:`,
`plantos_controller: ph_k_factor_number:`.

**Debug package:** `packages/debug.yaml` holds the debug-only entities (verbose log switches,
direct GPIO switches, HAL mirror text sensors, Shelly and GPIO test buttons). Production builds
leave it out; uncomment the `debug:` line in the `packages:` block of `plantOS.yaml` for a debug build (never commit it enabled). Never put
anything that core lambdas reference by `id()` into it.

There are about 96 web UI entities in the production build (~125 with the debug package). Each one carries `web_server: sorting_group_id`
(`sg_status`, `sg_preset`, `sg_sensors`, `sg_controller_actions`, `sg_controller_settings`, `sg_calendar`,
`sg_actuators`, `sg_system`, `sg_debug_logging`, `sg_debug_gpio`, `sg_debug_hal`).
Give every new entity a group.

## Camera node (`camera_node/`)

A second device in the same repo: ESP32-S3-CAM (N16R8, 16 MB flash, 8 MB PSRAM, CH340 USB), same ESPHome version.
Address: 192.168.0.133 (DHCP reservation in the router) or `plantos-cam.local`.
It drives no actuators; the HAL rules above are for the C6. `camera.yaml` serves the stream (:8080, one viewer), a
snapshot (:8081) and the component `sensor_vision` on port 80: `/check?expect=<preset>`, `/status`, `/measure`.
**`docs/camera-protocol.md` is the contract with the C6**: change it, `PROTO`, `CAMERA_PROTO` and both sides in one commit. Pure logic
is in `vision_math.*` / `check_logic.*` (host tests: `tests/test_camera_vision.cpp`), the device part in
`sensor_vision.*` (HTTP task → worker task → answer; NVS, logging and sensor settings only in `loop()`) and
`calibration_api.cpp`. The calibration page `camera_node/ui/calibrate.html` is served at `/`; until a profile is
calibrated and activated there, every check answers `not_confirmed`.
Do not raise the drive strength of the camera clock pin and do not re-enable the `cam_hal` log (reasons in `common.yaml`).
S3 components go into
`camera_node/components/`, never into `components/`. With both boards on USB pass `CAM_DEVICE=/dev/ttyUSBx` to
`cam:*`, and check which port `task flash` / `task run` picks.

**Two cameras, one base:** `camera_node/common.yaml` is the package with everything both boards share (board, PSRAM,
WiFi, camera pins, stream, snapshot); `camera.yaml` (level camera, above) and `leafcam.yaml` add the rest. A change in
`common.yaml` reaches both cameras. The **leaf camera** (192.168.0.109, DHCP reservation, or `plantos-leafcam.local`; MAC 1C:29:04:31:1D:00) is live
picture only: stream :8080 and snapshot :8081 in 1024x768, ESPHome page on :80 with the select "Profile" (a label, set
by hand, never by the C6). It has no `sensor_vision` and the C6 does not know it. Plan and open points:
`docs/plan-leaf-camera.md`. Both boards look the same on USB: plug in only the one you flash, or flash over WiFi with
`task leafcam:flash CAM_DEVICE=192.168.0.109`.

## Known issues

- **Web UI frontend must match the firmware.** `web_server: local: true` embeds the 2025.4
  frontend. The remote `oi.esphome.io/v3/www.js` is always the newest and drops buttons,
  switches and numbers on 2025.4 (no `domain` field in SSE events). Re-check after an ESPHome
  upgrade. Background: `docs/WEBUI_PERFORMANCE_CLEANUP_PLAN.md`.
- PlatformIO lives in `<repo>/.platformio` (`PLATFORMIO_CORE_DIR`, set in `Taskfile.yml` and the
  devshell), not the shared `~/.platformio`. Other ESPHome projects on other versions swapped the
  toolchain there. After changing it, run `task clean` once.
- **New `.cpp` files are not picked up by an incremental build** (the ESP-IDF CMake file list is cached; the link then
  fails with undefined references). After adding a source file run
  `touch .esphome/build/plantos/src/CMakeLists.txt .esphome/build/plantos/CMakeLists.txt` (or `task clean`) and build again.
- **Flash size:** the device runs the 4 MB layout. `plantOS.yaml` has a commented opt-in for 8 MB (`partitions_8mb.csv`,
  keeps NVS in place). It needs **one USB flash**; never OTA an 8 MB build onto the 4 MB layout, and never set
  `flash_size` alone (ESPHome's generated layout moves NVS and loses grow day, K-factors and calibration).
- **Soft-start is not active**: `ActuatorSafetyGate::setRampDuration()` is never called, so outputs switch at once.

## Coding rules

- **Non-blocking only**: no `delay()` in `loop()` paths. Use `millis()` deltas. The remaining
  `delay()` calls in `ezo_ph_uart.cpp` are in operator-triggered command paths only (calibration, status
  query); they are tech debt, don't add more.
  Network I/O goes into the HAL's Shelly worker pattern, never into `loop()`.
- No `ESP_LOG*` from ISR, callback or worker-task context. Set a flag and log in `loop()`
  (RISC-V alignment crashes).
- Template switch lambdas must return cached values. Don't call NVS `loadState()` in them.
- ESPHome sensor component layout: `__init__.py` (empty), `sensor.py` (schema), `*.h/*.cpp`.
  Use `PollingComponent` for periodic work and `Component` for event-driven work.
- Name new components for their eventual role, not for their first feature.
- **Git:** agents may commit and push on their own. Use small commits that build, with short English
  messages. Keep only `main`: no branches are left for the user to merge, and any short-lived
  branch gets merged and deleted by the agent. Never commit `secrets.yaml`.
