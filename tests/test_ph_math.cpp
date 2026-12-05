// pH dosing math of the controller.
// Real code under test: components/plantos_controller/controller.cpp
//   calculateAcidDoseML, updatePhKFactor, calculatePhMixingDuration,
//   calculateRobustPhAverage, handlePhCalculating, handlePhProcessing
#include <functional>
#include "minitest.h"
#include "fixture.h"
#include "esphome/components/plantos_controller/dosing_math.h"

using plantos_controller::ControllerState;

// ---------------------------------------------------------------------------
// calculateAcidDoseML: dose = (pH - 5.85) * tank_L * K * 0.6, clamped to [0.5, min(0.5 mL/L, 10 mL)]
// ---------------------------------------------------------------------------

TEST(acid_dose, formula_with_production_tank) {
  ControllerFixture f;  // tank delta volume 27.4 L
  f.ctrl.ph_K_ = 0.07f;
  // (6.50 - 5.85) * 27.4 * 0.07 * 0.6 = 0.7480
  CHECK_NEAR(f.ctrl.calculateAcidDoseML(6.5f), 0.7480f, 1e-3);
  // (7.00 - 5.85) * 27.4 * 0.07 * 0.6 = 1.3234
  CHECK_NEAR(f.ctrl.calculateAcidDoseML(7.0f), 1.3234f, 1e-3);
}

TEST(acid_dose, zero_at_or_below_fixed_target_5_85) {
  ControllerFixture f;
  f.ctrl.ph_K_ = 0.07f;
  CHECK_EQ(f.ctrl.calculateAcidDoseML(5.85f), 0.0f);
  CHECK_EQ(f.ctrl.calculateAcidDoseML(5.5f), 0.0f);
  CHECK_EQ(f.ctrl.calculateAcidDoseML(0.0f), 0.0f);
}

TEST(acid_dose, tiny_delta_is_raised_to_minimum_dose) {
  ControllerFixture f;
  f.ctrl.ph_K_ = 0.07f;
  // (5.90 - 5.85) * 27.4 * 0.07 = 0.096 mL -> clamped UP to 0.5 mL.
  // Any pH above 5.85 therefore doses at least 0.5 mL; the "dose too small" branch in
  // handlePhCalculating (dose < 0.5) can only be hit by the 0.0 return.
  CHECK_NEAR(f.ctrl.calculateAcidDoseML(5.9f), 0.5f, 1e-6);
  CHECK_NEAR(f.ctrl.calculateAcidDoseML(5.86f), 0.5f, 1e-6);
}

TEST(acid_dose, clamped_to_maximum_10_ml) {
  ControllerFixture f;
  f.ctrl.ph_K_ = 0.5f;
  // (9.0 - 5.85) * 27.4 * 0.5 * 0.6 = 25.9 -> 10 (27.4 L * 0.5 mL/L = 13.7 -> absolute cap 10)
  CHECK_NEAR(f.ctrl.calculateAcidDoseML(9.0f), 10.0f, 1e-6);
}

TEST(acid_dose, small_tank_capped_by_volume_2026_12_05) {
  // 05.12.2026, Mutter: pH 6.74, 5.5 L, K 3.38 -> 16.5 mL computed, 10 mL pumped, pH fell to 4.8.
  ControllerFixture f;
  f.hal.tank_volume_delta = 5.5f;
  f.ctrl.ph_K_ = 3.38f;
  CHECK_NEAR(f.ctrl.calculateAcidDoseML(6.74f), 2.75f, 1e-5);  // 0.5 mL/L cap
  // With the measured K 0.9: 0.89 * 5.5 * 0.9 * 0.6 = 2.64 mL (about 0.5 pH)
  f.ctrl.ph_K_ = 0.9f;
  CHECK_NEAR(f.ctrl.calculateAcidDoseML(6.74f), 2.643f, 1e-3);
}

TEST(acid_dose, uses_delta_volume_not_total_volume) {
  ControllerFixture f;
  f.ctrl.ph_K_ = 0.1f;
  f.hal.tank_volume_delta = 20.0f;
  f.hal.total_tank_volume = 99.0f;
  // (6.85 - 5.85) * 20 * 0.1 * 0.6 = 1.2
  CHECK_NEAR(f.ctrl.calculateAcidDoseML(6.85f), 1.2f, 1e-3);
}

