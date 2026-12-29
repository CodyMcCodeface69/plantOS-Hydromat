// C6 side of the camera check: answer parser and alert policy (camera_check.*), and the controller part
// (camera_watch.cpp) on the fake HAL. The answers come from the camera node's own formatter where possible.
#include "minitest.h"
#include "fixture.h"
#include "esphome/components/plantos_controller/camera_check.h"
#include "check_logic.h"

using namespace plantos_controller;
using Act = CameraWatch::Act;
using Kind = CameraAnswer::Kind;
using Lamp = CameraWatch::Lamp;

static const char *const GOOD =
    "{\"proto\":1,\"ts\":1798560000,\"age_ms\":120,\"profile\":\"haupt\",\"expect\":\"haupt\",\"error\":null,"
    "\"calib\":\"confirmed\",\"scene_match\":0.91,\"high\":true,\"low\":true,\"empty\":true,"
    "\"states\":{\"high\":\"ok\",\"low\":\"ok\",\"empty\":\"ok\"},\"img_ok\":true,\"light_on\":true,\"luma\":142}";

static std::string with(const std::string &from, const std::string &to) {
  std::string s = GOOD;
  size_t p = s.find(from);
  if (p == std::string::npos) return "test bug: " + from;
  return s.replace(p, from.size(), to);
}
static std::string failed(const std::string &error) {
  return "{\"proto\":1,\"ts\":0,\"age_ms\":null,\"profile\":\"haupt\",\"expect\":\"haupt\",\"error\":\"" + error +
         "\",\"calib\":\"confirmed\",\"scene_match\":null,\"high\":null,\"low\":null,\"empty\":null,"
         "\"states\":{\"high\":\"none\",\"low\":\"none\",\"empty\":\"none\"},\"img_ok\":false,\"light_on\":null,"
         "\"luma\":3}";
}
static CameraAnswer ans(const std::string &body) { return parseCameraAnswer(200, body); }

TEST(camera_check, parses_the_contract_example) {
  CameraAnswer a = ans(GOOD);
  CHECK(a.kind == Kind::VALID);
  CHECK(a.error.empty());
  CHECK(a.profile == "haupt" && a.expect == "haupt" && a.calib == "confirmed");
  CHECK(a.high == Tri::YES && a.low == Tri::YES && a.empty == Tri::YES && a.light == Tri::YES);
  CHECK_NEAR(a.scene, 0.91f, 0.001f);
  CHECK(a.luma == 142);
  CHECK(ans(with("\"low\":true", "\"low\":false")).low == Tri::NO);
  CHECK(ans(failed("img_bad")).kind == Kind::VALID);
  CHECK(ans(failed("img_bad")).error == "img_bad");
}

// The camera's formatter against the C6 parser: both sides of docs/camera-protocol.md
TEST(camera_check, understands_the_camera_firmware) {
  namespace sv = sensor_vision;
  char buf[512];
  sv::CheckResult r;
  r.profile = r.expect = 2;
  r.calib = sv::Calib::CONFIRMED;
  r.have_img = r.img_ok = r.light_known = r.light_on = true;
  r.luma = 99;
  r.scene = 0.5f;
  r.sensors[sv::HIGH_SENSOR] = sv::SensorState::OK;
  r.sensors[sv::LOW_SENSOR] = sv::SensorState::MISSING;
  CHECK(sv::formatCheck(r, 1700000000, 10, buf, sizeof(buf)) > 0);
  CameraAnswer a = ans(buf);
  CHECK(a.kind == Kind::VALID && a.error.empty() && a.profile == "haupt");
  CHECK(a.high == Tri::YES && a.low == Tri::NO && a.empty == Tri::UNKNOWN && a.light == Tri::YES);
  CHECK(a.luma == 99);
  for (sv::Error e : {sv::Error::PROFILE_SWITCHING, sv::Error::PROFILE_MISMATCH, sv::Error::SCENE_MISMATCH,
                      sv::Error::NOT_CONFIRMED, sv::Error::CAMERA_ERROR, sv::Error::IMG_BAD}) {
    sv::CheckResult x;
    x.profile = 2;
    x.expect = 1;
    x.error = e;
    CHECK(sv::formatCheck(x, 0, 0, buf, sizeof(buf)) > 0);
    CHECK(ans(buf).kind == Kind::VALID);
    CHECK(!ans(buf).error.empty());
  }
}

