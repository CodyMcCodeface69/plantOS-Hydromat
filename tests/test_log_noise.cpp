// Log volume: periodic checks must not flood the MQTT debug log (plantos/debug is
// archived and indexed in Loki on the server, see docs/HETZNER_DEBUG_LOG_CAPTURE.md).
// Real code under test: health_checks.cpp (calibration reminders),
// ActuatorSafetyGate.cpp (rejection logging).
#include <string>
#include <vector>
#include "minitest.h"
#include "fixture.h"

namespace {

struct LogCapture {
  std::vector<std::string> lines;
  LogCapture() { host::log_sink = &lines; }
  ~LogCapture() { host::log_sink = nullptr; }
  int count(const std::string &text, char level = 0) const {
    int n = 0;
    for (auto &l : lines)
      if (l.find(text) != std::string::npos && (!level || (l.size() > 1 && l[1] == level))) n++;
    return n;
  }
};

}  // namespace

// ---------------------------------------------------------------------------
// Calibration reminders: once per overdue day, not on every health check
// ---------------------------------------------------------------------------

TEST(log_noise, calib_reminder_logs_once_per_day) {
  ControllerFixture f;
  f.set_time(2026, 11, 27, 12, 0);
  f.ctrl.last_ec_calibration_ts_ = f.hal.timestamp - 136LL * 86400;
  LogCapture log;
  for (int i = 0; i < 50; i++) f.ctrl.checkCalibrationReminders();
  CHECK_EQ(log.count("[CALIB_REMINDER] EC calibration overdue: 136 days", 'W'), 1);

  f.set_time(2026, 11, 28, 12, 0);
  for (int i = 0; i < 50; i++) f.ctrl.checkCalibrationReminders();
  CHECK_EQ(log.count("[CALIB_REMINDER] EC calibration overdue: 137 days", 'W'), 1);
  CHECK_EQ(log.count("[CALIB_REMINDER]"), 2);
}

TEST(log_noise, calib_reminder_keeps_the_alert_current) {
  ControllerFixture f;
  f.set_time(2026, 11, 27, 12, 0);
  f.ctrl.last_ph_calibration_ts_ = f.hal.timestamp - 20LL * 86400;
  f.ctrl.checkCalibrationReminders();
  f.ctrl.checkCalibrationReminders();
  bool found = false;
  for (auto &a : f.ctrl.alerts().active())
    if (a.type == "PH_CALIBRATION_DUE") found = true;
  CHECK(found);
}

TEST(log_noise, calib_reminder_ph_and_ec_are_independent) {
  ControllerFixture f;
  f.set_time(2026, 11, 27, 12, 0);
  f.ctrl.last_ph_calibration_ts_ = f.hal.timestamp - 136LL * 86400;
  f.ctrl.last_ec_calibration_ts_ = f.hal.timestamp - 136LL * 86400;
  LogCapture log;
  for (int i = 0; i < 5; i++) f.ctrl.checkCalibrationReminders();
  CHECK_EQ(log.count("[CALIB_REMINDER] pH calibration overdue"), 1);
  CHECK_EQ(log.count("ALERT: PH_CALIBRATION_DUE"), 1);  // raised once (no longer silent)
  CHECK_EQ(log.count("[CALIB_REMINDER] EC calibration overdue"), 1);
  CHECK_EQ(log.count("ALERT: EC_CALIBRATION_DUE"), 1);
}

// ---------------------------------------------------------------------------
// Safety gate: a redundant request (debounce) is routine, not a warning
// ---------------------------------------------------------------------------

TEST(log_noise, gate_debounce_rejection_is_debug) {
  FakeHAL hal;
  esphome::actuator_safety_gate::ActuatorSafetyGate gate;
  gate.setHAL(&hal);
  host::set_millis(1000);
  LogCapture log;
  CHECK(!gate.executeCommand("AirPump", false));  // already OFF
  CHECK_EQ(log.count("Debouncing", 'W'), 0);
  CHECK_EQ(log.count("Debouncing", 'D'), 1);
}

TEST(log_noise, gate_other_rejections_stay_warnings) {
  FakeHAL hal;
  esphome::actuator_safety_gate::ActuatorSafetyGate gate;
  gate.setHAL(&hal);
  host::set_millis(1000);
  gate.setActuatorBlocked("AirPump", true);
  LogCapture log;
  CHECK(!gate.executeCommand("AirPump", true));
  CHECK_EQ(log.count("REJECTED: AirPump", 'W'), 1);
}