TEST(acid_dose, without_hal_assumes_10_liters) {
  plantos_controller::PlantOSController ctrl;
  ctrl.ph_K_ = 0.1f;
  // (6.85 - 5.85) * 10 * 0.1 * 0.6 = 0.6
  CHECK_NEAR(ctrl.calculateAcidDoseML(6.85f), 0.6f, 1e-3);
}

TEST(acid_dose, k_factor_defaults) {
  // Member default is 0.25; setup() loads "PhK" from NVS with the YAML ph_k_factor as fallback.
  plantos_controller::PlantOSController fresh;
  CHECK_NEAR(fresh.get_ph_k_factor(), 0.25f, 1e-6);
  ControllerFixture f;
  f.ctrl.set_ph_k_default(0.3f);
  f.ctrl.setup();
  CHECK_NEAR(f.ctrl.get_ph_k_factor(), 0.3f, 1e-6);
  CHECK_NEAR(f.ctrl.ec_K_feed_, 0.0025f, 1e-9);
}

TEST(acid_dose, k_from_nvs_in_range_is_used_and_shown) {
  ControllerFixture f;
  f.psm.saveFloat("PhK", 0.9f);
  float shown = -1.0f;
  f.ctrl.set_ph_k_update_callback([&](float k) { shown = k; });
  f.ctrl.setup();
  CHECK_NEAR(f.ctrl.get_ph_k_factor(), 0.9f, 1e-6);
  CHECK_NEAR(shown, 0.9f, 1e-6);
  CHECK(!f.ctrl.alerts().isActive("PH_K_OUT_OF_RANGE"));
}

TEST(acid_dose, k_from_nvs_out_of_range_falls_back_and_warns) {
  // The device had 3.38 in NVS (2026-11/12): outside 0.05-2.0 -> YAML default, saved, alert
  ControllerFixture f;
  f.psm.saveFloat("PhK", 3.38f);
  f.ctrl.set_ph_k_default(0.25f);
  f.ctrl.setup();
  CHECK_NEAR(f.ctrl.get_ph_k_factor(), 0.25f, 1e-6);
  CHECK_NEAR(f.psm.loadFloat("PhK", -1.0f), 0.25f, 1e-6);
  CHECK(f.ctrl.alerts().isActive("PH_K_OUT_OF_RANGE"));
  f.ctrl.set_ph_k_factor(0.9f);  // operator sets it: alert resolved
  CHECK(!f.ctrl.alerts().isActive("PH_K_OUT_OF_RANGE"));
}

TEST(acid_dose, slider_k_is_saved_to_nvs_and_clamped) {
  // Before 2026-12-05 the slider only changed RAM: a reboot brought back the NVS value.
  ControllerFixture f;
  f.ctrl.set_ph_k_factor(0.9f);
  CHECK_NEAR(f.ctrl.get_ph_k_factor(), 0.9f, 1e-6);
  CHECK_NEAR(f.psm.loadFloat("PhK", -1.0f), 0.9f, 1e-6);
  f.ctrl.set_ph_k_factor(5.0f);
  CHECK_NEAR(f.ctrl.get_ph_k_factor(), 2.0f, 1e-6);
  f.ctrl.set_ph_k_factor(0.0f);
  CHECK_NEAR(f.ctrl.get_ph_k_factor(), 0.05f, 1e-6);
  CHECK_NEAR(f.psm.loadFloat("PhK", -1.0f), 0.05f, 1e-6);
}

// ---------------------------------------------------------------------------
// updatePhKFactor: K_obs = mL / (dPH * L), clamp [0.05, 2.0], EMA alpha 0.2 (0.5 on overshoot)
// ---------------------------------------------------------------------------