TEST(camera_check, every_truncated_answer_is_bad) {
  std::string s = GOOD;
  for (size_t n = 0; n < s.size(); n++) CHECK(ans(s.substr(0, n)).kind == Kind::BAD);
}

TEST(camera_check, refuses_answers_outside_the_contract) {
  CHECK(parseCameraAnswer(-1, "").kind == Kind::NONE);
  CHECK(parseCameraAnswer(503, GOOD).kind == Kind::NONE);
  CHECK(ans("<html></html>").kind == Kind::BAD);
  CHECK(ans("{}").kind == Kind::BAD);
  CHECK(ans(with("\"proto\":1", "\"proto\":2")).kind == Kind::PROTO);
  CHECK(ans(with("\"proto\":1,", "")).kind == Kind::BAD);
  CHECK(ans(with("\"high\":true,", "")).kind == Kind::BAD);       // "states" also has a "high"
  CHECK(ans(with("\"high\":true", "\"high\":1")).kind == Kind::BAD);
  CHECK(ans(with("\"error\":null", "\"error\":\"\"")).kind == Kind::BAD);
  CHECK(ans(with("\"error\":null,", "")).kind == Kind::BAD);
  CHECK(ans(with("\"luma\":142", "\"luma\":142,\"high\":false")).kind == Kind::BAD);  // twice
  // A statement for another or unconfirmed profile contradicts itself
  CHECK(ans(with("\"profile\":\"haupt\"", "\"profile\":\"mutter\"")).kind == Kind::BAD);
  CHECK(ans(with("\"confirmed\"", "\"calibrated\"")).kind == Kind::BAD);
  // With an error the sensor fields are no statement, whatever they say
  CHECK(ans(with("\"error\":null", "\"error\":\"img_bad\"")).high == Tri::UNKNOWN);
}

TEST(camera_watch, missing_sensor_needs_two_checks_in_a_row) {
  CameraWatch w;
  CameraAnswer gone = ans(with("\"low\":true", "\"low\":false"));
  CHECK(w.onAnswer(gone, true, 0).missing.empty());
  CHECK(w.onAnswer(ans(GOOD), true, 0).missing.empty());
  CHECK(w.onAnswer(gone, true, 0).missing.empty());
  CHECK(w.onAnswer(ans(failed("img_bad")), true, 0).missing.empty());
  CHECK(w.onAnswer(gone, true, 0).missing.empty());
  CHECK(w.onAnswer(gone, true, 0).missing == "LOW");
  // A preset without level sensors never reports one
  CameraWatch n;
  for (int i = 0; i < 5; i++) CHECK(n.onAnswer(gone, false, 0).missing.empty());
  // null = not watched, no alarm
  CameraWatch u;
  for (int i = 0; i < 5; i++) CHECK(u.onAnswer(ans(with("\"low\":true", "\"low\":null")), true, 0).missing.empty());
}

TEST(camera_watch, errors_become_the_right_alerts) {
  CameraWatch w;
  auto d = w.onAnswer(ans(failed("profile_mismatch")), true, 0);
  CHECK(d.profile == Act::RAISE && d.offline == Act::RESOLVE && d.moved == Act::KEEP);
  CHECK(w.onAnswer(ans(failed("profile_switching")), true, 0).profile == Act::KEEP);
  CHECK(w.onAnswer(ans(failed("not_confirmed")), true, 0).profile == Act::RESOLVE);
  CHECK(w.onAnswer(ans(failed("scene_mismatch")), true, 0).moved == Act::KEEP);
  CHECK(w.onAnswer(ans(failed("scene_mismatch")), true, 0).moved == Act::RAISE);
  CHECK(w.onAnswer(ans(failed("img_bad")), true, 0).moved == Act::KEEP);
  CHECK(w.onAnswer(ans(GOOD), true, 0).moved == Act::RESOLVE);
  CHECK(w.onAnswer(ans(with("\"proto\":1", "\"proto\":7")), true, 0).protocol == Act::RAISE);
  CHECK(w.onAnswer(ans(GOOD), true, 0).protocol == Act::RESOLVE);
}

