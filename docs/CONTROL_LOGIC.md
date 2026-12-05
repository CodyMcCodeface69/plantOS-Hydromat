# Control logic: why it works this way

Written 2026-11-14. This is the short, current summary of the three German design specs of
March 2026 that the controller was built from. The originals are in `docs/archive/`
(`pH_Regellogik.md`, `EC_Feeding_Logik.md`, `Steuerungslogik.md`); code comments cite them by
file name and section number.

**What happens in which state is in `FSMINFO.md`, and that file wins.** This note only holds the
reasoning and lists where the code differs from the specs. All values below were read from the
code on 2026-11-14 (`controller.h`, `controller.cpp`, `plantOS.yaml`).

## pH

- In this system pH only drifts **up**: tap water refills raise it, and plants release OH⁻ while
  taking up nitrate. So there is only an acid pump. A pH below the window cannot be corrected and
  raises the `PH_TOO_LOW` alert.
- Drift inside the window is wanted (it sweeps nutrient availability). Correction starts when pH is
  above the day's `ph_max` from the calendar and aims at **5.85** (`PH_CORRECTION_TARGET`), not at
  the middle of the window.
- Dose: `dose_mL = (pH − 5.85) × tank_volume_L × K × 0.6` (`PH_DOSE_FRACTION`), clamped to 0.5 mL and
  `min(0.5 mL/L × tank_volume_L, 10 mL)` per attempt. With no base pump an overshoot cannot be undone, so
  each attempt aims short and the next attempt doses the rest.
  `K` (mL per L per pH unit) lumps acid strength, buffer capacity and water hardness into one number.
  Measured 2026-12-05 in the Mutter tank: about 0.9-1.0 (10 mL took 5.5 L from 6.74 to ~4.8).
- One K range for everything: 0.05–2.0 (`PH_K_MIN/MAX`): learning, the web UI slider, the YAML start
  value and the NVS check at boot (out of range → YAML `ph_k_factor`, alert `PH_K_OUT_OF_RANGE`).
- K is kept **per preset** (each tank buffers differently): NVS `PhK0` Anzucht, `PhK1` Mutter, `PhK` Haupt
  (the key from before presets); a preset without a stored K starts at the YAML `ph_k_factor`.
  The slider shows the active preset's K and saves every change to NVS (until
  2026-12-05 it only changed RAM, so a reboot brought the old NVS value back).
- `K` calibrates itself at the end of every cycle that dosed: `K_obs = mL / (ΔpH × L)`, clamped, then an
  EMA, clamped again. α = 0.20 when the cycle ends in range or after 5 attempts; α = 0.50 when pH ended
  **below** the target (overshoot, also alert `PH_OVERDOSE`). No update when ΔpH ≤ 0.05 or when water
  was added during the cycle.
- Acid leak: pH should not fall in a tank nobody touches. If it falls steadily (≥ 0.015 pH/h, ≥ 0.08 pH
  over 4-6 h, no pump or valve ran), the `ACID_LEAK` warning asks to check the acid hose. Thresholds were
  replayed on the production pH of 14.11.-05.12.2026 (two multi-day falls of 0.5-0.9 pH without dosing
  were caught; 0.01 pH/h also fired on short dips around pH 7). Details: `FSMINFO.md` alerts.
- After a dose the acid first passes the probe as a plume (acid hose and probe on the same side of
  the tank), then the pH rises in two phases (`ph_settle.h`):
  `pH(t) = end − a·e^(−t/τ1) − b·e^(−t/τ2)`, τ1 ≈ 2 min (acid spreading), τ2 ≈ 15–21 min (most likely
  CO2 leaving the water; Mutter with its air pump running all the time). 05.12.2026, 5.5 L:
  2.22 mL: 6.60 → 5.65 (plume) → 6.39, fit rms 0.004; 6.1 mL: 7.09 → 4.29 → 6.78, rms 0.017;
  10 mL down to pH 4.8: hardly any slow phase (no buffer left).
  The fixed 2.5 min read 5.72 (false PH_OVERDOSE, K 0.90 → 0.68); a "settled" rule (≤ 0.015 pH/min)
  stopped at 6.19, 0.2 too low.
- So PH_MEASURING predicts `end` with the preset's learned τ1/τ2 (three linear unknowns) and trusts it
  once it holds still for a minute; replayed on the three doses: 9.4 min → 6.42 (end 6.39), 18 min →
  6.58 (end 6.78, errs low = safe), 17 min → 4.79. A free four-parameter fit needs 25–30 min of data.
- Acid pump: run time = mL / flow + dead time, and the mL counted for K come from the measured run time.
  The flow (2.35 mL/s from 10 s at 100 %) does not tell what a 0.2-1 s pulse delivers: the motor start
  costs a fixed part. The pulse calibration (10 x 0.3 s and 10 x 1 s into a measuring cylinder, web UI
  group Actuators) gives flow and dead time: flow = (V2 − V1) / (t2 − t1), dead = t1 − V1 / flow per pulse.
  Until 05.12.2026 the pump ran 200 ms longer than the dose (0.5 mL → 0.97 mL), K was learned with the
  planned mL, so about 20-30 % too low. A lower PWM for small doses would need its own cylinder calibration
  (the pH response cannot tell flow from buffering); only if the pulse calibration shows short pulses are
  unreliable.