TEST(ph_k_factor, ema_update_persist_and_callback) {
  ControllerFixture f;
  f.ctrl.ph_K_ = 0.07f;
  float reported = -1.0f;
  f.ctrl.set_ph_k_update_callback([&](float k) { reported = k; });
  // K_obs = 1.5 / (0.6 * 27.4) = 0.091241 ; K_new = 0.2 * 0.091241 + 0.8 * 0.07 = 0.074248
  f.ctrl.updatePhKFactor(6.5f, 5.9f, 1.5f);
  CHECK_NEAR(f.ctrl.ph_K_, 0.074248f, 1e-5);
  CHECK_NEAR(reported, 0.074248f, 1e-5);
  CHECK_NEAR(f.psm.loadFloat("PhK", -1.0f), 0.074248f, 1e-5);
}

TEST(ph_k_factor, observed_k_is_clamped_before_ema) {
  ControllerFixture f;
  f.ctrl.ph_K_ = 0.07f;
  // K_obs = 10 / (0.1 * 27.4) = 3.65 -> 2.0 ; K_new = 0.4 + 0.056 = 0.456
  f.ctrl.updatePhKFactor(6.5f, 6.4f, 10.0f);
  CHECK_NEAR(f.ctrl.ph_K_, 0.456f, 1e-5);

  f.ctrl.ph_K_ = 0.07f;
  // K_obs = 0.2 / (2.0 * 27.4) = 0.00365 -> 0.05 ; K_new = 0.01 + 0.056 = 0.066
  f.ctrl.updatePhKFactor(8.0f, 6.0f, 0.2f);
  CHECK_NEAR(f.ctrl.ph_K_, 0.066f, 1e-5);
}

TEST(ph_k_factor, learns_k_near_1_now_inside_the_range) {
  // 05.12.2026: 10 mL took 5.5 L from 6.74 to 5.02 -> K_obs 1.057 (was clamped to 0.5 before)
  ControllerFixture f;
  f.hal.tank_volume_delta = 5.5f;
  f.ctrl.ph_K_ = 3.38f;  // outside the range (old NVS value): the result is clamped too
  f.ctrl.updatePhKFactor(6.74f, 5.02f, 10.0f, 0.5f);
  CHECK_NEAR(f.ctrl.ph_K_, 2.0f, 1e-5);  // 0.5*1.057 + 0.5*3.38 = 2.22 -> 2.0
  f.ctrl.ph_K_ = 1.5f;
  f.ctrl.updatePhKFactor(6.74f, 5.02f, 10.0f, 0.5f);
  CHECK_NEAR(f.ctrl.ph_K_, 0.5f * 10.0f / (1.72f * 5.5f) + 0.75f, 1e-4);
}

TEST(ph_k_factor, guards_skip_the_update) {
  ControllerFixture f;
  f.ctrl.ph_K_ = 0.07f;
  int callbacks = 0;
  f.ctrl.set_ph_k_update_callback([&](float) { callbacks++; });

  f.ctrl.updatePhKFactor(6.50f, 6.46f, 1.5f);  // delta 0.04 <= 0.05
  f.ctrl.updatePhKFactor(6.0f, 6.5f, 1.5f);    // pH went up
  f.ctrl.updatePhKFactor(6.5f, 5.9f, 0.1f);    // dosed <= 0.1 mL
  f.ctrl.updatePhKFactor(6.5f, 5.9f, 0.0f);

  f.ctrl.ph_cycle_water_filled_ = true;
  f.ctrl.updatePhKFactor(6.5f, 5.9f, 1.5f);
  f.ctrl.ph_cycle_water_filled_ = false;

  f.ctrl.ph_cycle_aborted_ = true;
  f.ctrl.updatePhKFactor(6.5f, 5.9f, 1.5f);
  f.ctrl.ph_cycle_aborted_ = false;

  CHECK_EQ(f.ctrl.ph_K_, 0.07f);
  CHECK_EQ(callbacks, 0);
  CHECK_EQ(f.psm.loadFloat("PhK", -1.0f), -1.0f);  // nothing persisted

  f.ctrl.updatePhKFactor(6.50f, 6.44f, 1.5f);  // delta 0.06 > 0.05 -> learns
  CHECK_EQ(callbacks, 1);
}

TEST(ph_k_factor, without_hal_assumes_10_liters) {
  plantos_controller::PlantOSController ctrl;
  ctrl.ph_K_ = 0.1f;
  // K_obs = 2.0 / (0.5 * 10) = 0.4 ; K_new = 0.08 + 0.08 = 0.16
  ctrl.updatePhKFactor(6.5f, 6.0f, 2.0f);
  CHECK_NEAR(ctrl.ph_K_, 0.16f, 1e-5);
}

