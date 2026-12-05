// Acid pump dosing: pulse model (dosing_math), exact run time in PH_INJECTING (ph_control.cpp),
// pulse calibration (operator_api.cpp: startAcidPulseTest / setAcidPulseVolume / applyAcidPulseCalibration).
#include "minitest.h"
#include "fixture.h"
#include "esphome/components/plantos_controller/dosing_math.h"

#include <cmath>
#include <string>

using plantos_controller::ControllerState;
namespace dm = plantos_controller::dosing_math;

TEST(acid_pulse_math, run_time_and_volume) {
  CHECK_NEAR(dm::pulseRunS(0.5f, 2.35f, 0.0f), 0.21277f, 1e-4);
  CHECK_NEAR(dm::pulseRunS(0.5f, 2.0f, 0.08f), 0.33f, 1e-5);
  CHECK_EQ(dm::pulseRunS(0.0f, 2.0f, 0.08f), 0.0f);
  CHECK_NEAR(dm::pulseVolumeMl(0.33f, 2.0f, 0.08f), 0.5f, 1e-5);
  CHECK_EQ(dm::pulseVolumeMl(0.05f, 2.0f, 0.08f), 0.0f);  // shorter than the dead time: nothing
}

TEST(acid_pulse_math, calibration_from_two_pulse_lengths) {
  // pump: 2.0 mL/s, 0.08 s lost per pulse
  auto c = dm::pulseCalibration(0.30f, 2.0f * 0.22f, 1.0f, 2.0f * 0.92f);
  CHECK(c.ok);
  CHECK_NEAR(c.flow_ml_s, 2.0f, 1e-4);
  CHECK_NEAR(c.dead_s, 0.08f, 1e-4);
  CHECK(!dm::pulseCalibration(0.3f, 0.5f, 0.4f, 0.7f).ok);    // lengths too close
  CHECK(!dm::pulseCalibration(0.3f, 0.9f, 1.0f, 0.8f).ok);    // long pulse gave less
  CHECK(!dm::pulseCalibration(0.3f, 0.01f, 1.0f, 20.0f).ok);  // 28 mL/s: typo in a volume
}

namespace {
// Run PH_INJECTING for a dose of `ml` (loop every 10 ms); returns the pump ON time seen by the HAL
uint32_t run_injection(ControllerFixture &f, float ml) {
  f.force_state(ControllerState::PH_CALCULATING);
  f.ctrl.ph_dose_ml_ = ml;
  f.ctrl.ph_dose_duration_ms_ = static_cast<uint32_t>(f.ctrl.acidDoseRunS(ml) * 1000.0f);
  f.force_state(ControllerState::PH_INJECTING);
  for (int i = 0; i < 500 && f.ctrl.getCurrentState() == ControllerState::PH_INJECTING; i++) {
    f.ctrl.handlePhInjecting();
    host::advance_millis(10);
  }
  uint32_t on = 0, off = 0;
  for (auto &c : f.hal.calls)
    if (c.kind == "pump" && c.id == "AcidPump") (c.state ? on : off) = c.at_ms;
  return off - on;
}
}  // namespace

TEST(acid_injection, runs_the_dose_time_not_200_ms_more) {
  ControllerFixture f;  // AcidPump 2.35 mL/s
  uint32_t ran = run_injection(f, 0.5f);
  CHECK(ran >= 212 && ran <= 222);  // 213 ms (was 413 ms = 0.97 mL)
  CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::PH_MIXING);
  CHECK_NEAR(f.ctrl.ph_cycle_total_ml_, 0.5f, 0.03);  // counted from the real run time
}

TEST(acid_injection, dead_time_lengthens_the_pulse_and_is_not_counted) {
  ControllerFixture f;
  f.ctrl.acid_dead_s_ = 0.1f;
  uint32_t ran = run_injection(f, 0.5f);
  CHECK(ran >= 312 && ran <= 322);
  CHECK_NEAR(f.ctrl.ph_cycle_total_ml_, 0.5f, 0.03);
}

namespace {
void run_pulse_test(ControllerFixture &f, int which) {
  f.ctrl.startAcidPulseTest(which);
  for (int i = 0; i < 6000 && f.ctrl.acid_pulse_test_.which >= 0; i++) {
    f.ctrl.updateActuatorTests();
    host::advance_millis(10);
  }
}
int acid_ons(ControllerFixture &f) { return f.hal.count("pump", "AcidPump", true); }
}  // namespace

