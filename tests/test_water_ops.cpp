// Water operations: WATER_FILLING, WATER_EMPTYING, FEED_FILLING driven tick by tick.
// Real code under test: handleWaterFilling, handleWaterEmptying, handleFeedFilling (water_ops.cpp).
#include "minitest.h"
#include "fixture.h"

using plantos_controller::ControllerState;

static bool has_active_alert(ControllerFixture &f, const std::string &type) {
  for (auto &a : f.ctrl.alerts().active())
    if (a.type == type) return true;
  return false;
}

static void tick(ControllerFixture &f, ControllerState s, uint32_t ms = 100) {
  host::advance_millis(ms);
  switch (s) {
    case ControllerState::WATER_FILLING: f.ctrl.handleWaterFilling(); break;
    case ControllerState::WATER_EMPTYING: f.ctrl.handleWaterEmptying(); break;
    case ControllerState::FEED_FILLING: f.ctrl.handleFeedFilling(); break;
    default: break;
  }
}

// Runs the handler of state s every 100 ms until the state changes or max_ms passed.
static void run_while(ControllerFixture &f, ControllerState s, uint32_t max_ms) {
  uint32_t start = esphome::millis();
  while (f.ctrl.getCurrentState() == s && esphome::millis() - start < max_ms) tick(f, s);
}

static void enter(ControllerFixture &f, ControllerState s) {
  host::set_millis(1000);
  f.force_state(s);
  switch (s) {
    case ControllerState::WATER_FILLING: f.ctrl.handleWaterFilling(); break;
    case ControllerState::WATER_EMPTYING: f.ctrl.handleWaterEmptying(); break;
    case ControllerState::FEED_FILLING: f.ctrl.handleFeedFilling(); break;
    default: break;
  }
}

static bool event_cleared(ControllerFixture &f) {
  return !f.psm.hasEvent() || std::string(f.psm.getLastEvent().eventID).empty();
}

// ---------------------------------------------------------------------------
// WATER_FILLING
// ---------------------------------------------------------------------------

// Guarded fill limits with the fixture values (delta 27.4 L, total 47.5 L, valve 100 mL/s, margin 10 %):
//   BELOW_EMPTY  20 % of 47.5 L = 9.5 L  -> 104.5 s
//   EMPTY_TO_LOW 47.5-27.4 = 20.1 L     -> 221.1 s
//   LOW_TO_HIGH  27.4 L                 -> 301.4 s
//   TOP_UP       15 % of 27.4 L = 4.11 L ->  41.1 s (no margin, no fault)
static constexpr uint32_t BELOW_EMPTY_MS = 104500, EMPTY_TO_LOW_MS = 221100, LOW_TO_HIGH_MS = 301400,
                          TOP_UP_MS = 41100;

static bool latched(ControllerFixture &f) { return f.ctrl.isWaterLevelFaultLatched(); }

TEST(water_filling, opens_valve_and_closes_on_high_then_queues_ec_and_ph) {
  ControllerFixture f;
  f.psm.logEvent("WATER_FILL", 0);
  f.ctrl.auto_ph_correction_pending_ = true;
  f.ctrl.ec_attempt_count_ = 2;
  f.hal.level_empty = true;  // auto-fill level: H/L/E=001
  enter(f, ControllerState::WATER_FILLING);
  CHECK(f.hal.getValveState("WaterValve"));
  CHECK(f.gate.getState("WaterValve"));
  run_while(f, ControllerState::WATER_FILLING, 5000);
  CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::WATER_FILLING);  // still filling
  f.hal.level_low = true;
  tick(f, ControllerState::WATER_FILLING);
  f.hal.level_high = true;
  tick(f, ControllerState::WATER_FILLING);
  CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::IDLE);
  CHECK(!f.hal.getValveState("WaterValve"));
  CHECK(f.ctrl.auto_ec_check_pending_);
  CHECK(f.ctrl.auto_ph_correction_pending_);
  CHECK(f.ctrl.ph_post_fill_stabilize_);
  CHECK_EQ((int)f.ctrl.ec_attempt_count_, 0);
  CHECK(event_cleared(f));
  CHECK(!latched(f));
  CHECK_EQ(f.ctrl.waterLevelFaultText(), std::string("OK"));
}

