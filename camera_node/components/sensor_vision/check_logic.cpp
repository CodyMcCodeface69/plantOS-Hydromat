#include "check_logic.h"
#include <cmath>
#include <cstdio>
#include <cstring>

namespace sensor_vision {

static const char *const PROFILE_NAMES[PROFILE_COUNT] = {"anzucht", "mutter", "haupt"};

const char *profileName(uint8_t index) { return index < PROFILE_COUNT ? PROFILE_NAMES[index] : "?"; }

uint8_t profileIndex(const char *name) {
  if (name == nullptr) return PROFILE_COUNT;
  for (uint8_t i = 0; i < PROFILE_COUNT; i++)
    if (strcmp(name, PROFILE_NAMES[i]) == 0) return i;
  return PROFILE_COUNT;
}

const char *errorName(Error e) {
  switch (e) {
    case Error::NONE: return "";
    case Error::PROFILE_SWITCHING: return "profile_switching";
    case Error::PROFILE_MISMATCH: return "profile_mismatch";
    case Error::NOT_CONFIRMED: return "not_confirmed";
    case Error::CAMERA_ERROR: return "camera_error";
    case Error::IMG_BAD: return "img_bad";
    case Error::SCENE_MISMATCH: return "scene_mismatch";
  }
  return "camera_error";
}

Profile emptyProfile(uint8_t index) {
  Profile p{};
  // Anzucht has no water functions, so no level sensors to look at
  p.sensor_mask = index == 0 ? 0 : 0x07;
  p.cam = DEFAULT_CAM;
  return p;
}

bool camValid(const CamSettings &c) {
  return c.auto_exposure <= 1 && c.auto_gain <= 1 && c.exposure <= EXPOSURE_MAX && c.gain <= GAIN_MAX && c.wb_mode <= 4 &&
         c.vflip <= 1 && c.hmirror <= 1;
}

bool profileValid(const Profile &p) {
  if (p.calib > Calib::CONFIRMED || p.sensor_mask > 0x07 || !camValid(p.cam)) return false;
  if (p.calib == Calib::NONE) return true;
  // Written so that NaN fails
  if (!(p.sharp > 0)) return false;
  for (uint8_t i = 0; i < SENSOR_COUNT; i++) {
    if (!(p.sensor_mask & (1u << i))) continue;
    const SensorRef &s = p.sensors[i];
    if (!roiValid(s.roi) || !(s.fill > 0 && s.fill <= 1)) return false;
    if (!(s.cx >= s.roi.x && s.cx <= s.roi.x + s.roi.w)) return false;
    if (!(s.cy >= s.roi.y && s.cy <= s.roi.y + s.roi.h)) return false;
  }
  if (p.has_light && (!roiValid(p.light) || !(p.light_on > p.light_off))) return false;
  return true;
}

bool calibrateSensor(const uint8_t *img, const Roi &roi, Workspace &ws, SensorRef &out) {
  if (!roiValid(roi)) return false;
  const uint8_t threshold = otsuThreshold(img, roi);
  const RoiMetrics m = measureRoi(img, roi, threshold, ws);
  // Too small = a glint; too large = no dark tank around it, a slip would go unnoticed
  if (m.fill < 0.1f || m.fill > 0.8f) return false;
  // Bright and dark part must really differ, not just by noise
  uint32_t bright = 0, nb = 0, dark = 0, nd = 0;
  for (int y = roi.y; y < roi.y + roi.h; y++)
    for (int x = roi.x; x < roi.x + roi.w; x++) {
      const uint8_t v = img[y * IMG_W + x];
      if (v >= threshold) {
        bright += v;
        nb++;
      } else {
        dark += v;
        nd++;
      }
    }
  if (nb == 0 || nd == 0 || (float) bright / nb - (float) dark / nd < 40.0f) return false;
  out = SensorRef{roi, threshold, m.fill, m.cx, m.cy};
  return true;
}

SensorState judgeSensor(const SensorRef &ref, const RoiMetrics &m) {
  const float ratio = m.fill / ref.fill;
  if (!(ratio >= FILL_MIN_RATIO)) return SensorState::MISSING;
  if (ratio > FILL_MAX_RATIO) return SensorState::UNCLEAR;
  if (std::fabs(m.cy - ref.cy) > SHIFT_MAX * ref.roi.h || std::fabs(m.cx - ref.cx) > SHIFT_MAX * ref.roi.w)
    return SensorState::SLIPPED;
  return SensorState::OK;
}

CheckResult runCheck(Profile &profile, const CheckInput &in, RuntimeState &rt, Workspace &ws) {
  CheckResult r;
  r.profile = in.active;
  r.expect = in.expect;
  r.calib = profile.calib;

  bool sharp_ok = true;
  if (in.img != nullptr) {
    r.have_img = true;
    r.luma = meanLuma(in.img, Roi{0, 0, IMG_W, IMG_H});
    if (profile.calib != Calib::NONE) sharp_ok = sharpness(in.img) >= SHARP_MIN_RATIO * profile.sharp;
    r.img_ok = r.luma >= LUMA_DARK && r.luma <= LUMA_BLOWN && sharp_ok;
  }

  // Order matters: the first reason that makes the rest meaningless wins
  if (in.switching) {
    r.error = Error::PROFILE_SWITCHING;
  } else if (in.active != in.expect) {
    r.error = Error::PROFILE_MISMATCH;
  } else if (profile.calib != Calib::CONFIRMED) {
    r.error = profile.moved ? Error::SCENE_MISMATCH : Error::NOT_CONFIRMED;
  } else if (in.img == nullptr) {
    r.error = Error::CAMERA_ERROR;
  } else if (!r.img_ok) {
    r.error = Error::IMG_BAD;  // before the scene: darkness is not a moved camera
  }
  if (r.error != Error::NONE) return r;

  Roi ignore[SENSOR_COUNT + 1];
  size_t n = 0;
  for (uint8_t i = 0; i < SENSOR_COUNT; i++)
    if (profile.sensor_mask & (1u << i)) ignore[n++] = profile.sensors[i].roi;
  if (profile.has_light) ignore[n++] = profile.light;
  r.scene = sceneMatch(in.thumb, in.ref_thumb, ignore, n);
  if (!(r.scene >= SCENE_MIN)) {
    r.error = Error::SCENE_MISMATCH;
    if (++rt.scene_fails >= SCENE_FAILS_MAX) {
      rt.scene_fails = 0;
      profile.calib = r.calib = Calib::CALIBRATED;
      profile.moved = 1;
      r.profile_changed = true;
    }
    return r;
  }
  rt.scene_fails = 0;

  SensorState states[SENSOR_COUNT] = {SensorState::NONE, SensorState::NONE, SensorState::NONE};
  for (uint8_t i = 0; i < SENSOR_COUNT; i++) {
    if (!(profile.sensor_mask & (1u << i))) continue;
    const SensorRef &ref = profile.sensors[i];
    states[i] = judgeSensor(ref, measureRoi(in.img, ref.roi, ref.threshold, ws));
    if (states[i] == SensorState::UNCLEAR) {
      r.error = Error::IMG_BAD;
      r.img_ok = false;
      return r;
    }
  }
  memcpy(r.sensors, states, sizeof(states));

  if (profile.has_light) {
    const float v = meanLuma(in.img, profile.light);
    if (v >= profile.light_on) {
      rt.light_known = true;
      rt.light_on = true;
    } else if (v <= profile.light_off) {
      rt.light_known = true;
      rt.light_on = false;
    }  // between the limits: keep the last state
    r.light_known = rt.light_known;
    r.light_on = rt.light_on;
  }
  return r;
}

size_t formatCheck(const CheckResult &r, uint32_t unix_time, uint32_t age_ms, char *buf, size_t size) {
  static const char *const CALIB[] = {"none", "calibrated", "confirmed"};
  static const char *const STATES[] = {"none", "ok", "missing", "slipped", "unclear"};
  auto boolean = [](bool known, bool v) { return !known ? "null" : v ? "true" : "false"; };
  auto sensor = [&](uint8_t i) { return boolean(r.sensors[i] != SensorState::NONE, r.sensors[i] == SensorState::OK); };
  auto state = [&](uint8_t i) { return STATES[(int) r.sensors[i]]; };
  char error[32] = "null", scene[12] = "null", luma[12] = "null", age[12] = "null";
  if (r.error != Error::NONE) snprintf(error, sizeof(error), "\"%s\"", errorName(r.error));
  if (r.scene >= 0) snprintf(scene, sizeof(scene), "%.2f", r.scene);
  if (r.have_img) {
    snprintf(luma, sizeof(luma), "%d", (int) lroundf(r.luma));
    snprintf(age, sizeof(age), "%u", (unsigned) age_ms);
  }
  const int n = snprintf(
      buf, size,
      "{\"proto\":%d,\"ts\":%u,\"age_ms\":%s,\"profile\":\"%s\",\"expect\":\"%s\",\"error\":%s,\"calib\":\"%s\","
      "\"scene_match\":%s,\"high\":%s,\"low\":%s,\"empty\":%s,"
      "\"states\":{\"high\":\"%s\",\"low\":\"%s\",\"empty\":\"%s\"},"
      "\"img_ok\":%s,\"light_on\":%s,\"luma\":%s}",
      PROTO, (unsigned) unix_time, age, profileName(r.profile), profileName(r.expect), error, CALIB[(int) r.calib],
      scene, sensor(0), sensor(1), sensor(2), state(0), state(1), state(2), r.img_ok ? "true" : "false",
      boolean(r.light_known, r.light_on), luma);
  return n > 0 && (size_t) n < size ? n : 0;
}

}  // namespace sensor_vision