TEST(camera_watch, offline_after_three_failures) {
  CameraWatch w;
  CameraAnswer none = parseCameraAnswer(-1, "");
  CHECK(w.onAnswer(none, true, 0).offline == Act::KEEP);
  CHECK(w.onAnswer(ans("x"), true, 0).offline == Act::KEEP);
  CHECK(w.onAnswer(none, true, 0).offline == Act::RAISE);
  CHECK(w.onAnswer(ans(failed("not_confirmed")), true, 0).offline == Act::RESOLVE);
}

TEST(camera_watch, schedule) {
  const uint32_t MIN = 60000;
  CameraWatch w;
  uint32_t t = 0xFFFFFFFFu - 10 * MIN;  // millis() wraps during the test
  CHECK(w.due(t, Lamp::UNKNOWN));
  w.requested(t);
  CHECK(!w.due(t + 1, Lamp::UNKNOWN));
  w.onAnswer(ans(GOOD), true, t);
  CHECK(!w.due(t + 30 * MIN - 1, Lamp::UNKNOWN));
  CHECK(w.due(t + 30 * MIN, Lamp::UNKNOWN));
  // Suspicion: look again after a minute
  w.onAnswer(ans(with("\"low\":true", "\"low\":false")), true, t);
  CHECK(!w.due(t + MIN - 1, Lamp::UNKNOWN));
  CHECK(w.due(t + MIN, Lamp::UNKNOWN));
  // Dark: nothing, and 5 minutes of warm-up after switching on
  t += 40 * MIN;
  CHECK(!w.due(t, Lamp::OFF));
  CHECK(!w.due(t + 600 * MIN, Lamp::OFF));
  t += 600 * MIN;
  CHECK(!w.due(t, Lamp::ON));
  CHECK(!w.due(t + 5 * MIN - 1, Lamp::ON));
  CHECK(w.due(t + 5 * MIN, Lamp::ON));
  // The operator may ask in the dark
  w.restart(t);
  CHECK(w.due(t, Lamp::OFF));
}

TEST(camera_watch, dark_lamp) {
  const uint32_t MIN = 60000;
  CameraAnswer dark = ans(with("\"light_on\":true", "\"light_on\":false"));
  CameraWatch w;
  w.due(0, Lamp::ON);
  CHECK(w.onAnswer(dark, true, MIN).light == Act::KEEP);  // still warming up
  w.due(6 * MIN, Lamp::ON);
  CHECK(w.onAnswer(dark, true, 6 * MIN).light == Act::KEEP);
  CHECK(w.due(7 * MIN, Lamp::ON));
  CHECK(w.onAnswer(ans(failed("img_bad")), true, 7 * MIN).light == Act::RAISE);  // luma 3
  CHECK(w.onAnswer(ans(GOOD), true, 8 * MIN).light == Act::RESOLVE);
  // The Shelly does not know the lamp: no alert
  CameraWatch u;
  u.due(0, Lamp::UNKNOWN);
  u.due(60 * MIN, Lamp::UNKNOWN);
  for (int i = 0; i < 4; i++) CHECK(u.onAnswer(dark, true, 60 * MIN).light == Act::KEEP);
}

// --- controller ---

static void answer(ControllerFixture &f, const std::string &body, int status = 200, const char *expect = "haupt") {
  plantos_hal::CameraReply r;
  r.status = status;
  r.expect = expect;
  r.body = body;
  f.hal.camera_replies.push_back(r);
  host::advance_millis(1000);
  f.ctrl.updateCameraWatch();
}