TEST(water_filling, low_sensor_missing_latches_after_the_empty_to_low_segment) {
  ControllerFixture f;
  f.ctrl.auto_ph_correction_pending_ = true;
  f.hal.level_empty = true;
  enter(f, ControllerState::WATER_FILLING);
  run_while(f, ControllerState::WATER_FILLING, EMPTY_TO_LOW_MS - 200);
  CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::WATER_FILLING);
  run_while(f, ControllerState::WATER_FILLING, 1000);
  CHECK_EQ(esphome::millis(), 1000u + EMPTY_TO_LOW_MS);
  CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::IDLE);
  CHECK(!f.hal.getValveState("WaterValve"));
  CHECK(latched(f));
  CHECK(has_active_alert(f, "HARDWARE_WATER_SENSOR_LOW"));
  CHECK(has_active_alert(f, "WATER_LEVEL_FAULT_LATCHED"));
  CHECK(f.psm.loadState("WlFault", false));
  // no EC / pH follow-up on an unknown level
  CHECK(!f.ctrl.auto_ec_check_pending_);
  CHECK(!f.ctrl.auto_ph_correction_pending_);
}

TEST(water_filling, low_crossing_restarts_the_timer_and_a_detached_high_latches) {
  ControllerFixture f;
  f.hal.level_empty = true;
  enter(f, ControllerState::WATER_FILLING);
  run_while(f, ControllerState::WATER_FILLING, 200000);  // 200 s to LOW (inside the 221 s limit)
  f.hal.level_low = true;
  tick(f, ControllerState::WATER_FILLING);
  const uint32_t low_at = esphome::millis();
  // HIGH never comes: the LOW->HIGH segment (delta + 10 %) ends the fill, not 600 s
  run_while(f, ControllerState::WATER_FILLING, LOW_TO_HIGH_MS + 1000);
  CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::IDLE);
  CHECK_EQ(esphome::millis() - low_at, LOW_TO_HIGH_MS);
  CHECK(!f.hal.getValveState("WaterValve"));
  CHECK(latched(f));
  CHECK(has_active_alert(f, "HARDWARE_WATER_SENSOR_HIGH"));
}

TEST(water_filling, drained_tank_must_reach_empty_within_its_segment) {
  ControllerFixture f;  // H/L/E=000
  enter(f, ControllerState::WATER_FILLING);
  CHECK(f.hal.getValveState("WaterValve"));  // path 104+221+301 s > 600 s: clamped to the gate max
  run_while(f, ControllerState::WATER_FILLING, BELOW_EMPTY_MS + 1000);
  CHECK_EQ(esphome::millis(), 1000u + BELOW_EMPTY_MS);
  CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::IDLE);
  CHECK(has_active_alert(f, "HARDWARE_WATER_SENSOR_EMPTY"));
  CHECK(latched(f));
}

TEST(water_filling, top_up_inside_the_normal_band_is_capped_without_fault) {
  ControllerFixture f;
  f.hal.level_empty = true;
  f.hal.level_low = true;  // H/L/E=011: level somewhere between LOW and HIGH
  enter(f, ControllerState::WATER_FILLING);
  CHECK(f.hal.getValveState("WaterValve"));
  run_while(f, ControllerState::WATER_FILLING, TOP_UP_MS + 1000);
  CHECK_EQ(esphome::millis(), 1000u + TOP_UP_MS);
  CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::IDLE);
  CHECK(!f.hal.getValveState("WaterValve"));
  CHECK(!latched(f));
  CHECK(f.ctrl.auto_ec_check_pending_);  // water was added
}

TEST(water_filling, high_with_low_still_off_closes_and_latches) {
  ControllerFixture f;
  f.hal.level_empty = true;
  enter(f, ControllerState::WATER_FILLING);
  tick(f, ControllerState::WATER_FILLING);
  f.hal.level_high = true;  // LOW never switched on: LOW sensor detached
  tick(f, ControllerState::WATER_FILLING);
  CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::IDLE);
  CHECK(!f.hal.getValveState("WaterValve"));
  CHECK(latched(f));
  CHECK(has_active_alert(f, "HARDWARE_WATER_SENSOR_LOW"));
}

TEST(water_filling, impossible_level_at_entry_refuses_and_latches) {
  ControllerFixture f;
  f.hal.level_low = true;  // LOW on, EMPTY off
  enter(f, ControllerState::WATER_FILLING);
  CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::IDLE);
  CHECK_EQ(f.hal.count("valve", "WaterValve", true), 0);
  CHECK(latched(f));
  CHECK(has_active_alert(f, "WATER_LEVEL_IMPLAUSIBLE"));
}

