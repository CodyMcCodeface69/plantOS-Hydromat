# Telegram alerts: plan

Status (2026-11-30): **phase A and C running on kelso**, phase B built (on the device with the next flash). Source: `TODO.md`
"Telegram alert backend (`alert_service` has only the log backend)". Operating notes for the server live in
kelso's `/root/CLAUDE.md` ("Hydromat: Alerts und Fehlersuche im Chat"), code in `/root/plantos-logging/alerts/`
(kelso-server repo).

**Interface contract (do not change these log texts without updating `alerts/rules.py` on kelso):**
`ALERT: <TYPE> - <reason>`, `[RESOLVED] <TYPE>`, `State <A> -> <B>` (and the old `State transition: A → B`),
`ESPHome version`, `System rebooted`; the `plantos/vitals` keys `ph`, `ec`, `water_temp`, `water_empty`
(true = water at the sensor), `preset`; ESPHome's `plantos/status` online/offline.

Goal: problems with the tank reach Luis's phone within minutes, without false alarms that teach
him to ignore them. Delivered through the **existing Telegram bot on kelso** (the
`telegram-bridge` bot, chat = Luis), so a reply to an alert lands in the Claude chat that can look
into Loki/Influx.

## 1. What exists today

**Firmware: three alert paths, none leaves the device as an event**

| Path | Used for | Output today |
|---|---|---|
| `AlertService::alert()` (`components/alert_service`) | reboot, "State restored: SHUTDOWN/PAUSE", "Operation interrupted" | `LogAlertBackend` only (ESP_LOG), rate limit 30 min per title. The `AlertBackend` interface was made for a Telegram backend |
| `CentralStatusLogger::updateAlertWithContext()` | pH too low/high with no correction possible, water fill / drain timeouts | `[E] ALERT: <TYPE> - <reason>` + root cause / recovery lines in the log |
| `CentralStatusLogger::updateAlertStatus()` | `TEMP_CRITICAL`, `TEMP_HIGH/LOW`, `PH_CRITICAL`, `EC_HIGH/LOW`, `PH/EC_PLAUSIBILITY`, `EC_CALIB_ERROR`, `SHELLY_OFFLINE`, `WATER_LEVEL_LOGIC_ERROR`, `PH/EC_CALIBRATION_DUE` | **silent**: only the alert book (status report, "Alert State" text). Some callers log their own WARN |

**What reaches kelso:** `plantos/vitals` (JSON every 30 s → Influx), `plantos/debug` (every log
line → Loki, file, Nextcloud), and ESPHome's default `plantos/status` = `online` / `offline`
(birth message + MQTT Last Will, so the broker publishes `offline` when the device drops).

**Telegram on kelso:** `/root/telegram-bridge/bridge.py` (systemd `telegram-bridge`) long-polls the
bot and passes Luis's messages to `claude -p`; `notify_owner()` sends out-of-band messages.
`health-check.sh` (cron, 15 min) already sends alerts through the same bot with `curl
sendMessage`. Token: `BOT_TOKEN` in `/root/.env`; chat id = Luis's user id `8591034069`.
Only one process may call `getUpdates`, but any number may call `sendMessage`.

## 2. Architecture

```
ESP32 ──MQTT──▶ mosquitto ─┬─ plantos/status (LWT) ──┐
                           ├─ plantos/vitals ────────┤
                           ├─ plantos/debug ─────────┤   (phase A: parse ALERT:/boot lines)
                           └─ plantos/alerts (new, B)┤
                                                     ▼
                                    plantos-alerts (new container, plantos-logging stack)
                                    rules · dedup · repeat · quiet hours · state file
                                                     │ sendMessage (same bot)
                                                     ▼
                                    Telegram chat with Luis  ◀── replies ── telegram-bridge
                                                                           (Claude: Loki/Influx, mute)
```

Why a separate sender instead of an HTTP endpoint in `bridge.py`: the bridge restarts for re-auth
and is busy while `claude -p` runs; alerts must not depend on it. Same bot and chat, so it is
still "the bridge" from Luis's side, and replies go to Claude. (Alternative considered: Grafana
unified alerting with its built-in Telegram contact point. Rejected: one Telegram message per
firmware event, resolve messages and quiet hours are awkward there, and it cannot read
`plantos/status` or `plantos/alerts` without first piping them into Influx/Loki.)

## 3. Phase A: server only, no flash