TEST(camera_controller, is_off_by_default) {
  ControllerFixture f;
  f.force_state(ControllerState::IDLE);
  for (int i = 0; i < 10; i++) {
    host::advance_millis(600000);
    f.ctrl.updateCameraWatch();
  }
  CHECK(f.hal.camera_requests.empty());
  CHECK(f.ctrl.cameraText() == "Off");
}

TEST(camera_controller, asks_for_the_active_preset_only_at_rest) {
  ControllerFixture f;
  f.ctrl.setCameraCheckEnabled(true);
  f.force_state(ControllerState::WATER_FILLING);
  f.ctrl.updateCameraWatch();
  CHECK(f.hal.camera_requests.empty());
  f.force_state(ControllerState::IDLE);
  f.ctrl.updateCameraWatch();
  f.ctrl.updateCameraWatch();
  CHECK(f.hal.camera_requests.size() == 1);
  CHECK(f.hal.camera_requests[0] == "haupt");
}

TEST(camera_controller, latches_a_missing_sensor_and_reset_clears_it) {
  ControllerFixture f;
  f.force_state(ControllerState::IDLE);
  f.ctrl.setCameraCheckEnabled(true);
  f.ctrl.updateCameraWatch();
  const std::string gone = with("\"high\":true", "\"high\":false");
  answer(f, gone);
  CHECK(!f.ctrl.isWaterLevelFaultLatched());
  CHECK(f.ctrl.cameraText().find("SENSOR MISSING: HIGH") != std::string::npos);
  answer(f, gone);
  CHECK(f.ctrl.isWaterLevelFaultLatched());
  CHECK(f.ctrl.alerts().isActive("WATER_LEVEL_SENSOR_MISSING_VISUAL"));
  // Switching the camera off does not unlock the fills
  f.ctrl.setCameraCheckEnabled(false);
  CHECK(f.ctrl.isWaterLevelFaultLatched());
  f.ctrl.resetWaterLevelFault();
  CHECK(!f.ctrl.isWaterLevelFaultLatched());
  CHECK(!f.ctrl.alerts().isActive("WATER_LEVEL_SENSOR_MISSING_VISUAL"));
}

TEST(camera_controller, trouble_never_latches) {
  ControllerFixture f;
  f.force_state(ControllerState::IDLE);
  f.ctrl.setCameraCheckEnabled(true);
  f.ctrl.updateCameraWatch();
  for (int i = 0; i < 4; i++) answer(f, "", -1);
  CHECK(f.ctrl.alerts().isActive("CAMERA_OFFLINE"));
  for (int i = 0; i < 4; i++) answer(f, failed("scene_mismatch"));
  CHECK(!f.ctrl.alerts().isActive("CAMERA_OFFLINE"));
  CHECK(f.ctrl.alerts().isActive("CAMERA_MOVED"));
  answer(f, failed("profile_mismatch"));
  CHECK(f.ctrl.alerts().isActive("CAMERA_PROFILE_MISMATCH"));
  CHECK(!f.ctrl.isWaterLevelFaultLatched());
  f.ctrl.setCameraCheckEnabled(false);
  CHECK(!f.ctrl.alerts().isActive("CAMERA_MOVED"));
  CHECK(!f.ctrl.alerts().isActive("CAMERA_PROFILE_MISMATCH"));
}

TEST(camera_controller, ignores_stale_answers) {
  ControllerFixture f;
  f.force_state(ControllerState::IDLE);
  f.ctrl.setCameraCheckEnabled(true);
  f.ctrl.updateCameraWatch();
  answer(f, GOOD, 200, "mutter");  // asked before a preset change
  CHECK(f.ctrl.cameraText() == "Waiting for the first check");
  host::advance_millis(120000);    // answer from before a long operation
  answer(f, GOOD);
  CHECK(f.ctrl.cameraText() == "Waiting for the first check");
}