TEST(water_filling, already_full_does_nothing) {
  ControllerFixture f;
  f.ctrl.auto_ph_correction_pending_ = true;
  f.hal.level_empty = f.hal.level_low = f.hal.level_high = true;
  enter(f, ControllerState::WATER_FILLING);
  CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::IDLE);
  CHECK_EQ(f.hal.count("valve", "WaterValve", true), 0);
  CHECK(!latched(f));
  CHECK(!f.ctrl.auto_ph_correction_pending_);
}

TEST(water_filling, latch_blocks_every_fill_until_reset_and_survives_reboot) {
  {
    ControllerFixture f;
    f.hal.level_empty = true;
    enter(f, ControllerState::WATER_FILLING);
    run_while(f, ControllerState::WATER_FILLING, EMPTY_TO_LOW_MS + 1000);
    CHECK(latched(f));
  }
  ControllerFixture f;  // reboot on the same NVS
  f.ctrl.setup();
  CHECK(latched(f));
  CHECK(f.ctrl.waterLevelFaultText().rfind("LATCHED: ", 0) == 0);
  f.hal.level_empty = true;
  f.force_state(ControllerState::IDLE);
  f.ctrl.startFillTank();
  CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::IDLE);
  CHECK(f.ctrl.lastRefusalText().find("water level fault latched") != std::string::npos);
  f.ctrl.startFeed();
  CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::IDLE);
  f.ctrl.startReservoirChange();
  CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::IDLE);
  // automatic triggers stay off and keep the alert up
  f.ctrl.auto_fill_enabled_ = true;
  CHECK(!f.ctrl.checkAutoTriggers());
  CHECK(has_active_alert(f, "WATER_LEVEL_FAULT_LATCHED"));
  CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::IDLE);
  // reset by the operator
  f.ctrl.resetWaterLevelFault();
  CHECK(!latched(f));
  CHECK(!f.psm.loadState("WlFault", true));
  CHECK(!has_active_alert(f, "WATER_LEVEL_FAULT_LATCHED"));
  f.ctrl.startFillTank();
  CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::WATER_FILLING);
}

TEST(water_filling, sensors_lost_mid_fill_close_valve_and_abort) {
  ControllerFixture f;
  f.ctrl.auto_ph_correction_pending_ = true;
  enter(f, ControllerState::WATER_FILLING);
  tick(f, ControllerState::WATER_FILLING);
  f.hal.has_level_sensors = false;
  tick(f, ControllerState::WATER_FILLING);
  CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::IDLE);
  CHECK(!f.hal.getValveState("WaterValve"));
  CHECK(!f.ctrl.auto_ph_correction_pending_);
  CHECK(!f.ctrl.auto_ec_check_pending_);
}

TEST(water_filling, no_sensors_at_entry_refuses_with_alert) {
  ControllerFixture f;
  f.ctrl.auto_ph_correction_pending_ = true;
  f.hal.has_level_sensors = false;
  enter(f, ControllerState::WATER_FILLING);
  CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::IDLE);
  CHECK(!f.hal.getValveState("WaterValve"));
  CHECK(has_active_alert(f, "HARDWARE_WATER_SENSORS_MISSING"));
  CHECK(!f.ctrl.auto_ph_correction_pending_);
}

TEST(water_filling, gate_rejection_aborts_with_alert) {
  ControllerFixture f;
  f.hal.level_empty = true;
  f.gate.setActuatorBlocked("WaterValve", true);  // the request is clamped to the max, so block it
  enter(f, ControllerState::WATER_FILLING);
  CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::IDLE);
  CHECK(!f.hal.getValveState("WaterValve"));
  CHECK(has_active_alert(f, "PUMP_REJECTION_WATER_VALVE"));
  // the next fill opens the valve again
  f.gate.setActuatorBlocked("WaterValve", false);
  enter(f, ControllerState::WATER_FILLING);
  CHECK(f.hal.getValveState("WaterValve"));
  f.hal.level_low = true;
  f.hal.level_high = true;
  tick(f, ControllerState::WATER_FILLING);
  CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::IDLE);
  CHECK(!has_active_alert(f, "PUMP_REJECTION_WATER_VALVE"));
}

// ---------------------------------------------------------------------------
// WATER_EMPTYING
// ---------------------------------------------------------------------------

