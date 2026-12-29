// Camera node: the pure part of the calibration page, on synthetic pictures.
// Real code under test: camera_node/components/sensor_vision/calibration.*
#include "minitest.h"
#include "calibration.h"
#include <string>
#include <vector>

using namespace sensor_vision;

namespace {

struct Pic {
  std::vector<uint8_t> px = std::vector<uint8_t>(IMG_SIZE, 15);
  std::vector<uint8_t> mask = std::vector<uint8_t>(IMG_SIZE);
  std::vector<uint32_t> stack = std::vector<uint32_t>(IMG_SIZE);
  Workspace ws{mask.data(), stack.data()};
  void rect(int x, int y, int w, int h, uint8_t v) {
    for (int j = y; j < y + h; j++)
      for (int i = x; i < x + w; i++) px[j * IMG_W + i] = v;
  }
  std::vector<uint8_t> thumb() const {
    std::vector<uint8_t> t(THUMB_SIZE);
    makeThumb(px.data(), t.data());
    return t;
  }
};

const CamSettings FIXED{0, 0, 500, 4, 1, 1, 1};

// Black tank with three equal white sensors, bright room left and right, a lamp and a white cable
Pic tank() {
  Pic p;
  p.rect(0, 0, 70, IMG_H, 120);
  p.rect(250, 0, 70, IMG_H, 90);
  p.rect(20, 60, 30, 50, 210);
  p.rect(150, 40, 20, 16, 220);
  p.rect(148, 110, 20, 16, 215);
  p.rect(151, 180, 20, 16, 225);
  p.rect(200, 0, 3, IMG_H, 180);    // cable
  p.rect(215, 90, 9, 8, 255);       // glint
  p.rect(280, 4, 24, 16, 240);      // lamp
  return p;
}

Boxes boxes() {
  Boxes b{};
  b.sensor_mask = 7;
  b.sensors[0] = {140, 32, 40, 32};
  b.sensors[1] = {138, 102, 40, 32};
  b.sensors[2] = {141, 172, 40, 32};
  b.has_light = true;
  b.light = {282, 6, 20, 12};
  return b;
}
const LightSamples LIGHT{240, 20};

std::string build(Pic &p, const Boxes &b, const LightSamples &l = LIGHT, const CamSettings &c = FIXED, Profile *out = nullptr) {
  Profile tmp;
  const char *e = buildProfile(p.px.data(), b, l, c, 1700000000, p.ws, out ? out : &tmp);
  return e ? e : "ok";
}

bool contains(const Roi &r, int x, int y, int w, int h) {
  return r.x < x && r.y < y && r.x + r.w > x + w && r.y + r.h > y + h;
}

}  // namespace

TEST(camera, find_three_sensors_among_distractors) {
  Pic p = tank();
  Candidate c[MAX_CANDIDATES];
  const size_t n = findSensors(p.px.data(), 3, p.ws, c);
  CHECK(n >= 3);
  int found[3] = {-1, -1, -1};
  for (size_t i = 0; i < n; i++)
    if (c[i].sensor >= 0) found[c[i].sensor] = i;
  REQUIRE(found[0] >= 0 && found[1] >= 0 && found[2] >= 0);
  CHECK(contains(c[found[0]].roi, 150, 40, 20, 16));
  CHECK(contains(c[found[1]].roi, 148, 110, 20, 16));
  CHECK(contains(c[found[2]].roi, 151, 180, 20, 16));
  // The proposal can be saved as it is
  Boxes b = boxes();
  for (int i = 0; i < 3; i++) b.sensors[i] = c[found[i]].roi;
  CHECK_EQ(build(p, b), std::string("ok"));
}

TEST(camera, find_sensors_with_too_few_or_none) {
  Pic black;
  Candidate c[MAX_CANDIDATES];
  CHECK_EQ(findSensors(black.px.data(), 3, black.ws, c), (size_t) 0);
  Pic two;
  two.rect(100, 40, 20, 16, 220);
  two.rect(100, 140, 20, 16, 220);
  CHECK_EQ(findSensors(two.px.data(), 3, two.ws, c), (size_t) 2);
  CHECK_EQ((int) c[0].sensor, -1);  // no guessing which one is missing
  CHECK_EQ((int) c[1].sensor, -1);
}

