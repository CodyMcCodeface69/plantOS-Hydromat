// Camera node: image math and the /check verdict on synthetic pictures (white sensors on a black tank).
// Real code under test: camera_node/components/sensor_vision/vision_math.* and check_logic.*
#include "minitest.h"
#include "check_logic.h"
#include <cstring>
#include <limits>
#include <string>
#include <vector>

using namespace sensor_vision;

namespace {

struct Picture {
  std::vector<uint8_t> px = std::vector<uint8_t>(IMG_SIZE, 15);
  void rect(int x, int y, int w, int h, uint8_t v) {
    for (int j = y; j < y + h; j++)
      for (int i = x; i < x + w; i++) px[j * IMG_W + i] = v;
  }
};

const Roi HIGH_ROI{140, 30, 40, 40}, LOW_ROI{140, 100, 40, 40}, EMPTY_ROI{140, 170, 40, 40}, LIGHT_ROI{280, 0, 30, 20};

// Tank in the middle, room with some structure left and right, lamp at the top right
Picture scene(bool lamp = true) {
  Picture p;
  p.rect(0, 0, 80, IMG_H, 120);
  p.rect(20, 60, 30, 50, 200);
  p.rect(240, 40, 80, 200, 90);
  p.rect(260, 150, 40, 40, 30);
  p.rect(280, 0, 30, 20, lamp ? 240 : 25);
  p.rect(100, 0, 6, IMG_H, 60);
  return p;
}
void sensor(Picture &p, const Roi &r, int dx = 0, int dy = 0) { p.rect(r.x + 10 + dx, r.y + 12 + dy, 20, 16, 220); }

struct Camera {
  std::vector<uint8_t> mask = std::vector<uint8_t>(IMG_SIZE);
  std::vector<uint32_t> stack = std::vector<uint32_t>(IMG_SIZE);
  std::vector<uint8_t> ref = std::vector<uint8_t>(THUMB_SIZE), thumb = std::vector<uint8_t>(THUMB_SIZE);
  Workspace ws{mask.data(), stack.data()};
  Profile profile = emptyProfile(HAUPT);
  RuntimeState rt;
  bool calibrated = false;

  Camera() {
    Picture p = good();
    calibrated = calibrateSensor(p.px.data(), HIGH_ROI, ws, profile.sensors[0]) &&
                 calibrateSensor(p.px.data(), LOW_ROI, ws, profile.sensors[1]) &&
                 calibrateSensor(p.px.data(), EMPTY_ROI, ws, profile.sensors[2]);
    profile.has_light = 1;
    profile.light = LIGHT_ROI;
    profile.light_on = 150;
    profile.light_off = 100;
    profile.sharp = sharpness(p.px.data());
    profile.calib = Calib::CONFIRMED;
    makeThumb(p.px.data(), ref.data());
  }
  static Picture good() {
    Picture p = scene();
    sensor(p, HIGH_ROI);
    sensor(p, LOW_ROI);
    sensor(p, EMPTY_ROI);
    return p;
  }
  CheckResult check(const Picture &p, uint8_t expect = HAUPT, bool switching = false) {
    makeThumb(p.px.data(), thumb.data());
    return runCheck(profile, {HAUPT, expect, switching, p.px.data(), thumb.data(), ref.data()}, rt, ws);
  }
};

bool noStatement(const CheckResult &r) {
  return r.sensors[0] == SensorState::NONE && r.sensors[1] == SensorState::NONE && r.sensors[2] == SensorState::NONE &&
         !r.light_known;
}

}  // namespace

TEST(camera, roi_validation) {
  CHECK(roiValid({0, 0, IMG_W, IMG_H}));
  CHECK(!roiValid({-1, 0, 10, 10}));
  CHECK(!roiValid({0, 0, 3, 10}));
  CHECK(!roiValid({IMG_W - 9, 0, 10, 10}));
  CHECK(!roiValid({0, IMG_H - 9, 10, 10}));
}

TEST(camera, measure_takes_largest_blob_only) {
  Camera c;
  Picture p;
  p.rect(110, 110, 20, 10, 200);
  p.rect(135, 102, 3, 3, 255);  // glint
  const RoiMetrics m = measureRoi(p.px.data(), {100, 100, 40, 40}, 100, c.ws);
  CHECK_NEAR(m.fill, 200.0 / 1600, 1e-5);
  CHECK_NEAR(m.cx, 119.5, 1e-3);
  CHECK_NEAR(m.cy, 114.5, 1e-3);
  CHECK_EQ(m.bw, 20);
  CHECK_EQ(m.bh, 10);
}

TEST(camera, measure_whole_picture_bright_and_dark) {
  Camera c;
  Picture p;
  CHECK_NEAR(measureRoi(p.px.data(), {0, 0, IMG_W, IMG_H}, 0, c.ws).fill, 1.0, 1e-6);
  const RoiMetrics m = measureRoi(p.px.data(), {0, 0, IMG_W, IMG_H}, 16, c.ws);
  CHECK_NEAR(m.fill, 0.0, 1e-6);
  CHECK_NEAR(m.mean, 15.0, 1e-4);
}