TEST(acid_pulse_calibration, two_tests_volumes_apply) {
  ControllerFixture f;
  f.force_state(ControllerState::IDLE);
  run_pulse_test(f, 0);
  CHECK_EQ(acid_ons(f), 10);
  CHECK_NEAR(f.ctrl.acid_pulse_avg_s_[0], 0.30f, 0.011);
  CHECK(f.ctrl.acidPumpCalibrationText().find("enter the volume") != std::string::npos);
  run_pulse_test(f, 1);
  CHECK_EQ(acid_ons(f), 20);
  CHECK_NEAR(f.ctrl.acid_pulse_avg_s_[1], 1.00f, 0.011);

  // the cylinder says: pump 2.0 mL/s, 0.08 s lost per pulse
  const float t0 = f.ctrl.acid_pulse_avg_s_[0], t1 = f.ctrl.acid_pulse_avg_s_[1];
  f.ctrl.setAcidPulseVolume(0, 10 * 2.0f * (t0 - 0.08f));
  f.ctrl.applyAcidPulseCalibration();
  CHECK(f.ctrl.acid_cal_result_.find("both measured volumes") != std::string::npos);
  f.ctrl.setAcidPulseVolume(1, 10 * 2.0f * (t1 - 0.08f));
  CHECK(f.ctrl.acidPumpCalibrationText().find("press Apply") != std::string::npos);
  f.ctrl.applyAcidPulseCalibration();
  CHECK(f.ctrl.acid_cal_result_.rfind("Saved", 0) == 0);
  CHECK_NEAR(f.hal.getPumpConfig("AcidPump").flow_rate_ml_s, 2.0f, 1e-3);
  CHECK_NEAR(f.ctrl.acid_dead_s_, 0.08f, 1e-3);
  CHECK_NEAR(f.psm.loadFloat("AcidFlow", -1.0f), 2.0f, 1e-3);
  CHECK_NEAR(f.psm.loadFloat("AcidDead", -1.0f), 0.08f, 1e-3);
  // the dose time now follows: 0.5 mL = 0.25 s + 0.08 s
  CHECK_NEAR(f.ctrl.acidDoseRunS(0.5f), 0.33f, 1e-3);
}

TEST(acid_pulse_calibration, loaded_at_boot) {
  ControllerFixture f;
  f.psm.saveFloat("AcidFlow", 1.8f);
  f.psm.saveFloat("AcidDead", 0.05f);
  f.psm.saveFloat("AcidCalPwm", 1.0f);
  f.ctrl.setup();
  CHECK_NEAR(f.hal.getPumpConfig("AcidPump").flow_rate_ml_s, 1.8f, 1e-6);
  CHECK_NEAR(f.ctrl.acid_dead_s_, 0.05f, 1e-6);
  CHECK(f.ctrl.acidPumpCalibrationText().find("1.800 mL/s") != std::string::npos);
}

TEST(acid_pulse_calibration, nothing_stored_uses_the_yaml_flow) {
  ControllerFixture g;  // YAML flow, no dead time
  g.ctrl.setup();
  CHECK_NEAR(g.hal.getPumpConfig("AcidPump").flow_rate_ml_s, 2.35f, 1e-6);
  CHECK_EQ(g.ctrl.acid_dead_s_, 0.0f);
  CHECK(g.ctrl.acidPumpCalibrationText().rfind("Not pulse-calibrated", 0) == 0);
}

TEST(acid_pulse_calibration, refused_while_an_operation_runs_and_bad_values_are_not_saved) {
  ControllerFixture f;
  f.force_state(ControllerState::PH_MEASURING);
  f.ctrl.startAcidPulseTest(0);
  CHECK_EQ(f.ctrl.acid_pulse_test_.which, -1);
  CHECK_EQ(acid_ons(f), 0);

  f.force_state(ControllerState::PAUSE);
  run_pulse_test(f, 0);
  run_pulse_test(f, 1);
  f.ctrl.setAcidPulseVolume(0, 5.0f);
  f.ctrl.setAcidPulseVolume(1, 4.0f);  // long pulses less than short ones
  f.ctrl.applyAcidPulseCalibration();
  CHECK(f.ctrl.acid_cal_result_.rfind("Not saved", 0) == 0);
  CHECK_EQ(f.psm.loadFloat("AcidFlow", -1.0f), -1.0f);
  CHECK_NEAR(f.hal.getPumpConfig("AcidPump").flow_rate_ml_s, 2.35f, 1e-6);
}