TEST(water_emptying, drains_until_empty_clears) {
  for (bool pending : {false, true}) {
    ControllerFixture f;
    f.hal.level_empty = true;
    f.ctrl.auto_ph_correction_pending_ = pending;
    enter(f, ControllerState::WATER_EMPTYING);
    CHECK(f.hal.getPumpState("WastewaterPump"));
    run_while(f, ControllerState::WATER_EMPTYING, 10000);
    CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::WATER_EMPTYING);
    f.hal.level_empty = false;
    tick(f, ControllerState::WATER_EMPTYING);
    CHECK_EQ(f.ctrl.getCurrentState(), pending ? ControllerState::FEED_FILLING : ControllerState::IDLE);
    CHECK(!f.hal.getPumpState("WastewaterPump"));
    CHECK(event_cleared(f));
  }
}

TEST(water_emptying, already_empty_at_entry) {
  for (bool pending : {false, true}) {
    ControllerFixture f;
    f.hal.level_empty = false;
    f.ctrl.auto_ph_correction_pending_ = pending;
    enter(f, ControllerState::WATER_EMPTYING);
    CHECK_EQ(f.ctrl.getCurrentState(), pending ? ControllerState::FEED_FILLING : ControllerState::IDLE);
    CHECK(!f.hal.getPumpState("WastewaterPump"));
    CHECK_EQ(f.hal.count("pump", "WastewaterPump", true), 0);
  }
}

TEST(water_emptying, timeout_after_300_s) {
  for (bool sensors : {true, false}) {
    for (bool pending : {false, true}) {
      ControllerFixture f;
      f.hal.level_empty = true;
      f.hal.has_level_sensors = sensors;
      f.ctrl.auto_ph_correction_pending_ = pending;
      enter(f, ControllerState::WATER_EMPTYING);
      run_while(f, ControllerState::WATER_EMPTYING, 299800);
      CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::WATER_EMPTYING);
      run_while(f, ControllerState::WATER_EMPTYING, 1000);
      CHECK_EQ(esphome::millis(), 301000u);
      CHECK_EQ(f.ctrl.getCurrentState(), pending ? ControllerState::FEED_FILLING : ControllerState::IDLE);
      CHECK(!f.hal.getPumpState("WastewaterPump"));
      CHECK_EQ(has_active_alert(f, "HARDWARE_WATER_SENSOR_EMPTY"), sensors);
    }
  }
}

TEST(water_emptying, shelly_disabled_mid_drain_aborts) {
  ControllerFixture f;
  f.hal.level_empty = true;
  f.ctrl.auto_ph_correction_pending_ = true;
  enter(f, ControllerState::WATER_EMPTYING);
  tick(f, ControllerState::WATER_EMPTYING);
  f.hal.shelly_enabled = false;
  tick(f, ControllerState::WATER_EMPTYING);
  CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::IDLE);
  CHECK(!f.hal.getPumpState("WastewaterPump"));
  CHECK(!f.ctrl.auto_ph_correction_pending_);
  // next drain starts the pump again
  f.hal.shelly_enabled = true;
  enter(f, ControllerState::WATER_EMPTYING);
  CHECK(f.hal.getPumpState("WastewaterPump"));
  f.hal.level_empty = false;
  tick(f, ControllerState::WATER_EMPTYING);
  CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::IDLE);
}

TEST(water_emptying, gate_rejection_aborts_reservoir_change) {
  ControllerFixture f;
  f.hal.level_empty = true;
  f.ctrl.auto_ph_correction_pending_ = true;
  f.gate.setMaxDuration("WastewaterPump", 100);  // 300 s request > 100 s max
  enter(f, ControllerState::WATER_EMPTYING);
  CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::IDLE);
  CHECK(!f.ctrl.auto_ph_correction_pending_);
  CHECK(has_active_alert(f, "PUMP_REJECTION_WASTEWATER"));
}

// ---------------------------------------------------------------------------
// FEED_FILLING
// ---------------------------------------------------------------------------

TEST(feed_filling, fills_until_high_then_feeds) {
  ControllerFixture f;
  f.ctrl.auto_ph_correction_pending_ = true;
  enter(f, ControllerState::FEED_FILLING);
  CHECK(f.hal.getValveState("WaterValve"));
  run_while(f, ControllerState::FEED_FILLING, 5000);
  f.hal.level_empty = true;
  tick(f, ControllerState::FEED_FILLING);
  f.hal.level_low = true;
  tick(f, ControllerState::FEED_FILLING);
  CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::FEED_FILLING);
  f.hal.level_high = true;  // HIGH alone ends the fill
  tick(f, ControllerState::FEED_FILLING);
  CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::FEEDING);
  CHECK(!f.hal.getValveState("WaterValve"));
  CHECK(f.ctrl.auto_ph_correction_pending_);
  CHECK(!f.ctrl.isWaterLevelFaultLatched());
}