// ---------------------------------------------------------------------------
// calculatePhMixingDuration: 8344.07 ms/L * V + 15814.9 ms, clamped to [30 s, 600 s]
// ---------------------------------------------------------------------------

TEST(ph_mixing, linear_in_tank_volume) {
  ControllerFixture f;
  f.hal.tank_volume_delta = 27.4f;  // production
  CHECK_NEAR(f.ctrl.calculatePhMixingDuration(), 244442, 2);
  f.hal.tank_volume_delta = 10.0f;
  CHECK_NEAR(f.ctrl.calculatePhMixingDuration(), 99255, 2);
  f.hal.tank_volume_delta = 50.0f;
  CHECK_NEAR(f.ctrl.calculatePhMixingDuration(), 433018, 2);
}

TEST(ph_mixing, clamped_to_30s_and_600s) {
  ControllerFixture f;
  f.hal.tank_volume_delta = 0.0f;
  CHECK_EQ(f.ctrl.calculatePhMixingDuration(), 30000u);
  f.hal.tank_volume_delta = 1.7f;  // formula gives 29999.8 -> clamped up
  CHECK_EQ(f.ctrl.calculatePhMixingDuration(), 30000u);
  f.hal.tank_volume_delta = 70.0f;  // formula gives 599899.8: just below the cap
  CHECK_NEAR(f.ctrl.calculatePhMixingDuration(), 599899, 2);
  f.hal.tank_volume_delta = 71.0f;
  CHECK_EQ(f.ctrl.calculatePhMixingDuration(), 600000u);
  f.hal.tank_volume_delta = 500.0f;
  CHECK_EQ(f.ctrl.calculatePhMixingDuration(), 600000u);
}

TEST(ph_mixing, without_hal_assumes_10_liters) {
  plantos_controller::PlantOSController ctrl;
  CHECK_NEAR(ctrl.calculatePhMixingDuration(), 99255, 2);
}

// ---------------------------------------------------------------------------
// calculateRobustPhAverage (trimmed mean over ph_readings_)
// ---------------------------------------------------------------------------

TEST(ph_average, empty_and_single) {
  ControllerFixture f;
  CHECK_EQ(f.ctrl.calculateRobustPhAverage(), 0.0f);
  f.ctrl.ph_readings_ = {6.3f};
  CHECK_EQ(f.ctrl.calculateRobustPhAverage(), 6.3f);
}

TEST(ph_average, two_readings_plain_mean) {
  ControllerFixture f;
  f.ctrl.ph_readings_ = {6.0f, 7.0f};
  CHECK_NEAR(f.ctrl.calculateRobustPhAverage(), 6.5f, 1e-5);
}

TEST(ph_average, three_to_nineteen_readings_drop_one_from_each_end) {
  ControllerFixture f;
  f.ctrl.ph_readings_ = {9.0f, 6.1f, 1.0f};
  CHECK_NEAR(f.ctrl.calculateRobustPhAverage(), 6.1f, 1e-5);  // median
  f.ctrl.ph_readings_ = {6.2f, 1.0f, 6.0f, 9.0f, 6.1f};
  CHECK_NEAR(f.ctrl.calculateRobustPhAverage(), 6.1f, 1e-5);
  // 10 readings: 10 % = 1 from each end
  f.ctrl.ph_readings_ = {0.0f, 6.0f, 6.0f, 6.0f, 6.0f, 6.2f, 6.2f, 6.2f, 6.2f, 14.0f};
  CHECK_NEAR(f.ctrl.calculateRobustPhAverage(), 6.1f, 1e-5);
  // 19 readings: still only 1 from each end (19 / 10 = 1), so a second outlier leaks in
  f.ctrl.ph_readings_.assign(19, 6.0f);
  f.ctrl.ph_readings_[0] = 14.0f;
  f.ctrl.ph_readings_[1] = 14.0f;
  CHECK_NEAR(f.ctrl.calculateRobustPhAverage(), (16 * 6.0f + 14.0f) / 17.0f, 1e-4);
}

