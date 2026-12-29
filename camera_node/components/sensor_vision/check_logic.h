#pragma once
// Pure part of the camera check: profiles, the verdict and the /check answer.
// No ESPHome includes, host-tested. Contract: docs/camera-protocol.md
#include "vision_math.h"

namespace sensor_vision {

constexpr int PROTO = 1;  // bump on any incompatible change of the /check answer

// Same order as plantos_controller::preset_model on the C6; the wire uses the names.
constexpr uint8_t PROFILE_COUNT = 3;
constexpr uint8_t HAUPT = 2;
const char *profileName(uint8_t index);
/// PROFILE_COUNT if unknown
uint8_t profileIndex(const char *name);

enum Sensor : uint8_t { HIGH_SENSOR = 0, LOW_SENSOR = 1, EMPTY_SENSOR = 2 };
constexpr uint8_t SENSOR_COUNT = 3;

enum class Calib : uint8_t { NONE = 0, CALIBRATED = 1, CONFIRMED = 2 };

struct SensorRef {
  Roi roi;
  uint8_t threshold;
  float fill, cx, cy;
};

// Camera settings of a profile. The brightness limits only hold with fixed exposure and gain.
struct CamSettings {
  uint8_t auto_exposure, auto_gain;
  uint16_t exposure;  // sensor lines, 0..EXPOSURE_MAX
  uint8_t gain;       // 0..GAIN_MAX
  uint8_t wb_mode;    // 0 auto, 1 sunny, 2 cloudy, 3 office, 4 home
  uint8_t vflip, hmirror;
};
constexpr uint16_t EXPOSURE_MAX = 4000;  // the driver clamps to what the sensor mode allows
constexpr uint8_t GAIN_MAX = 63;
constexpr CamSettings DEFAULT_CAM{1, 1, 300, 0, 0, 1, 1};
bool camValid(const CamSettings &c);

struct Profile {
  Calib calib;
  uint8_t moved;        // the camera was found moved; cleared by a new calibration or a passed activation
  uint8_t sensor_mask;  // bit per Sensor
  uint8_t has_light;
  SensorRef sensors[SENSOR_COUNT];
  Roi light;
  float light_on, light_off;  // brightness limits of the light ROI, on > off
  float sharp;                // sharpness() of the reference picture
  uint32_t calibrated_at, confirmed_at;  // unix time, 0 = clock was not set
  CamSettings cam;
};

/// False for data that must not be used (then the profile counts as "none")
bool profileValid(const Profile &p);
Profile emptyProfile(uint8_t index);

/// Reference values of one sensor from a picture in which it sits correctly. False if no usable blob is there.
bool calibrateSensor(const uint8_t *img, const Roi &roi, Workspace &ws, SensorRef &out);

enum class SensorState : uint8_t {
  NONE,     // the profile has no such sensor, or no statement
  OK,       // where it was at calibration
  MISSING,  // only dark tank left
  SLIPPED,  // still visible, but moved: the switching point is wrong
  UNCLEAR,  // much brighter than the reference (glare, cable): no statement
};

enum class Error : uint8_t {
  NONE,
  PROFILE_SWITCHING,
  PROFILE_MISMATCH,
  NOT_CONFIRMED,
  CAMERA_ERROR,
  IMG_BAD,
  SCENE_MISMATCH,
};
const char *errorName(Error e);

// Limits of the check. First values; to be reviewed with real pictures from the tank.
constexpr float LUMA_DARK = 12.0f;
constexpr float LUMA_BLOWN = 245.0f;
constexpr float SHARP_MIN_RATIO = 0.4f;    // of the reference: below = blurred or fogged
constexpr float SCENE_MIN = 0.7f;
constexpr uint8_t SCENE_FAILS_MAX = 5;     // checks in a row until the profile loses "confirmed"
constexpr float FILL_MIN_RATIO = 0.5f;     // of the reference: below = missing
constexpr float FILL_MAX_RATIO = 1.7f;     // above = unclear
constexpr float SHIFT_MAX = 0.15f;         // centroid shift / ROI height (or width): above = slipped

SensorState judgeSensor(const SensorRef &ref, const RoiMetrics &m);

// Survives between checks, not a reboot
struct RuntimeState {
  uint8_t scene_fails{0};
  bool light_known{false};
  bool light_on{false};
};

struct CheckResult {
  Error error{Error::NONE};
  uint8_t profile{PROFILE_COUNT};
  uint8_t expect{PROFILE_COUNT};
  Calib calib{Calib::NONE};
  bool have_img{false};
  bool img_ok{false};
  float luma{0};
  float scene{-1};  // < 0 = not measured
  SensorState sensors[SENSOR_COUNT]{SensorState::NONE, SensorState::NONE, SensorState::NONE};
  bool light_known{false};
  bool light_on{false};
  bool profile_changed{false};  // the caller has to save the profile
};

struct CheckInput {
  uint8_t active;
  uint8_t expect;
  bool switching;
  const uint8_t *img;    // nullptr = the camera delivered no picture
  const uint8_t *thumb;  // of img
  const uint8_t *ref_thumb;
};

/// `profile` is the active one. Any error means "no statement": sensors and light stay empty.
CheckResult runCheck(Profile &profile, const CheckInput &in, RuntimeState &rt, Workspace &ws);

/// Writes the /check answer. Returns the length, 0 if the buffer is too small.
size_t formatCheck(const CheckResult &r, uint32_t unix_time, uint32_t age_ms, char *buf, size_t size);

}  // namespace sensor_vision
