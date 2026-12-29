# Camera protocol (C6 ↔ camera node)

Contract between the PlantOS controller (C6, client) and the camera node (ESP32-S3, server). Safety relevant:
the answer can block water fills. Change both sides, this file, `PROTO` (camera) and `CAMERA_PROTO` (C6) in **one** commit.
Code: camera `camera_node/components/sensor_vision/check_logic.*`, C6 `components/plantos_controller/camera_check.*`
(tests: `test_camera_vision.cpp`, `test_camera_check.cpp`; the latter feeds the camera's formatter into the C6 parser).
Background: `plan-water-level-plausibility.md`, phase 4. What the C6 does with an answer: `FSMINFO.md` "Camera Check".
The C6 only raises alerts and latches the water level fault; no fill waits for a release from the camera yet.

## `GET http://192.168.0.133/check?expect=<preset>`

`expect` is the active preset of the C6: `anzucht`, `mutter` or `haupt`. The camera takes a **new** picture for every
request (never an older one) and answers with HTTP 200. Use a timeout of at least 10 s on the client.
A missing or unknown `expect` gives HTTP 400 with `{"proto":1,"error":"bad_request"}`.

```json
{"proto":1,"ts":1798560000,"age_ms":120,"profile":"haupt","expect":"haupt","error":null,"calib":"confirmed",
 "scene_match":0.91,"high":true,"low":true,"empty":true,
 "states":{"high":"ok","low":"ok","empty":"ok"},"img_ok":true,"light_on":true,"luma":142}
```

| Field | Meaning |
|---|---|
| `proto` | Version of this contract (now 1). Any other value than the known one: no release, alarm |
| `ts` | Unix time of the camera, 0 while its clock is not set. Information only; freshness comes from the request itself |
| `age_ms` | Age of the picture when the answer was built, `null` without a picture |
| `profile` / `expect` | Active profile of the camera / echo of the request. The C6 never switches the camera |
| `error` | `null`, or the reason why there is no statement (below) |
| `calib` | `none` / `calibrated` / `confirmed` |
| `scene_match` | 0..1, similarity to the reference picture without the sensor and light boxes |
| `high` `low` `empty` | `true` = in place, `false` = missing or slipped, `null` = no statement or no such sensor in the profile |
| `states` | Detail per sensor: `none` / `ok` / `missing` / `slipped` |
| `img_ok` | Not too dark, not blown out, not blurred |
| `light_on` | Lamp box above its limit, with hysteresis; `null` = unknown |
| `luma` | Mean brightness 0..255 |

**Rule for the client:** a release needs `proto` known, `error` null and `true` for every sensor it relies on. A
timeout, a parse error, a missing field and `null` all mean "no statement", so no release. Only `false` together with
`error: null` means that a sensor really is gone.

### Errors, highest priority first

| `error` | Condition | Client |
|---|---|---|
| `profile_switching` | A profile change is running on the camera | no release, no alarm |
| `profile_mismatch` | `profile` ≠ `expect` | no release, alarm `CAMERA_PROFILE_MISMATCH` |
| `scene_mismatch` | The camera was found moved, and the profile has not been activated again since | no release, alarm `CAMERA_MOVED` |
| `not_confirmed` | The profile is not calibrated and confirmed | no release |
| `camera_error` | No picture from the sensor | no release |
| `img_bad` | Too dark, blown out, blurred, or glare on a sensor box | no release; darkness while the lamp is off is normal |
| `scene_mismatch` | The picture does not fit the reference. After 5 checks in a row the profile falls back to `calibrated` | no release, alarm `CAMERA_MOVED` |

Differences to the first sketch in the plan: `confidence` was dropped (nothing would act on it, `states` says more),
`age_ms`, `states`, `camera_error` and `bad_request` are new.

## Other read-only URLs

| URL | Content |
|---|---|
| `/status` | Active profile, state of all profiles, uptime, counters. Takes no picture |
| `/` | Calibration page |
| `/measure?roi=x,y,w,h[&thr=0..255]` | Measures one box (pixels of the 320×240 analysis picture). For tests and the calibration page. Without `thr` the threshold is chosen automatically |
| `:8080` / `:8081` | MJPEG stream (one viewer) / single JPEG |

## Calibration page and its API

`camera_node/ui/calibrate.html`, served at `/`. It is no part of the C6 contract and may change at any time.
`GET /api/state`; `POST /api/<action>?args` with the header `X-PlantOS: 1` (a foreign web page cannot send it), code in
`calibration_api.cpp`. Answers are `{"ok":true,...}` or `{"ok":false,"error":"<word>"}`.

| Action | Effect |
|---|---|
| `begin?profile=` | Opens a session for a profile and loads its picture settings. Until its end `/check` answers `profile_switching`. A session ends after 15 min without input and with a reboot; the old profile then stays active |
| `settings?exposure= gain= wb= auto_exposure= auto_gain= vflip= hmirror=` | Changes the picture, drops the light samples |
| `find?count=` | Looks for white rectangles on dark ground, proposes HIGH / LOW / EMPTY from top to bottom |
| `light?lamp=on\|off&roi=` | Measures the light box |
| `save?high= low= empty= light=` | Takes the reference picture and stores the profile as `calibrated`. Refuses automatic exposure, boxes without a clear sensor, a wrong order and pictures with too little to recognise the scene |
| `try` | One check of the profile being edited, changes nothing |
| `activate` | 5 good pictures in a row (scene and every sensor) make the profile `confirmed` and active. Also the way to switch to a profile that was calibrated earlier. Otherwise nothing changes |
| `cancel` | Ends the session |