TEST(ph_average, twenty_readings_drop_two_from_each_end) {
  ControllerFixture f;
  f.ctrl.ph_readings_.assign(20, 6.0f);
  f.ctrl.ph_readings_[3] = 14.0f;
  f.ctrl.ph_readings_[7] = 13.0f;
  f.ctrl.ph_readings_[11] = 0.0f;
  f.ctrl.ph_readings_[15] = 1.0f;
  CHECK_NEAR(f.ctrl.calculateRobustPhAverage(), 6.0f, 1e-5);
}

TEST(ph_average, does_not_modify_the_buffer) {
  ControllerFixture f;
  f.ctrl.ph_readings_ = {9.0f, 6.1f, 1.0f};
  f.ctrl.calculateRobustPhAverage();
  CHECK_EQ(f.ctrl.ph_readings_[0], 9.0f);
  CHECK_EQ(f.ctrl.ph_readings_.size(), 3u);
}

// ---------------------------------------------------------------------------
// handlePhProcessing: periodic check against the HAL range (plantos_hal ph_min/ph_max)
// ---------------------------------------------------------------------------

TEST(ph_processing, decision_uses_hal_range) {
  ControllerFixture f;  // HAL range 5.5 .. 6.2 as in plantOS.yaml
  auto run = [&](float ph) {
    f.force_state(ControllerState::PH_PROCESSING);
    f.hal.ph = ph;
    f.ctrl.handlePhProcessing();
    return f.ctrl.getCurrentState();
  };
  CHECK_EQ(run(5.5f), ControllerState::IDLE);
  CHECK_EQ(run(6.2f), ControllerState::IDLE);
  CHECK_EQ(run(6.21f), ControllerState::PH_MEASURING);
  CHECK_EQ(std::string(f.psm.getLastEvent().eventID), std::string("PH_CORRECTION"));
  CHECK_EQ(run(5.49f), ControllerState::IDLE);  // too low: no base pump, nothing happens

  f.hal.has_ph = false;
  CHECK_EQ(run(9.0f), ControllerState::IDLE);
}

TEST(ph_processing, range_differs_from_calendar_range) {
  // Day 60 of the calendar allows 6.0 .. 6.4, the HAL range stays 5.5 .. 6.2:
  // pH 6.3 starts a correction cycle here, and PH_CALCULATING then finds it in range.
  ControllerFixture f;
  f.cal.set_current_day(60);
  f.force_state(ControllerState::PH_PROCESSING);
  f.hal.ph = 6.3f;
  f.ctrl.handlePhProcessing();
  CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::PH_MEASURING);

  f.force_state(ControllerState::PH_CALCULATING);
  f.ctrl.ph_current_ = 6.3f;
  f.ctrl.handlePhCalculating();
  CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::IDLE);
}

// ---------------------------------------------------------------------------
// handlePhCalculating: decision against the calendar range, dose -> pump time
// ---------------------------------------------------------------------------

TEST(ph_calculating, high_ph_computes_dose_and_duration) {
  ControllerFixture f;  // day 1: 5.8 .. 6.2 ; AcidPump 2.35 mL/s
  f.ctrl.ph_K_ = 0.07f;
  f.force_state(ControllerState::PH_CALCULATING);
  f.ctrl.ph_current_ = 6.5f;
  f.ctrl.handlePhCalculating();
  CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::PH_INJECTING);
  CHECK_NEAR(f.ctrl.ph_dose_ml_, 0.7480f, 1e-3);
  // 0.7480 mL / 2.35 mL/s = 0.3183 s
  CHECK_NEAR(f.ctrl.ph_dose_duration_ms_, 318, 1);
  CHECK_EQ(f.ctrl.ph_attempt_count_, 1u);
  CHECK_NEAR(f.ctrl.ph_cycle_start_ph_, 6.5f, 1e-6);
}

