// Acid leak detection: components/plantos_controller/acid_leak.h (trend) and
// PlantOSController::updateAcidLeakCheck() (health_checks.cpp).
#include "minitest.h"
#include "fixture.h"

#include <cmath>

using plantos_controller::ControllerState;
namespace al = plantos_controller::acid_leak;

namespace {
// Deterministic "noise" of +-0.01 pH, like the EZO probe.
float wiggle(int minute) { return 0.01f * std::sin(minute * 1.7f); }

// Feed minutes [from, to) of a linear trend into a window.
void feed(al::Window &w, int from, int to, float start_ph, float slope_ph_h) {
  for (int m = from; m < to; m++) w.add(1000 + m * 60, start_ph + slope_ph_h * m / 60.0f + wiggle(m));
}
}  // namespace

TEST(acid_leak_trend, too_short_is_not_judged) {
  al::Window w;
  feed(w, 0, 3 * 60, 6.1f, -0.05f);  // 3 h only
  CHECK(!w.trend().valid);
  CHECK(!w.trend().leak());
}

TEST(acid_leak_trend, slow_fall_is_a_leak) {
  al::Window w;
  feed(w, 0, 6 * 60, 6.1f, -0.02f);  // 0.12 pH in 6 h
  al::Trend t = w.trend();
  CHECK(t.valid);
  CHECK_NEAR(t.slope_ph_h, -0.02f, 0.003f);
  CHECK(t.drop() > 0.09f);
  CHECK(t.r2 > 0.9f);
  CHECK(t.leak());
  CHECK(!t.clear());
}

TEST(acid_leak_trend, lower_edge_needs_the_full_drop) {
  al::Window w;
  feed(w, 0, 4 * 60 + 30, 6.1f, -0.016f);  // 4.5 h: ~0.068 pH fall along the fit, below 0.08
  CHECK(!w.trend().leak());
  feed(w, 4 * 60 + 30, 6 * 60 + 30, 6.1f, -0.016f);  // 6.5 h -> window holds 6 h: ~0.092
  CHECK(w.trend().leak());
}

TEST(acid_leak_trend, slow_natural_dip_of_0_01_per_hour_is_no_leak) {
  al::Window w;
  feed(w, 0, 6 * 60, 7.1f, -0.01f);
  CHECK(!w.trend().leak());
}

TEST(acid_leak_trend, normal_rise_and_flat_are_no_leak) {
  al::Window up;
  feed(up, 0, 6 * 60, 5.9f, +0.03f);
  CHECK(!up.trend().leak());
  CHECK(up.trend().clear());
  al::Window flat;
  feed(flat, 0, 6 * 60, 6.0f, 0.0f);
  CHECK(!flat.trend().leak());
  CHECK(flat.trend().clear());
}

TEST(acid_leak_trend, single_step_is_not_a_steady_fall) {
  // pH steps down 0.05 once (probe hiccup, temperature), flat before and after. A line through it
  // falls 0.012 pH/h with R^2 ~0.75, but each half is flat: no leak.
  al::Window w;
  for (int m = 0; m < 6 * 60; m++) w.add(1000 + m * 60, (m < 3 * 60 ? 6.05f : 6.0f) + wiggle(m));
  CHECK(!w.trend().leak());
}

TEST(acid_leak_trend, gap_of_an_hour_starts_over) {
  al::Window w;
  feed(w, 0, 5 * 60, 6.1f, -0.03f);
  CHECK(w.trend().valid);
  w.add(1000 + 5 * 60 * 60 + 61 * 60, 6.0f);
  CHECK(!w.trend().valid);
  CHECK_EQ(w.trend().buckets, 0);
}

TEST(acid_leak_trend, window_keeps_the_last_6_hours) {
  al::Window w;
  feed(w, 0, 6 * 60, 6.1f, -0.03f);     // falling (leak)
  feed(w, 6 * 60, 12 * 60, 5.92f, 0.0f);  // then flat for 6 h: the fall has left the window
  CHECK_EQ(w.trend().buckets, al::MAX_BUCKETS);
  CHECK(!w.trend().leak());
  CHECK(w.trend().clear());
}

