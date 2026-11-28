# Open questions for the owner

The owner answers asynchronously. Park a question here, pick a sensible default, note it in
`LOG.md` and continue. Move answered questions to the bottom section.

## Open (most important first)

1. **Anzucht hardware** (not answered on 2026-11-14): which of nutrient pumps A/B/C, water valve + level sensors,
   wastewater pump, air pump, grow light does the Anzucht setup have? Default until answered: none of them
   (pH probe + acid pump only). All five are switchable in the UI, so a wrong default costs five taps.
2. **Presets: K-factors** (2026-11-15): the pH and EC K-factors stay global, so a factor learned on the Haupt tank
   is reused after a switch to Mutter or Anzucht; the EMA adapts within a few corrections. Per-preset K-factors?
   Default: global (as decided). With the EC fix the EC K-factor now matters for dosing, so this is more relevant.
3. **Presets: auto switches** (2026-11-15): Auto pH / Auto EC/Feeding / Auto Water Level / Auto Reservoir Change and the
   Grow Light Schedule switch are global, not per preset. Per preset? Default: global.
4. **Alerts that never come back** (2026-11-14): once EC_HIGH, EC_LOW or PH_CRITICAL was resolved, the same alert is
   not raised again until a reboot (`WEAKNESSES.md`). Fix it? Default: unchanged.
5. **Custom UI direction**: open `plan/ui-eval/prototype/index.html?mock` (5 minutes). Is this the direction? If yes:
   serve it from the ESP at `/app` next to the ESPHome page (recommended, about +21 kB flash), or replace the ESPHome
   page? Default: nothing built into the firmware.
6. **Soft-start**: the ASG PWM ramp is never configured, so pumps switch on at once. Was that deliberate? Default: leave off.
7. **Presets: grow light without schedule** (2026-11-15): with "Grow Light Schedule" off (Shelly scripts run the
   light), a switch to a preset without Grow Light turns the light off, and switching back does not turn it on again
   (that is up to the Shelly script). OK? Default: as described.
8. **Assert messages**: the build uses silent assertions (saves 58.7 KB). A failed assert still reboots and the
   backtrace is decodable with `task decode`, but the file/line text is gone from the log. Default: keep the saving.
9. **Error names**: turning off `CONFIG_ESP_ERR_TO_NAME_LOOKUP` would save about 7.5 KB but turn ESP-IDF error names in
   logs into "UNKNOWN ERROR". Default: not done.

## Answered
- Presets: runtime-switchable. They differ in tank volume, calendar and active actuators. (2026-11-14)
- Custom UI: evaluation only. (2026-11-14)
- Flashing: not possible, build only. A small test grow runs with an old mother plant. (2026-11-14)
- Cleanup: deleting and archiving is allowed. (2026-11-14)
- Git: the agent decides. End state is a clean `main` with no branches left to merge. (2026-11-14)
- `plantos.pdf`: not needed, already deleted. (2026-11-14)
- Mutter/Anzucht values: the owner measures them later. Use placeholders for now and list them in `plan/TO_MEASURE.md`. (2026-11-14)
- Grow day: own start date / day counter per preset. (2026-11-14)
- Calendar end: hold the last phase; calendars are phase tables. (2026-11-14)
- Editing: tank volumes + function switches in the UI (NVS per preset), calendars in YAML. (2026-11-14)
- Refactoring: aggressive is fine, but note everything that might change behavior and needs a real-life test
  (`plan/TEST_ON_DEVICE.md`). (2026-11-14)
- Mutter hardware: nutrient pumps, water valve + level sensors, wastewater pump. No air pump, no grow light. (2026-11-14)
- Log level: INFO in production, DEBUG in the debug build. (2026-11-14)
- `BLE-Shelly`: tag + delete, keep only the 8 MB partition idea as an opt-in. (2026-11-14)
- **EC dosing bug** (answered 2026-11-28): fix it. Dose = ΔEC × K (mL/L per µS/cm), start K 0.0025, clamp
  0.0005-0.01, new NVS key `EcKv3`, the cycle dose is counted once for learning. Still capped at the calendar dose.
- **Security** (answered 2026-11-28): leave it for now (no OTA password, no API encryption, no web auth). Background:
  action URLs accept GET with `Access-Control-Allow-Origin: *`, so anyone in the LAN, and any web page opened there,
  can trigger actions or flash. Revisit later; a new OTA password must be set with a flash that still uses the old one.