TEST(ph_calculating, in_range_and_too_low_return_to_idle) {
  ControllerFixture f;
  auto run = [&](float ph) {
    f.force_state(ControllerState::PH_CALCULATING);
    f.ctrl.ph_current_ = ph;
    f.ctrl.handlePhCalculating();
    return f.ctrl.getCurrentState();
  };
  CHECK_EQ(run(5.8f), ControllerState::IDLE);
  CHECK_EQ(run(6.2f), ControllerState::IDLE);
  CHECK_EQ(run(5.7f), ControllerState::IDLE);
  CHECK_EQ(f.ctrl.ph_attempt_count_, 0u);
  CHECK_EQ(f.hal.calls.size(), 0u);
}

TEST(ph_calculating, without_calendar_uses_5_5_to_6_5) {
  ControllerFixture f(false);
  f.ctrl.ph_K_ = 0.07f;
  auto run = [&](float ph) {
    f.force_state(ControllerState::PH_CALCULATING);
    f.ctrl.ph_current_ = ph;
    f.ctrl.handlePhCalculating();
    return f.ctrl.getCurrentState();
  };
  CHECK_EQ(run(6.5f), ControllerState::IDLE);
  CHECK_EQ(run(6.6f), ControllerState::PH_INJECTING);
}

TEST(ph_calculating, stops_after_five_attempts) {
  ControllerFixture f;
  f.ctrl.ph_K_ = 0.07f;
  f.force_state(ControllerState::PH_CALCULATING);
  f.ctrl.ph_current_ = 6.5f;
  f.ctrl.ph_attempt_count_ = 5;
  f.ctrl.handlePhCalculating();
  CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::IDLE);
  CHECK_EQ(f.ctrl.ph_attempt_count_, 5u);
  CHECK(f.ctrl.alerts().isActive("PH_MAX_ATTEMPTS"));
}

TEST(ph_calculating, max_attempts_still_learns_k) {
  // K too low: 5 doses, pH only fell 6.9 -> 6.5. That acid still says how strong it is.
  ControllerFixture f;
  f.ctrl.ph_K_ = 0.07f;
  f.force_state(ControllerState::PH_CALCULATING);
  f.ctrl.ph_current_ = 6.5f;
  f.ctrl.ph_attempt_count_ = 5;
  f.ctrl.ph_cycle_start_ph_ = 6.9f;
  f.ctrl.ph_cycle_total_ml_ = 4.0f;
  f.ctrl.handlePhCalculating();
  // K_obs = 4 / (0.4 * 27.4) = 0.36496 ; K_new = 0.2 * 0.36496 + 0.8 * 0.07 = 0.12899
  CHECK_NEAR(f.ctrl.ph_K_, 0.12899f, 1e-4);
}

TEST(ph_calculating, overshoot_learns_k_and_raises_overdose) {
  // 05.12.2026 replayed: 10 mL in 5.5 L, pH 6.74 -> 5.02, target 5.8-6.2
  ControllerFixture f;
  f.hal.tank_volume_delta = 5.5f;
  f.ctrl.ph_K_ = 1.5f;
  f.force_state(ControllerState::PH_CALCULATING);
  f.ctrl.ph_current_ = 5.02f;
  f.ctrl.ph_attempt_count_ = 1;
  f.ctrl.ph_cycle_start_ph_ = 6.74f;
  f.ctrl.ph_cycle_total_ml_ = 10.0f;
  f.ctrl.handlePhCalculating();
  CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::IDLE);
  CHECK(f.ctrl.alerts().isActive("PH_TOO_LOW"));
  CHECK(f.ctrl.alerts().isActive("PH_OVERDOSE"));
  // overshoot weight 0.5: 0.5 * 1.0571 + 0.5 * 1.5 = 1.2786
  CHECK_NEAR(f.ctrl.ph_K_, 1.2786f, 1e-3);
  CHECK_NEAR(f.psm.loadFloat("PhK", -1.0f), 1.2786f, 1e-3);
}

TEST(ph_calculating, too_low_without_dose_is_no_overdose) {
  ControllerFixture f;
  f.ctrl.ph_K_ = 0.5f;
  f.force_state(ControllerState::PH_CALCULATING);
  f.ctrl.ph_current_ = 5.5f;
  f.ctrl.handlePhCalculating();
  CHECK(f.ctrl.alerts().isActive("PH_TOO_LOW"));
  CHECK(!f.ctrl.alerts().isActive("PH_OVERDOSE"));
  CHECK_EQ(f.ctrl.ph_K_, 0.5f);
}