TEST(feed_filling, high_with_low_detached_stops_the_fill_and_still_feeds) {
  // was: HIGH alone not enough, the valve ran on until the timeout (~9.5 L over HIGH)
  ControllerFixture f;
  f.ctrl.auto_ph_correction_pending_ = true;
  enter(f, ControllerState::FEED_FILLING);
  f.hal.level_empty = true;
  tick(f, ControllerState::FEED_FILLING);
  f.hal.level_high = true;
  tick(f, ControllerState::FEED_FILLING);
  CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::FEEDING);  // tank is full, volume known
  CHECK(!f.hal.getValveState("WaterValve"));
  CHECK(f.ctrl.isWaterLevelFaultLatched());
  CHECK(has_active_alert(f, "HARDWARE_WATER_SENSOR_LOW"));
}

TEST(feed_filling, segment_timeout_aborts_without_dosing) {
  // was: after the timeout it went on to FEEDING and dosed into an unknown volume
  for (bool reservoir : {false, true}) {
    ControllerFixture f;
    f.ctrl.is_reservoir_change_ = reservoir;
    f.ctrl.auto_ph_correction_pending_ = true;
    enter(f, ControllerState::FEED_FILLING);
    f.hal.level_empty = true;
    tick(f, ControllerState::FEED_FILLING);
    f.hal.level_low = true;
    tick(f, ControllerState::FEED_FILLING);
    const uint32_t low_at = esphome::millis();
    run_while(f, ControllerState::FEED_FILLING, LOW_TO_HIGH_MS + 1000);
    CHECK_EQ(esphome::millis() - low_at, LOW_TO_HIGH_MS);
    CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::IDLE);
    CHECK(!f.hal.getValveState("WaterValve"));
    CHECK(!f.ctrl.auto_ph_correction_pending_);
    CHECK(f.ctrl.isWaterLevelFaultLatched());
    CHECK(has_active_alert(f, "HARDWARE_WATER_SENSOR_HIGH"));
  }
}

TEST(feed_filling, fresh_fill_starts_at_the_auto_feed_level_reservoir_change_needs_a_drained_tank) {
  // was: all 3 sensors had to be off, so the daily auto-feed (H/L/E=001) always aborted here
  {
    ControllerFixture f;
    f.ctrl.auto_ph_correction_pending_ = true;
    f.hal.level_empty = true;
    enter(f, ControllerState::FEED_FILLING);
    CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::FEED_FILLING);
    CHECK(f.hal.getValveState("WaterValve"));
    CHECK(f.ctrl.fill_segment_ == plantos_controller::PlantOSController::FillSegment::EMPTY_TO_LOW);
  }
  {
    ControllerFixture f;
    f.ctrl.is_reservoir_change_ = true;  // a drain that ended by timeout leaves EMPTY on
    f.ctrl.auto_ph_correction_pending_ = true;
    f.hal.level_empty = true;
    enter(f, ControllerState::FEED_FILLING);
    CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::IDLE);
    CHECK(!f.ctrl.auto_ph_correction_pending_);
    CHECK_EQ(f.hal.count("valve", "WaterValve", true), 0);
  }
}

TEST(feed_filling, auto_feed_at_level_low_fills_and_doses) {
  ControllerFixture f;
  f.ctrl.auto_feeding_enabled_ = true;
  f.set_time(2026, 12, 24, 12, 0);
  f.hal.level_empty = true;  // H/L/E=001
  host::set_millis(1000);
  f.force_state(ControllerState::IDLE);
  CHECK(f.ctrl.checkAutoTriggers());
  CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::FEED_FILLING);
  tick(f, ControllerState::FEED_FILLING);
  CHECK(f.hal.getValveState("WaterValve"));
  f.hal.level_low = true;
  tick(f, ControllerState::FEED_FILLING);
  f.hal.level_high = true;
  tick(f, ControllerState::FEED_FILLING);
  CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::FEEDING);
  CHECK(!f.ctrl.isWaterLevelFaultLatched());
}