- K and τ1/τ2 are learned only from the full curve: the settle watch records 60 min after the last dose
  and fits τ1/τ2 on a grid (FSMINFO.md "pH settle watch").
- After dosing the tank is left to mix, then pH is measured again, for at most 5 attempts.
  Measuring waits longer after a refill (10 min) or an EC feeding (5 min) than normally (30 s).

## EC feeding

- The calendar gives, per day, an EC target and tolerance plus the A/B/C doses in mL/L. The calendar
  doses fix the **ratio** between the three pumps and the **upper limit** of one dosing step. They are
  not a daily amount.
- Feeding is triggered by EC, not by time: dose when EC < target − tolerance. No dosing when
  EC > target + 1.5 × tolerance, because high EC after evaporation is fixed by water, not nutrients.
- The intended step size is proportional to the EC gap through a self-learning factor `EC_K_feed`
  (EMA α = 0.20, NVS key `EcKv3`). See "The EC K-factor" below.
- At least 12 h between automatic EC feedings (`EC_MIN_INTERVAL_S`), at most 3 attempts per cycle.
- Order after a refill: fill → EC check and feeding → mix → pH correction → IDLE. pH comes last
  because nutrients shift pH.

## Operation and failures

- Normal operation is autonomous; when a sensor is implausible the system stops what depends on it
  and alerts instead of guessing. Manual actions in the web UI always win.
- Sensor failure handling has three steps: stop the dependent automation, retry every 60 s
  (3 retries), then mark the sensor failed and alert.
- Water temperature only alerts (there is no cooler): warning below 15 °C and above 28 °C,
  critical above 32 °C.
- Alerts go through `alert_service` (level per type: INFO / WARNING / CRITICAL). A condition is raised
  once and resolved once; both are events in the log and on MQTT `plantos/alerts` (Telegram via kelso).
  A type that returns within 10 min of its resolve stays silent; one-off notices at most once per 30 min.
- Calibration reminders: pH every 14 days, EC every 30 days.
- Night mode (22:00–09:00 by default, adjustable in the UI) blocks automatic pH correction.

## Where the code differs from the specs

| Topic | Spec (archive) | Code today |
|---|---|---|
| Tank volume | 70 L everywhere | 47.5 L total, 27.4 L between LOW and HIGH (`plantos_hal:`). pH dosing and EC dosing use the 27.4 L delta; feeding during a reservoir change uses the total. |
| Start value of pH `K` | 0.07 | 0.25 (`ph_k_factor` in `plantOS.yaml`, used when NVS has no valid K), adjustable with the K-factor slider |
| Max acid dose per injection | 5 mL | 0.5 mL/L of tank volume, at most 10 mL (`PH_MAX_DOSE_ML_PER_L`, `PH_MAX_DOSE_ML`); 60 % of the computed dose per attempt |
| AcidPump limit in the safety gate | 40 s max duration, 900 s minimum interval | 30 s max duration. A minimum interval does not exist in the safety gate. |
| pH mixing time | 10 min for 70 L | Linear in volume, 30 s to 600 s; about 4 min at 27.4 L (`calculatePhMixingDuration()`) |
| Minimum interval between EC feedings | 4 h | 12 h |
| Sensor retries | 3, or 5 in vacation mode | 3 |
| Vacation mode (reduced doses, repeated alerts, daily report) | specified | not implemented |
| Telegram alert backend, acknowledge by reply | specified | not implemented (log backend only) |
| Manual confirmation of grow-phase changes | specified | not implemented; the calendar advances by day |
| pH calibration | 2-point | 3-point (4.00 / 7.00 / 10.01) |

## The EC K-factor `EC_K_feed` (fixed 2026-11-28)

- Definition: **dose per EC rise**, mL/L per µS/cm. Dose of one step = `(target − EC) × K`, split
  A:B:C by the calendar ratio and capped per pump at the calendar dose (`dosing_math::calcEcDoses`).
- Learning after each measurement: `K_observed = cycle mL/L ÷ EC rise since cycle start`, clamped,
  then EMA α = 0.20 (`dosing_math::ecKUpdate`). The cycle mL/L is counted once, after the pumps ran.
- Start value 0.0025 (2.5 mL/L per mS/cm, about what the Haupt calendar implies), clamp
  0.0005–0.01 (0.5–10 mL/L per mS/cm). NVS key `EcKv3`; older `EcKv2` values are ignored.
- Before the fix the dose was `delta_ec / K` (always capped, so every step dosed the full calendar
  amount) and the cycle mL/L was counted twice. The spec's 0.15 is the reciprocal unit (mS/cm per mL/L).