TEST(ph_live_alerts, good_live_ph_for_10_min_resolves_low_and_critical) {
  ControllerFixture f;  // day 1: target 5.8 .. 6.2
  f.ctrl.alerts().raise("PH_TOO_LOW", "x");
  f.ctrl.alerts().raise("PH_OVERDOSE", "x");
  f.ctrl.alerts().raise("PH_CRITICAL", "x");
  for (int i = 0; i < 9; i++) f.ctrl.checkPhAlertsFromLiveValue(6.6f);
  CHECK(f.ctrl.alerts().isActive("PH_TOO_LOW"));
  CHECK(f.ctrl.alerts().isActive("PH_CRITICAL"));
  f.ctrl.checkPhAlertsFromLiveValue(5.7f);  // below target_min: that streak restarts
  for (int i = 0; i < 9; i++) f.ctrl.checkPhAlertsFromLiveValue(6.6f);
  CHECK(!f.ctrl.alerts().isActive("PH_CRITICAL"));  // 5.0-7.5 held for 10+ checks
  CHECK(f.ctrl.alerts().isActive("PH_TOO_LOW"));
  f.ctrl.checkPhAlertsFromLiveValue(6.6f);
  CHECK(!f.ctrl.alerts().isActive("PH_TOO_LOW"));
  CHECK(!f.ctrl.alerts().isActive("PH_OVERDOSE"));
}

TEST(ph_live_alerts, low_live_ph_keeps_them) {
  ControllerFixture f;
  f.ctrl.alerts().raise("PH_TOO_LOW", "x");
  f.ctrl.alerts().raise("PH_CRITICAL", "x");
  for (int i = 0; i < 30; i++) f.ctrl.checkPhAlertsFromLiveValue(4.8f);
  CHECK(f.ctrl.alerts().isActive("PH_TOO_LOW"));
  CHECK(f.ctrl.alerts().isActive("PH_CRITICAL"));
}

TEST(ph_calculating, learns_k_when_back_in_range_after_dosing) {
  ControllerFixture f;
  f.ctrl.ph_K_ = 0.07f;
  f.force_state(ControllerState::PH_CALCULATING);
  f.ctrl.ph_current_ = 5.9f;
  f.ctrl.ph_attempt_count_ = 1;
  f.ctrl.ph_cycle_start_ph_ = 6.5f;
  f.ctrl.ph_cycle_total_ml_ = 1.5f;
  f.ctrl.handlePhCalculating();
  CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::IDLE);
  CHECK_NEAR(f.ctrl.ph_K_, 0.074248f, 1e-5);  // same numbers as ph_k_factor.ema_update_*
}

// ---------------------------------------------------------------------------
// PH_MEASURING after a dose: measure until settled (05.12.2026, Mutter, no air pump)
// ---------------------------------------------------------------------------

namespace {
// Influx 05.12.2026 18:50-18:59 after 2.22 mL in 5.5 L, minute means, linearly interpolated;
// t = seconds since PH_MEASURING started (123 s after the dose).
float plume_curve(float t_s) {
  static const float T[] = {0, 60, 120, 180, 240, 300, 360, 420, 480, 600, 900, 1200};
  static const float P[] = {5.71f, 5.75f, 5.89f, 5.97f, 6.02f, 6.06f, 6.09f, 6.12f, 6.15f, 6.19f, 6.22f, 6.23f};
  for (int i = 1; i < 12; i++)
    if (t_s <= T[i]) return P[i - 1] + (P[i] - P[i - 1]) * (t_s - T[i - 1]) / (T[i] - T[i - 1]);
  return P[11];
}
void run_measuring(ControllerFixture &f, const std::function<float(float)> &ph_at, uint32_t max_ms) {
  f.force_state(ControllerState::PH_MEASURING);
  uint32_t start = esphome::millis();
  while (f.ctrl.getCurrentState() == ControllerState::PH_MEASURING && esphome::millis() - start < max_ms) {
    f.hal.ph = ph_at((esphome::millis() - start) / 1000.0f);
    f.ctrl.handlePhMeasuring();
    host::advance_millis(250);
  }
}
}  // namespace