TEST(camera, otsu_between_dark_and_bright) {
  Picture p;
  p.rect(10, 10, 10, 10, 215);
  CHECK_NEAR(otsuThreshold(p.px.data(), {5, 5, 20, 20}), 115, 2);
  CHECK_EQ(otsuThreshold(p.px.data(), {100, 100, 20, 20}), 128);
}

TEST(camera, calibration_refuses_unusable_boxes) {
  Camera c;
  CHECK(c.calibrated);
  SensorRef s;
  Picture p = scene();
  CHECK(!calibrateSensor(p.px.data(), HIGH_ROI, c.ws, s));             // empty tank wall
  CHECK(!calibrateSensor(p.px.data(), {300, 230, 40, 40}, c.ws, s));   // outside
  p.rect(140, 30, 40, 38, 220);
  CHECK(!calibrateSensor(p.px.data(), HIGH_ROI, c.ws, s));             // fills the box
  Picture faint = scene();
  faint.rect(150, 42, 20, 16, 35);
  CHECK(!calibrateSensor(faint.px.data(), HIGH_ROI, c.ws, s));         // hardly any contrast
}

TEST(camera, scene_match_ignores_brightness_and_masked_boxes) {
  std::vector<uint8_t> a(THUMB_SIZE), b(THUMB_SIZE);
  Picture p = scene();
  makeThumb(p.px.data(), a.data());
  for (auto &v : p.px) v = v / 2 + 10;
  makeThumb(p.px.data(), b.data());
  CHECK(sceneMatch(a.data(), b.data(), nullptr, 0) > 0.99f);
  Picture q = scene();
  sensor(q, HIGH_ROI);
  makeThumb(q.px.data(), b.data());
  CHECK_NEAR(sceneMatch(a.data(), b.data(), &HIGH_ROI, 1), 1.0, 1e-4);
  const Roi all{0, 0, IMG_W, IMG_H};
  CHECK_NEAR(sceneMatch(a.data(), b.data(), &all, 1), 0.0, 1e-6);
  std::vector<uint8_t> flat(THUMB_SIZE, 80);
  CHECK_NEAR(sceneMatch(a.data(), flat.data(), nullptr, 0), 0.0, 1e-6);
}

TEST(camera, check_all_sensors_in_place) {
  Camera c;
  const CheckResult r = c.check(Camera::good());
  CHECK(r.error == Error::NONE);
  for (auto s : r.sensors) CHECK(s == SensorState::OK);
  CHECK(r.img_ok);
  CHECK(r.scene > 0.99f);
  CHECK(r.light_known);
  CHECK(r.light_on);
}

TEST(camera, check_each_missing_sensor) {
  const Roi rois[3] = {HIGH_ROI, LOW_ROI, EMPTY_ROI};
  for (int gone = 0; gone < 3; gone++) {
    Camera c;
    Picture p = scene();
    for (int i = 0; i < 3; i++)
      if (i != gone) sensor(p, rois[i]);
    const CheckResult r = c.check(p);
    CHECK(r.error == Error::NONE);  // a fallen sensor is a statement, not a moved camera
    for (int i = 0; i < 3; i++) CHECK(r.sensors[i] == (i == gone ? SensorState::MISSING : SensorState::OK));
  }
}

TEST(camera, check_slipped_sensor) {
  Camera c;
  Picture p = scene();
  sensor(p, HIGH_ROI, 0, 9);
  sensor(p, LOW_ROI, 0, 2);  // small wobble is fine
  sensor(p, EMPTY_ROI);
  const CheckResult r = c.check(p);
  CHECK(r.sensors[0] == SensorState::SLIPPED);
  CHECK(r.sensors[1] == SensorState::OK);
}

TEST(camera, glare_gives_no_statement) {
  Camera c;
  Picture p = Camera::good();
  p.rect(140, 30, 40, 40, 250);
  const CheckResult r = c.check(p);
  CHECK(r.error == Error::IMG_BAD);
  CHECK(!r.img_ok);
  CHECK(noStatement(r));
}

TEST(camera, dark_or_blurred_is_img_bad_not_scene_mismatch) {
  Camera c;
  Picture dark;
  for (auto &v : dark.px) v = 3;
  for (int i = 0; i < 10; i++) {
    const CheckResult r = c.check(dark);
    CHECK(r.error == Error::IMG_BAD);
    CHECK(noStatement(r));
  }
  CHECK(c.profile.calib == Calib::CONFIRMED);
  Picture flat;
  for (auto &v : flat.px) v = 100;
  CHECK(c.check(flat).error == Error::IMG_BAD);
}

