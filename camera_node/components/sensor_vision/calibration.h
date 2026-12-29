#pragma once
// Pure part of the calibration page: finding the sensors, light limits, building a profile.
// No ESPHome includes, host-tested (tests/test_camera_calibration.cpp).
#include "check_logic.h"

namespace sensor_vision {

constexpr size_t MAX_CANDIDATES = 8;
struct Candidate {
  Roi roi;       // box with dark tank around the sensor, ready for calibrateSensor()
  float score;   // 0..1, how much it looks like a bright rectangle on a dark wall
  int8_t sensor;  // proposed Sensor, -1 = just another bright area
};

/// Bright rectangular areas, best first. `wanted` of them (equal size, top to bottom) get a sensor name.
size_t findSensors(const uint8_t *img, uint8_t wanted, Workspace &ws, Candidate *out);

// Brightness of the light box, measured with the lamp on and off. < 0 = not measured
struct LightSamples {
  float on{-1};
  float off{-1};
};
constexpr float LIGHT_MIN_CONTRAST = 20.0f;
/// Limits with hysteresis in the middle. Without an "off" sample a cautious guess below "on".
bool lightLimits(const LightSamples &s, float *on_limit, float *off_limit);

struct Boxes {
  uint8_t sensor_mask;
  Roi sensors[SENSOR_COUNT];
  bool has_light;
  Roi light;
};

/// nullptr = profile built, otherwise the reason (word used by the page)
const char *buildProfile(const uint8_t *img, const Boxes &boxes, const LightSamples &light, const CamSettings &cam,
                         uint32_t unix_time, Workspace &ws, Profile *out);

constexpr int ACTIVATE_FRAMES = 5;  // pictures in a row that must be good before a profile becomes active

/// Runs the check on `p` as if it were active and confirmed. `p` is not changed.
CheckResult tryProfile(const Profile &p, uint8_t index, const uint8_t *img, const uint8_t *thumb,
                       const uint8_t *ref_thumb, Workspace &ws);
/// No error and every sensor of the profile in place
bool allGood(const Profile &p, const CheckResult &r);

}  // namespace sensor_vision