TEST(feed_filling, refuses_tank_that_is_not_empty_or_without_sensors) {
  {
    ControllerFixture f;
    f.ctrl.auto_ph_correction_pending_ = true;
    f.hal.level_empty = true;
    f.hal.level_low = true;  // above LOW: not a fresh fill
    enter(f, ControllerState::FEED_FILLING);
    CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::IDLE);
    CHECK(!f.ctrl.auto_ph_correction_pending_);
    CHECK_EQ(f.hal.count("valve", "WaterValve", true), 0);
  }
  {
    ControllerFixture f;
    f.ctrl.auto_ph_correction_pending_ = true;
    f.hal.has_level_sensors = false;
    enter(f, ControllerState::FEED_FILLING);
    CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::IDLE);
    CHECK(!f.ctrl.auto_ph_correction_pending_);
    CHECK(has_active_alert(f, "HARDWARE_WATER_SENSORS_MISSING"));
  }
  {
    ControllerFixture f;
    f.ctrl.auto_ph_correction_pending_ = true;
    f.gate.setActuatorBlocked("WaterValve", true);
    enter(f, ControllerState::FEED_FILLING);
    CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::IDLE);
    CHECK(!f.ctrl.auto_ph_correction_pending_);
  }
}

// ---------------------------------------------------------------------------
// Entry action: runs once per entry, independent of when the first tick comes
// ---------------------------------------------------------------------------

TEST(water_filling, first_tick_late_after_transition_still_opens_valve) {
  ControllerFixture f;
  host::set_millis(1000);
  f.force_state(ControllerState::IDLE);
  f.ctrl.startFillTank();
  CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::WATER_FILLING);
  tick(f, ControllerState::WATER_FILLING, 250);  // first handler call 250 ms after the transition
  CHECK(f.hal.getValveState("WaterValve"));
  f.hal.level_empty = f.hal.level_low = f.hal.level_high = true;
  tick(f, ControllerState::WATER_FILLING);
  CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::IDLE);
  CHECK(!has_active_alert(f, "HARDWARE_WATER_SENSOR_HIGH"));
  CHECK(!f.ctrl.isWaterLevelFaultLatched());
}

TEST(water_filling, fill_cut_by_emergency_stop_opens_again_next_time) {
  ControllerFixture f;
  host::set_millis(1000);
  f.force_state(ControllerState::IDLE);
  f.ctrl.startFillTank();
  tick(f, ControllerState::WATER_FILLING, 10);
  CHECK(f.hal.getValveState("WaterValve"));
  f.ctrl.emergencyStop();
  CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::SHUTDOWN);
  CHECK(!f.hal.getValveState("WaterValve"));
  host::advance_millis(5000);
  f.ctrl.setToIdle();
  CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::IDLE);
  host::advance_millis(5000);
  f.ctrl.startFillTank();
  CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::WATER_FILLING);
  tick(f, ControllerState::WATER_FILLING, 10);
  CHECK(f.hal.getValveState("WaterValve"));
}

TEST(water_emptying, first_tick_late_after_transition_still_starts_pump) {
  ControllerFixture f;
  f.hal.level_empty = true;
  host::set_millis(1000);
  f.force_state(ControllerState::IDLE);
  f.ctrl.startEmptyTank();
  CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::WATER_EMPTYING);
  tick(f, ControllerState::WATER_EMPTYING, 250);
  CHECK(f.hal.getPumpState("WastewaterPump"));
}

TEST(water_emptying, drain_cut_by_pause_starts_pump_again_next_time) {
  ControllerFixture f;
  f.hal.level_empty = true;
  host::set_millis(1000);
  f.force_state(ControllerState::IDLE);
  f.ctrl.startEmptyTank();
  tick(f, ControllerState::WATER_EMPTYING, 10);
  CHECK(f.hal.getPumpState("WastewaterPump"));
  f.ctrl.setToPause();
  CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::PAUSE);
  f.ctrl.turnOffAllPumps();  // what PAUSE does to the actuators
  CHECK(!f.hal.getPumpState("WastewaterPump"));
  host::advance_millis(5000);
  f.ctrl.setToIdle();
  host::advance_millis(5000);
  f.ctrl.startEmptyTank();
  CHECK_EQ(f.ctrl.getCurrentState(), ControllerState::WATER_EMPTYING);
  tick(f, ControllerState::WATER_EMPTYING, 10);
  CHECK(f.hal.getPumpState("WastewaterPump"));
}
