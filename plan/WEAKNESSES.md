# Observed weaknesses

Found during a quick survey on 2026-11-14. These are **observations with evidence**, not a to-do list.
Verify before acting; some may be harmless.

## Structure
- `controller.cpp` has 4854 lines in a single file: FSM, dosing math, LED, reporting and the
  calendar glue together. `controller.h` alone has 1206 lines of public API.
- `plantOS.yaml` has 110 lambdas. A lot of the business logic lives in YAML (`on_boot`, button handlers,
  intervals, template sensors). That logic is hard to read, hard to test and is compiled into
  `main.cpp`.
- Two `CentralStatusLogger` copies (`plantos_controller/` and the dead `central_status_logger/`).
  `i2c_scanner` includes the controller's copy, a cross-component coupling.
- LED behaviors live as flat `*.cpp` files in the controller. The `led_behaviors/` directory is empty.
- Docs sprawl: ~10k lines in `docs/`, plus `TODOFSMUNIFICATION.md` (2031 lines) and a
  `MIGRATION_GUIDE.md` for a migration that is long finished. Several docs contradict the code.

## Size and speed
- Flash is 86 % full, so there is little headroom for new features or a custom UI.
- 1247 `ESP_LOG*` calls in components. Many format strings stay in flash even when the log level
  filters them out at runtime. The compile-time level is DEBUG.
- 50 uses of `std::string` in the controller (heap churn, code size). `CentralStatusLogger` is ~1.3k lines
  just to build a report.
- MQTT over TLS (mbedTLS) is a large flash and RAM cost. It feeds Grafana, so it is needed.
- Measurements from October (see `docs/WEBUI_PERFORMANCE_CLEANUP_PLAN.md`): loop lag came from LED publishing
  and synchronous HTTP. Both are fixed. No newer loop-time measurement exists.

## Configurability
- The tank volumes, the 120-day schedule, the grow start date and the actuator max durations are all **compile-time**.
  Switching between Anzucht, Mutter and Haupt means editing YAML and reflashing.
- The schedule is one JSON string in YAML with 120 near-identical lines. There is no notion of
  "phases", and no second schedule.
- There is no concept of "which actuators or functions exist in this setup". The FSM assumes the full main-tank hardware
  (air pump during mixing, wastewater pump, 3 nutrient pumps).

## Robustness and tech debt
- 8 `delay()` calls in `ezo_ph_uart.cpp` command paths (known, documented debt).
- The `Taskfile.yml` targets `decode` and `IDFMON` point at `~/.platformio`. Since the
  project-local `PLATFORMIO_CORE_DIR` they won't find the toolchain.
- `secrets.example.yaml` doesn't validate as shipped (empty `wifi_bssid`).
- Stale pin labels (DS18B20 "GPIO23" vs the real GPIO3) in the YAML and the status report, and old pump GPIOs in
  switch comments (see AGENTS.md "Known issues").
- There are no automated tests at all. The pure logic (dosing math, calendar lookup, preset
  parsing) could be tested on the host without hardware. With no flashing possible, that
  might be worth a lot right now.

## Repo hygiene
- `esptool_venv/` (a full Python venv, 452 files) is committed. So are 4 log captures
  and `boot_logs.txt`.
- The `BLE-Shelly` branch (1 commit, Jan 2026, +1353 lines) has gone stale next to `main`.
- `www/webserver-v2.*` is probably unused with `version: 3`.
- `.gitignore` is missing `.venv/` (only excluded locally through `.git/info/exclude`).

## Status at the end of the overhaul (2026-11-28)

The sections above are the survey of 2026-11-14 and stay as written. What became of each point:

| Point | Status |
|---|---|
| `controller.cpp` 4854 lines | Split by role (`f6039f4`), simplified (`95471da`): 1210 lines + role files, see `MAP.md` |
| 110 YAML lambdas, `on_boot` logic | Each lambda is one controller call (`ccaa4e2`); `on_boot` replaced by config keys (`e405ad6`) |
| Two `CentralStatusLogger` copies | One left, cut to alert book + I2C scan (`155af76`) |
| Docs sprawl, repo hygiene, Taskfile paths, `secrets.example.yaml`, stale pin labels | Resolved 2026-11-14 (phase 1) |
| Flash 86 %, log level DEBUG, TLS cost | Flash 76.3 %, production log level INFO, mbedTLS / WiFi / MQTT trimmed (see `LOG.md`) |
| Compile-time tank volumes, schedule JSON, no function sets | Runtime presets with phase-table calendars (`8521ee2`, `bf6659b`) |
| `delay()` in `ezo_ph_uart` | Periodic read non-blocking (`4caad97`, `75fafd5`); operator command paths still block (documented) |
| No automated tests | ~315 host tests (`tests/`, `task test`) |
| EC dose formula inverted, dose counted twice for K learning | **Fixed 2026-11-28** (`86fc5f0`): dose = ΔEC × K, counted once |
| Auto-feed / auto reservoir markers lost on reboot, reservoir weekday in UTC | Fixed (`6cff4b4`, `9cf2287`) |
| Calendar day > 255 wraps, `getCurrentGrowDay` without caller | Fixed: `uint16_t` day, dead code removed |
| `enableCycling(AirPump, false)` stale state | Fixed (`59262c5`) |
| WATER_FILLING / EMPTYING open only within 100 ms of entry | Fixed (`9a7c5a0`) |
| PSM recovery never matched fill/drain events | Fixed (`652266c`) |

Still open (observations, not orders):

- ASG soft-start ramp is never configured (owner question in `QUESTIONS.md`).
- pH dosing uses the 27.4 L delta volume, not the total; `PH_PROCESSING` uses the HAL range 5.5-6.2 while
  `PH_CALCULATING` uses the calendar range; any pH above 5.85 doses at least 0.5 mL.
- An alert type that was resolved once is never raised again until reboot (`updateAlertStatus` only updates the
  resolved entry): EC_HIGH, EC_LOW, PH_CRITICAL. `hasActiveAlerts()` also counts resolved entries. Pinned by
  `// SUSPECT:` tests in `tests/test_alerts.cpp`; kept on purpose so far. Relevant for watching the new EC dosing:
  look for the `EC_HIGH` log line, not only the alert.
- `ezo_ph_uart` with `*OK` response codes on (factory default `RESPONSE,1`) shifts the answers by one line; the
  deployed circuit runs `RESPONSE,0`. A replacement circuit must be set to `RESPONSE,0` (`tests/test_ezo_ph_uart.cpp`).
- pH calibration: the "30 s wait between batches" never existed in practice (removed, timing unchanged).
- Generated `main.cpp.o` was 109 KB (`setup()` 48 KB) before the lambda move; not re-measured.
- No loop-time measurement on hardware since October.