// ---------------------------------------------------------------------------
// Controller: once a minute, IDLE/NIGHT only, reset by any tank actuator ON
// ---------------------------------------------------------------------------

namespace {
// Run the controller's minute tick for `minutes` with a linear live pH.
void run_minutes(ControllerFixture &f, int minutes, float start_ph, float slope_ph_h) {
  for (int m = 0; m < minutes; m++) {
    host::advance_millis(60000);
    f.hal.ph = start_ph + slope_ph_h * m / 60.0f + wiggle(m);
    f.ctrl.updateAcidLeakCheck();
  }
}
}  // namespace

TEST(acid_leak_ctrl, steady_fall_in_idle_raises_and_rise_resolves) {
  ControllerFixture f;
  f.force_state(ControllerState::IDLE);
  run_minutes(f, 4 * 60, 6.1f, -0.03f);
  CHECK(!f.ctrl.alerts().isActive("ACID_LEAK"));  // < 4 h of closed buckets
  run_minutes(f, 60, 5.98f, -0.03f);
  CHECK(f.ctrl.alerts().isActive("ACID_LEAK"));
  run_minutes(f, 7 * 60, 5.95f, +0.01f);  // hose emptied: the window fills with a rise
  CHECK(!f.ctrl.alerts().isActive("ACID_LEAK"));
}

TEST(acid_leak_ctrl, night_counts_too) {
  ControllerFixture f;
  f.force_state(ControllerState::NIGHT);
  run_minutes(f, 6 * 60, 6.1f, -0.03f);
  CHECK(f.ctrl.alerts().isActive("ACID_LEAK"));
}

TEST(acid_leak_ctrl, any_tank_actuator_on_starts_over) {
  ControllerFixture f;
  f.force_state(ControllerState::IDLE);
  run_minutes(f, 3 * 60, 6.1f, -0.03f);
  // A 2 s acid dose between two ticks: the gate counts the ON
  f.gate.executeCommand("AcidPump", true, 2);
  f.gate.executeCommand("AcidPump", false, 0);
  run_minutes(f, 3 * 60, 6.0f, -0.03f);  // 6 h total, but only 3 h since the dose
  CHECK(!f.ctrl.alerts().isActive("ACID_LEAK"));
  // The air pump does not touch the pH: no reset
  f.gate.executeCommand("AirPump", true, 0);
  run_minutes(f, 2 * 60, 5.91f, -0.03f);
  CHECK(f.ctrl.alerts().isActive("ACID_LEAK"));
}

TEST(acid_leak_ctrl, operations_are_skipped_not_reset) {
  // The 2-hourly pH check leaves IDLE for a minute without dosing: the window survives it.
  ControllerFixture f;
  f.force_state(ControllerState::IDLE);
  run_minutes(f, 3 * 60, 6.1f, -0.03f);
  f.force_state(ControllerState::PH_MEASURING);
  run_minutes(f, 2, 6.01f, -0.03f);
  f.force_state(ControllerState::IDLE);
  run_minutes(f, 3 * 60, 6.0f, -0.03f);
  CHECK(f.ctrl.alerts().isActive("ACID_LEAK"));
}

TEST(acid_leak_ctrl, calibration_and_preset_switch_start_over) {
  ControllerFixture f;
  f.force_state(ControllerState::IDLE);
  run_minutes(f, 3 * 60 + 30, 6.1f, -0.03f);
  CHECK(!f.ctrl.alerts().isActive("ACID_LEAK"));
  f.force_state(ControllerState::PH_CALIBRATING);
  run_minutes(f, 1, 6.0f, 0.0f);
  f.force_state(ControllerState::IDLE);
  run_minutes(f, 2 * 60, 6.0f, -0.03f);
  CHECK(!f.ctrl.alerts().isActive("ACID_LEAK"));

  f.ctrl.resetTankState();  // preset switch
  run_minutes(f, 3 * 60, 5.9f, -0.03f);
  CHECK(!f.ctrl.alerts().isActive("ACID_LEAK"));
}
