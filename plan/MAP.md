# Code map (rewritten 2026-11-28 at the end of the Nov 2026 overhaul)

Line numbers and counts are approximate. Grep before you trust them. `AGENTS.md` has the rules and the
`plantOS.yaml` section index; this file is only "where is what".

## Top level

| Path | What | Note |
|---|---|---|
| `plantOS.yaml` | **The firmware config**, ~2350 lines | Every lambda is one call into the controller (`operator_api.cpp` or a start*/set* method) |
| `packages/debug.yaml` | Debug-only entities (~720 lines), raises the log level to DEBUG, pulls in `includes/wifi_scan.h` | Enabled by uncommenting the `debug:` line in the `packages:` block (~line 24) |
| `partitions_8mb.csv` | Prepared 8 MB partition table (NVS at today's offset) | **Not enabled.** Needs one USB flash, never OTA |
| `components/` | Custom C++ components, ~15.7k lines | See below |
| `tests/` | Host unit tests (`task test`): ~315 tests in `test_*.cpp`, stubs in `stubs/`, golden 120-day table in `golden/` | `tests/README.md` lists what each file covers |
| `Taskfile.yml` | build / test / flash / run / snoop / log / decode / reboot / clean | |
| `FSMINFO.md` | **Authoritative** FSM description (~940 lines) | |
| `AGENTS.md` (`CLAUDE.md` → symlink) | Agent guide: architecture, rules, pins, known issues | |
| `PINOUT.md` | Pin table + "Changing a pin" checklist | |
| `TODO.md` | The owner's list | Section "From the Nov 2026 overhaul" |
| `CHANGELOG.md` | Historical, ends at 0.9.1 | |
| `docs/` | Topic docs + `docs/archive/` | Index and trust levels: `docs/README.md` |
| `plan/` | The overhaul: `README.md` (result), `LOG.md`, `TEST_ON_DEVICE.md` (first-flash checklist), `TO_MEASURE.md`, `QUESTIONS.md`, `WEAKNESSES.md`, `ui-eval/` (custom web UI prototype) | |
| `shelly-scripts/airpump-sequence.js` | A script that runs **on the Shelly** | |
| `Hardware/` | PCB, Gerber, BOM, Altium | Keep |
| `flake.nix/.lock` | Nix devshell (ESPHome 2025.4.2) | Machines without Nix use `.venv` (not in git) |
| `secrets.example.yaml` | Template | `secrets.yaml` holds the real values: never print or commit |

## Components (lines = .cpp + .h)

| Component | ~Lines | Role |
|---|---|---|
| `plantos_controller` | 7.3k | FSM (22 states), business logic, presets, status report, LED behaviors |
| `plantos_hal` | 2.0k | The only hardware access point. Shelly HTTP worker task, pump flow rates, air sensor (`readAir()`) |
| `actuator_safety_gate` | 1.6k | Max durations (`max_durations:`), air pump cycling, per-preset actuator block, runtime tracking |
| `ezo_ph_uart` | 1.3k | EZO pH over UART. Periodic read non-blocking (`poll_line_()`); operator commands still block (map at the top of the .cpp) |
| `calendar_manager` | 0.5k | Phase tables per preset (`phase_tables.py` → `phase_table.h` at build time), day per calendar in NVS (`calendar_slot_0..2`) |
| `persistent_state_manager` | 0.6k | NVS wrapper + PSM event (crash recovery) |
| `i2c_scanner`, `wdt_manager`, `sensor_filter`, `tds_sensor`, `alert_service` | 0.2-0.5k each | Support and sensors |

Python codegen per component: `components/<name>/__init__.py` (schema + `to_code`). Config keys reach C++ setters
only through it.

## Controller files (`components/plantos_controller/`)

| File | ~Lines | What |
|---|---|---|
| `controller.h` | 1220 | States (`enum class ControllerState`, ~54), public API (~91-497), members and constants |
| `controller.cpp` | 1210 | `setup()`, `loop()` (~107) with the dispatch switch, PSM recovery at the end of INIT, `canStart()`, start*/set* API |
| `ph_control.cpp` | 800 | PH_* handlers, pH K-factor, 3-point calibration (table-driven) |
| `ec_control.cpp` | 670 | FEEDING, EC_* handlers, mother mix, EC K-factor learning, EC calibration |
| `water_ops.cpp` | 340 | WATER_FILLING / WATER_EMPTYING / FEED_FILLING, reservoir change |
| `scheduling.cpp` | 250 | Night mode, grow light, auto triggers (auto-feed, auto-fill, auto reservoir change) |
| `health_checks.cpp` | 220 | Shelly health, temperature alerts, sensor and water level plausibility, calibration reminders |
| `presets.cpp`, `grow_profile.*`, `preset_model.h` | 330 + 80 + h | Presets: switch, edits, refusals; NVS store; pure model and capability table |
| `operator_api.cpp` | 210 | What the YAML lambdas call: manual switches, pump/valve tests, day change, text getters |
| `status_report.cpp` | 160 | "Print Status Report" text |
| `CentralStatusLogger.*` | 170 + h | Alert book ("Alert State" text) + I2C scan result |
| `dosing_math.*`, `schedule_math.*` | 170 + 90 + h | Pure math, no ESPHome includes, host-tested |
| `*_pulse.cpp`, `breathing_green.cpp`, ... , `led_behavior.*`, `FeedFillingBehavior.*` | | LED behaviors |

## Where configuration lives now

| Value | Where | Runtime? |
|---|---|---|
| Tank volumes, function set per preset | `plantos_controller: presets:` (YAML defaults) → NVS `preset_slot_0..2` once edited | yes (group "Preset") |
| Active preset | NVS `preset_active` | yes ("Preset" select) |
| Calendar (pH range, A/B/C mL/L, light times, EC target) per preset | `calendar_manager: calendars:` phase lists | day only |
| Pump flow rates, PWM | `plantos_hal:` (flow), PWM `number` entities bound via `pump_*_pwm_number:` | PWM yes |
| Max actuator durations, air pump cycling | `actuator_safety_gate: max_durations:` / `air_pump_cycling:` | cycling periods yes |
| pH K-factor | NVS `PhK`, slider via `ph_k_factor_number:` | yes |
| EC K-factor | NVS `EcKv3` (mL/L per µS/cm, learned) | no (learned) |
| Night mode, EC multiplier, reservoir day, mother mix volume | `number` entities | yes |
| Shelly IP 192.168.0.130 | `plantos_hal:` | no |

## Build numbers (production, ESPHome 2025.4.2, 4 MB layout)

- 2026-11-14 sprint start: flash 1,583,438 B (86.3 %), RAM 39,256 B.
- 2026-11-28 end: flash 1,400,288 B (76.3 %), RAM 37,356 B. Debug build: see `LOG.md`.
- The board has 8 MB; the device runs the 4 MB default layout. `partitions_8mb.csv` is the prepared opt-in.
- Old `BLE-Shelly` branch: tag `archive/BLE-Shelly`.

## Device facts

- `plantos` @ http://192.168.0.201. Shelly Plus 4PM @ 192.168.0.130 (sockets 0 air, 2 wastewater, 3 light).
- MQTT/TLS to the Hetzner broker, topic `plantos/vitals` every 30 s (`"preset"` is the last key). The desk display
  consumes it (`docs/DESK_DISPLAY_FIRMWARE.md` is the contract, don't break it).
- Firmware on the device: `99a181e` (pre-overhaul) until the first flash per `TEST_ON_DEVICE.md`.