TEST(camera, find_sensors_never_returns_more_than_the_limit) {
  Pic p;
  for (int y = 0; y < 6; y++)
    for (int x = 0; x < 8; x++) p.rect(8 + x * 39, 8 + y * 38, 14, 14, 200);
  Candidate c[MAX_CANDIDATES];
  CHECK_EQ(findSensors(p.px.data(), 3, p.ws, c), MAX_CANDIDATES);
  for (auto &k : c) CHECK(roiValid(k.roi));
}

TEST(camera, light_limits) {
  float on = 0, off = 0;
  CHECK(lightLimits({200, 100}, &on, &off));
  CHECK_NEAR(on, 160, 1e-3);
  CHECK_NEAR(off, 140, 1e-3);
  CHECK(lightLimits({200, -1}, &on, &off));
  CHECK(on > off && on < 200);
  CHECK(!lightLimits({-1, 10}, &on, &off));
  CHECK(!lightLimits({100, 90}, &on, &off));
  CHECK(!lightLimits({10, 100}, &on, &off));
  CHECK(!lightLimits({30, -1}, &on, &off));
}

TEST(camera, built_profile_passes_its_own_check) {
  Pic p = tank();
  Profile prof;
  REQUIRE(build(p, boxes(), LIGHT, FIXED, &prof) == "ok");
  CHECK(prof.calib == Calib::CALIBRATED);
  CHECK(profileValid(prof));
  CHECK_EQ(prof.calibrated_at, 1700000000u);
  const auto t = p.thumb();
  CheckResult r = tryProfile(prof, 2, p.px.data(), t.data(), t.data(), p.ws);
  CHECK(allGood(prof, r));
  CHECK(r.light_on);
  CHECK(prof.calib == Calib::CALIBRATED);  // trying changes nothing

  Pic gone = tank();
  gone.rect(150, 40, 20, 16, 15);
  const auto t2 = gone.thumb();
  r = tryProfile(prof, 2, gone.px.data(), t2.data(), t.data(), gone.ws);
  CHECK(!allGood(prof, r));
  CHECK(r.sensors[0] == SensorState::MISSING);
}

TEST(camera, uncalibrated_profile_never_passes) {
  Pic p = tank();
  const auto t = p.thumb();
  const Profile e = emptyProfile(2);
  CHECK(!allGood(e, tryProfile(e, 2, p.px.data(), t.data(), t.data(), p.ws)));
}

TEST(camera, activation_passes_for_a_moved_flag_when_the_picture_fits) {
  Pic p = tank();
  Profile prof;
  REQUIRE(build(p, boxes(), LIGHT, FIXED, &prof) == "ok");
  prof.moved = 1;
  const auto t = p.thumb();
  CHECK(allGood(prof, tryProfile(prof, 2, p.px.data(), t.data(), t.data(), p.ws)));
}

TEST(camera, build_refusals) {
  Pic p = tank();
  CamSettings c = FIXED;
  c.auto_exposure = 1;
  CHECK_EQ(build(p, boxes(), LIGHT, c), std::string("auto_exposure"));
  c = FIXED;
  c.gain = 200;
  CHECK_EQ(build(p, boxes(), LIGHT, c), std::string("settings"));
  Boxes b = boxes();
  b.sensors[1] = {100, 100, 20, 20};
  CHECK_EQ(build(p, b), std::string("box_low"));
  b = boxes();
  std::swap(b.sensors[0], b.sensors[2]);
  CHECK_EQ(build(p, b), std::string("order"));
  CHECK_EQ(build(p, boxes(), LightSamples{}), std::string("light_not_measured"));
  CHECK_EQ(build(p, boxes(), LightSamples{100, 95}), std::string("light_contrast"));
  b = boxes();
  b.light = {310, 0, 20, 20};
  CHECK_EQ(build(p, b), std::string("light_box"));
  Pic dark;
  for (auto &v : dark.px) v = 2;
  CHECK_EQ(build(dark, boxes()), std::string("picture"));
  // Only the sensors on a plain wall: a moved camera could not be noticed
  Pic plain;
  plain.rect(150, 40, 20, 16, 220);
  b = boxes();
  b.sensor_mask = 1;
  b.has_light = false;
  CHECK_EQ(build(plain, b), std::string("scene"));
}

TEST(camera, build_with_a_subset_of_sensors) {
  Pic p = tank();
  Boxes b = boxes();
  b.sensor_mask = 0;
  b.has_light = false;
  Profile prof;
  CHECK_EQ(build(p, b, LightSamples{}, FIXED, &prof), std::string("ok"));
  CHECK_EQ(prof.sensor_mask, 0);
  CHECK(profileValid(prof));
}