TEST(dosing_math, drift_per_min) {
  std::vector<float> r(12, 6.0f);
  CHECK_NEAR(plantos_controller::dosing_math::driftPerMin(r, 6, 5.0f), 0.0f, 1e-6);
  for (int i = 6; i < 12; i++) r[i] = 6.03f;  // last 30 s 0.03 above the 30 s before
  CHECK_NEAR(plantos_controller::dosing_math::driftPerMin(r, 6, 5.0f), 0.06f, 1e-4);  // 0.03 per half minute
  CHECK_EQ(plantos_controller::dosing_math::driftPerMin(std::vector<float>(11, 6.0f), 6, 5.0f), -1.0f);
  CHECK_NEAR(plantos_controller::dosing_math::robustAverageLast({1.0f, 1.0f, 6.0f, 6.1f, 6.2f}, 3), 6.1f, 1e-5);
}

TEST(ph_measuring, after_dose_waits_until_settled_2026_12_05) {
  ControllerFixture f;
  f.hal.tank_volume_delta = 5.5f;
  f.ctrl.ph_K_ = 0.9f;
  f.ctrl.ph_attempt_count_ = 1;
  f.ctrl.ph_cycle_start_ph_ = 6.60f;
  f.ctrl.ph_cycle_total_ml_ = 2.22f;
  run_measuring(f, plume_curve, 2400000);
  CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::PH_CALCULATING);
  // Old code: 5.72 after 30 s -> false PH_OVERDOSE, K 0.90 -> 0.68. Now it waits for the settled tank.
  CHECK(f.ctrl.ph_current_ > 6.15f);  // 6.19 after ~10 min; the tank ends at ~6.23
  CHECK(!f.ctrl.ph_cycle_unstable_);
  f.ctrl.handlePhCalculating();
  CHECK(!f.ctrl.alerts().isActive("PH_OVERDOSE"));
  CHECK(!f.ctrl.alerts().isActive("PH_CRITICAL"));
}

TEST(ph_measuring, first_measurement_stays_30_s) {
  ControllerFixture f;
  uint32_t start = esphome::millis();
  run_measuring(f, [](float t) { return 6.6f - 0.01f * t; }, 600000);  // drifting, but no dose yet
  CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::PH_CALCULATING);
  CHECK(esphome::millis() - start <= 31000);
}

TEST(ph_measuring, never_settles_uses_last_window_and_learns_nothing) {
  ControllerFixture f;
  f.ctrl.ph_K_ = 0.9f;
  f.ctrl.ph_attempt_count_ = 1;
  f.ctrl.ph_cycle_start_ph_ = 7.0f;
  f.ctrl.ph_cycle_total_ml_ = 2.0f;
  uint32_t start = esphome::millis();
  run_measuring(f, [](float t) { return 6.9f - 0.0015f * t; }, 2400000);  // 0.09 pH/min, for ever
  CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::PH_CALCULATING);
  CHECK(esphome::millis() - start >= 1800000);
  CHECK(esphome::millis() - start < 1801000);
  CHECK(f.ctrl.ph_cycle_unstable_);
  CHECK_NEAR(f.ctrl.ph_current_, 6.9f - 0.0015f * 1785.0f, 0.02);
  f.ctrl.updatePhKFactor(7.0f, f.ctrl.ph_current_, 2.0f);
  CHECK_EQ(f.ctrl.ph_K_, 0.9f);
}

TEST(ph_measuring, critical_is_judged_on_the_measured_value) {
  ControllerFixture f;
  f.ctrl.ph_attempt_count_ = 1;
  // plume reads 4.4 for the first minute, the tank settles at 6.0
  run_measuring(f, [](float t) { return t < 60 ? 4.4f : 6.0f; }, 600000);
  CHECK(!f.ctrl.alerts().isActive("PH_CRITICAL"));
  CHECK_NEAR(f.ctrl.ph_current_, 6.0f, 1e-4);

  ControllerFixture g;
  run_measuring(g, [](float) { return 4.8f; }, 600000);
  CHECK(g.ctrl.alerts().isActive("PH_CRITICAL"));
}