A small Python service `plantos-alerts` in `/root/plantos-logging/alerts/` (paho-mqtt, stdlib
otherwise), one more service in the compose file, MQTT user `alerts` (read-only), internal
`mosquitto:1883` like `mqtt-debug-logger`. Secrets: Luis adds `PLANTOS_ALERT_BOT_TOKEN` (= the
bridge's `BOT_TOKEN`) to `/root/plantos-logging/.env` himself (Claude does not read `.env` files).

### Rules (defaults, all in one `rules.yaml`)

| Key | Source | Fires when | Level | Clears when |
|---|---|---|---|---|
| `offline` | `plantos/status` + vitals age | `offline` for 3 min, or no vitals for 5 min | critical | `online` and vitals again (message "back after N min") |
| `reboot` | debug log `ESPHome version` / boot lines | device booted | info | — (one-shot) |
| `ph_hard` | vitals `ph` | outside 5.0–7.5 for 10 min (calendar-independent hard band, same as the firmware's PH_CRITICAL; the finer per-phase window is the firmware's job) | critical | back inside 5.2–7.3 for 10 min |
| `water_temp` | vitals `water_temp` | < 15 °C or > 28 °C for 15 min | warning | 1 °C hysteresis |
| `water_empty` | vitals `water_empty` | `true` for 10 min | critical | `false` |
| `ec_dry` | vitals `ec` | < 200 µS/cm for 30 min (probe dry / tank empty) | warning | ≥ 300 |
| `sensor_missing` | vitals | `ph`, `ec` or `water_temp` absent (NaN) for 15 min | warning | present again |
| `fw_alert` | debug log `ALERT: <TYPE> - <reason>` | each line | critical | firmware `[RESOLVED] <TYPE>` line |

The firmware alerts that are silent today (`TEMP_CRITICAL`, `PH_CRITICAL`, `EC_HIGH`, ...) are
only partly covered in phase A, through the vitals rules. Phase B closes that gap.

### Noise control

- One active alert per key; a new message only on fire, on clear ("✅ resolved after 42 min"),
  and as a reminder while active: critical every 2 h, warning every 12 h.
- Quiet hours 23:00–07:00 Berlin for warning/info: held and sent as one digest at 07:00.
  Critical always goes out at once.
- Flap guard: a key that fires and clears more than 3 times in 1 h is held until it has been
  stable for 30 min, then sent as one message ("flapping: 5× in 1 h").
- Grace period after the service starts (5 min) and after a device reboot (10 min) for the
  vitals rules, so a restart does not produce a burst.
- State (active alerts, last sent, mute) in `alerts/state.json`, so a container restart neither
  repeats nor loses alerts.

### Message format

```
🔴 PlantOS: pH 4.1 below 5.0 (10 min)
Haupt · day 70 · IDLE · EC 1096 µS/cm · water 24.1 °C
Grafana: https://hydromat.kelsocorner.de/d/plantos-debug?from=...&to=...
```

The link opens the Debug dashboard at ±30 min around the event, so graphs and log lines are one
tap away. Context values come from the latest vitals (and, after phase B, from the alert payload).

### Self-monitoring

- `plantos-alerts` writes a heartbeat file every minute; `/root/telegram-bridge/health-check.sh`
  (already runs every 15 min) gets a fourth check: heartbeat older than 10 min or container not
  running → Telegram message via the existing path.
- Command `--test` sends one test message ("PlantOS alerts: test, rules loaded: N").

### Tests

- Rule engine as a pure module (`rules.py`: input events + time → messages), unit tests with
  plain `python3 -m unittest`, no MQTT.
- **Replay test** against real history from Loki / the Nextcloud archive: 2026-11-17 04:06–04:20
  (13 min gap → exactly one `offline` + one resolve), 2026-11-28 13:55–18:40 (refill: pH 6.5 →
  4.1 → 5.5, `ph_hard` fires once, `ALERT: PH_TOO_LOW` once, no flapping), and one normal day
  (2026-11-26: zero messages apart from the daily summary if enabled).

## 4. Phase B: firmware publishes alert events (`plantos/alerts`)

**Status 2026-11-30: built, host-tested, compiles; on the device after the next flash.** Server side
(kelso `plantos-alerts`) already consumes it; until the first event arrives it keeps parsing the log.

**Decided 2026-11-29 (Luis):** no alert stays silent. The status logger is no longer the centre (the
dashboards replaced the status report for looking at the system), so alerts are built properly as
events in `AlertService` instead of being bolted onto `CentralStatusLogger`.

As built:

1. **`AlertService` is the alert book** (`components/alert_service`). The controller calls
   `alerts().raise(type, reason)` / `raiseWithContext(...)` / `resolve(type)` / `notify(level, title, msg)`;
   `alerts()` is the injected service or an internal one (host tests). `CentralStatusLogger` only keeps
   the I2C scan result. The "Alert State" text is `alertStateText()` (most severe alert first).
2. **Events:** the first `raise` of a type is RAISED, later calls only refresh the text; `resolve` of an
   active type is RESOLVED (with the active time); `notify` is a one-off NOTICE (reboot, state restored,
   operation interrupted, duration adapted), at most once per 30 min per title. A type raised again within
   10 min of its resolve stays silent (flap guard) until it has been resolved again.
3. **Levels and titles** per type in one table (`alert_service.cpp`), never at the call site; unknown
   types are WARNING with the type as title. Calibration due = INFO. `DURATION_ADAPTED_<pump>` is now a
   notice (a shortened dose is not a lasting condition).
4. **Log backend** (always): `ALERT: <TYPE> - <reason>` at E/W/I by level, plus the context lines once;
   `[RESOLVED] <TYPE> (was active for N s)`; `[NOTICE] <title> - <msg>`. Tag `alert`.
5. **MQTT backend** (YAML `alert_service: mqtt_topic: plantos/alerts`): events wait in a ring buffer
   (8, oldest dropped) and are published from `loop()` when MQTT is connected (QoS 1, not retained).
   A retained snapshot of the active alerts goes to `plantos/alerts/active` on every change and every
   10 min, so the server can reconcile after a reboot or a lost event.
6. **Payloads (contract):**
   ```json
   plantos/alerts:
   {"event":"raised","type":"TEMP_CRITICAL","level":"critical","title":"Temp Critical",
    "msg":"Water temp CRITICAL: 33.0°C (limit: >32°C)","action":"...","state":"IDLE","preset":"Haupt","day":70,"ts":1795888117}
   {"event":"resolved","type":"TEMP_CRITICAL","level":"critical","title":"Temp Critical","msg":"...","active_s":1800,...}
   {"event":"notice","level":"info","title":"System rebooted","msg":"...",...}
   plantos/alerts/active (retained):
   {"alerts":[{"type":"EC_CALIBRATION_DUE","level":"info","title":"EC Calibration Due","msg":"...","active_s":600}],"ts":1795888117}
   ```
   `action` only when set, `day` only with a calendar, `ts` = unix time or 0 before SNTP.
7. **Server** (`plantos-alerts`): raised/resolved → alert with start and end message (reminders by level,
   none for info); notice → one message ("System rebooted" = reboot); snapshot → raises what is missing
   and ends what is no longer listed, except within 10 min after a reboot. Log parsing of `ALERT:` /
   `[RESOLVED]` / reboot lines stops after the first event (fallback for older firmware only).
8. **Changed semantics** (replaces the pinned SUSPECT of 2026-11-15): an alert raised again after its
   resolve is active again and reported again; `hasActiveAlerts()` no longer counts resolved entries.
   Tests: `tests/test_alerts.cpp`; server: `alerts/test_rules.py` (`FirmwareEvents`).

## 5. Phase C: replies through the bridge (done 2026-11-29)

Built: kelso `/root/CLAUDE.md` section "Hydromat: Alerts und Fehlersuche im Chat" (tools, log lines, debugging
recipes incl. the 2026-11-28 overcorrection), `alerts/hydroq.py` (read-only Loki/Influx queries in Berlin time),
`alertctl.py mute|unmute|status|summary|test`, morning update block "🪴 Hydromat" from `alertctl.py summary`.
Original plan:

- A section "PlantOS" in `/root/telegram-bridge/system-prompt.txt`: where vitals (Influx, read-only
  Flux query via `docker exec`) and logs (Loki on `127.0.0.1:3100`) are, so "what's going on?" as
  a reply to an alert gets an answer from the data.
- Mute: Claude in the bridge writes `alerts/mute.json` (`{"until": ..., "keys": [...]}`);
  `plantos-alerts` reads it each minute. Example: "mute pH 2 h" while refilling.
- Daily summary (optional, also the "daily report" from the vacation-mode TODO): 09:00, one
  message with grow day, pH/EC min–max of the last 24 h, fills/feeds, alerts. Off by default.

## 6. Order and effort

| Step | Where | Effort | Needs |
|---|---|---|---|
| A1 rule engine + tests + replay | kelso, `alerts/` | ~half a day | — |
| A2 container, MQTT user, token, test message | kelso | 1 h | Luis puts the token into `.env` |
| A3 health-check extension, docs in `/root/CLAUDE.md` + `HETZNER_*` | kelso, repo | 1 h | — |
| B firmware events + server switch | repo + kelso | ~1 day | next flash |
| C bridge prompt, mute, daily summary | kelso | 1–2 h | — |

## 7. Decisions for Luis

1. Same bot as the Claude bridge (replies go to Claude), or a separate alerts bot?
2. Thresholds in the rules table: OK as defaults? Especially the pH hard band 4.5–7.5 and water
   temperature 15–28 °C.
3. Quiet hours 23:00–07:00 for warnings: yes / other times?
4. Daily summary at 09:00: yes / no?

## PAUSE (since 2026-12-05)

PAUSE is the probe-cleaning / maintenance state. While the firmware is in PAUSE, or in a pH/EC
calibration started from PAUSE (it returns to PAUSE), `plantos-alerts` sends nothing: no vitals rules
(their conditions are not even counted), no firmware alerts, no reminders. Instead:
`⏸️ Hydromat in PAUSE: Alerts stumm…` on entry, `⏸️ Hydromat seit X in PAUSE…` every hour (not in
quiet hours 23-07), `▶️ PAUSE beendet nach X` on exit. After the pause the vitals rules count from zero
and firmware alerts that are still active are sent. State comes from the firmware's `State A -> B`
log lines (`rules.py` `_pause_follow`, kelso commits `c8f8abb`, follow-up for a service restart).

Deploying `plantos-alerts`: `rules.toml` is mounted (`docker compose restart plantos-alerts` is enough);
`rules.py` / `service.py` are copied into the image, so code changes need
`docker compose up -d --build plantos-alerts`.