TEST(camera, moved_camera_loses_confirmation_after_five_checks) {
  Camera c;
  Picture other;
  for (int i = 0; i < 6; i++) other.rect(i * 50, 0, 25, IMG_H, 180);
  for (int i = 1; i <= SCENE_FAILS_MAX; i++) {
    const CheckResult r = c.check(other);
    CHECK(r.error == Error::SCENE_MISMATCH);
    CHECK(noStatement(r));
    CHECK_EQ(r.profile_changed, i == SCENE_FAILS_MAX);
  }
  CHECK(c.profile.calib == Calib::CALIBRATED);
  // Stays an error even if the picture fits again, until somebody confirms
  CHECK(c.check(Camera::good()).error == Error::SCENE_MISMATCH);
}

TEST(camera, one_good_check_resets_the_moved_counter) {
  Camera c;
  Picture other;
  for (int i = 0; i < 6; i++) other.rect(i * 50, 0, 25, IMG_H, 180);
  for (int round = 0; round < 3; round++) {
    for (int i = 0; i < SCENE_FAILS_MAX - 1; i++) c.check(other);
    CHECK(c.check(Camera::good()).error == Error::NONE);
  }
  CHECK(c.profile.calib == Calib::CONFIRMED);
}

TEST(camera, error_priority) {
  Camera c;
  CHECK(c.check(Camera::good(), 1, true).error == Error::PROFILE_SWITCHING);
  CHECK(c.check(Camera::good(), 1).error == Error::PROFILE_MISMATCH);
  CHECK(noStatement(c.check(Camera::good(), 1)));
  CheckResult r = runCheck(c.profile, {HAUPT, HAUPT, false, nullptr, nullptr, c.ref.data()}, c.rt, c.ws);
  CHECK(r.error == Error::CAMERA_ERROR);
  c.profile.calib = Calib::CALIBRATED;
  CHECK(c.check(Camera::good()).error == Error::NOT_CONFIRMED);
  c.profile = emptyProfile(HAUPT);
  r = c.check(Camera::good());
  CHECK(r.error == Error::NOT_CONFIRMED);
  CHECK(noStatement(r));
}

TEST(camera, light_hysteresis) {
  Camera c;
  Picture mid = Camera::good();
  mid.rect(280, 0, 30, 20, 125);
  CHECK(!c.check(mid).light_known);  // between the limits and nothing known yet
  CHECK(c.check(Camera::good()).light_on);
  CHECK(c.check(mid).light_on);
  Picture off = Camera::good();
  off.rect(280, 0, 30, 20, 25);
  CHECK(!c.check(off).light_on);
  const CheckResult r = c.check(mid);
  CHECK(r.light_known);
  CHECK(!r.light_on);
}

TEST(camera, profile_without_sensors_or_light) {
  Camera c;
  c.profile.sensor_mask = 0;
  c.profile.has_light = 0;
  const CheckResult r = c.check(scene());
  CHECK(r.error == Error::NONE);
  CHECK(noStatement(r));
}

TEST(camera, profile_validation) {
  Camera c;
  CHECK(profileValid(c.profile));
  for (uint8_t i = 0; i < PROFILE_COUNT; i++) CHECK(profileValid(emptyProfile(i)));
  Profile p = c.profile;
  p.calib = (Calib) 7;
  CHECK(!profileValid(p));
  p = c.profile;
  p.sensors[1].roi.x = 310;
  CHECK(!profileValid(p));
  p = c.profile;
  p.sensors[1].fill = std::numeric_limits<float>::quiet_NaN();
  CHECK(!profileValid(p));
  p = c.profile;
  p.light_off = 200;
  CHECK(!profileValid(p));
}

TEST(camera, names) {
  for (uint8_t i = 0; i < PROFILE_COUNT; i++) CHECK_EQ(profileIndex(profileName(i)), i);
  CHECK_EQ(profileIndex("Haupt"), PROFILE_COUNT);
  CHECK_EQ(profileIndex(""), PROFILE_COUNT);
  CHECK_EQ(profileIndex(nullptr), PROFILE_COUNT);
}

TEST(camera, json_answer) {
  Camera c;
  char buf[512];
  CHECK(formatCheck(c.check(Camera::good()), 1700000000, 120, buf, sizeof(buf)) > 0);
  std::string s = buf;
  CHECK(s.find("{\"proto\":1,\"ts\":1700000000,\"age_ms\":120,\"profile\":\"haupt\",\"expect\":\"haupt\",\"error\":null,"
               "\"calib\":\"confirmed\",\"scene_match\":1.00,\"high\":true,\"low\":true,\"empty\":true,") == 0);
  CHECK(s.find("\"img_ok\":true,\"light_on\":true,") != std::string::npos);
  formatCheck(c.check(Camera::good(), 1), 0, 0, buf, sizeof(buf));
  s = buf;
  CHECK(s.find("\"expect\":\"mutter\",\"error\":\"profile_mismatch\"") != std::string::npos);
  CHECK(s.find("\"high\":null,\"low\":null,\"empty\":null") != std::string::npos);
  CHECK(s.find("\"light_on\":null") != std::string::npos);
  CHECK_EQ(formatCheck(c.check(Camera::good()), 0, 0, buf, 100), (size_t) 0);
}
