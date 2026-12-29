// Water operations: tank fill, tank empty and the fill step of the feed / reservoir change sequence.
// Part of PlantOSController (declared in controller.h). FSMINFO.md is authoritative for FSM behavior.
#include "controller.h"
#include "esphome/components/plantos_hal/hal.h"
#include "esphome/components/actuator_safety_gate/ActuatorSafetyGate.h"
#include "esphome/components/persistent_state_manager/persistent_state_manager.h"
#include <algorithm>
#include <cmath>
#include <cstring>

namespace plantos_controller {

// ============================================================================
// Shared helpers
// ============================================================================

void PlantOSController::stopWaterActuator(const char *id) {
    if (safety_gate_) {
        safety_gate_->executeCommand(id, false, 0);
    }
}

void PlantOSController::clearPsmEvent() {
    if (psm_) {
        psm_->clearEvent();
    }
}

bool PlantOSController::clearPsmEventIf(const char *event_id) {
    if (psm_ && psm_->hasEvent() && strcmp(psm_->getLastEvent().eventID, event_id) == 0) {
        psm_->clearEvent();
        return true;
    }
    return false;
}

void PlantOSController::alertWaterSensorsMissing(const char *operation) {
    alerts().raiseWithContext(
        "HARDWARE_WATER_SENSORS_MISSING",
        "Water level sensors unavailable - fill aborted",
        "hasWaterLevelSensors() returned false at fill start",
        "Check the level sensors (HIGH=GPIO17, LOW=GPIO23, EMPTY=GPIO22) and the HAL config",
        operation,
        "Fill refused to prevent overflow.",
        0
    );
}

void PlantOSController::queuePostFillChecks() {
    // Post-fill sequence: IDLE dispatches EC check -> pH correction
    auto_ec_check_pending_ = true;
    auto_ph_correction_pending_ = true;
    ph_post_fill_stabilize_ = true;  // Extended 10-min pH stabilization after fill
    ec_cycle_water_filled_ = false;  // Reset EC cycle guard
    ph_cycle_water_filled_ = false;  // Reset pH cycle guard
    ec_attempt_count_ = 0;           // Reset EC cycle state for clean measurement
    ec_total_ml_per_L_ = 0.0f;
}

void PlantOSController::finishDrain() {
    // auto_ph_correction_pending_ marks a reservoir change: continue with the fill phase
    transitionTo(auto_ph_correction_pending_ ? ControllerState::FEED_FILLING : ControllerState::IDLE);
}

// ============================================================================
// Guarded fill: overflow protection shared by WATER_FILLING and FEED_FILLING
// (FSMINFO.md "Guarded Fill", docs/plan-water-level-plausibility.md Phase 1)
// ============================================================================

uint32_t PlantOSController::fillSegmentLimitMs(FillSegment segment) const {
    const float total_L = hal_->getTotalTankVolume();
    const float delta_L = hal_->getTankVolumeDelta();
    float volume_L = 0.0f;
    float margin = 1.0f + FILL_TIMEOUT_MARGIN;
    switch (segment) {
        case FillSegment::BELOW_EMPTY:  volume_L = total_L * FILL_BELOW_EMPTY_FRACTION; break;
        case FillSegment::EMPTY_TO_LOW: volume_L = total_L - delta_L; break;
        case FillSegment::LOW_TO_HIGH:  volume_L = delta_L; break;
        case FillSegment::TOP_UP:       volume_L = delta_L * FILL_TOP_UP_FRACTION; margin = 1.0f; break;  // cap
    }
    if (volume_L < 0.2f) volume_L = 0.2f;  // bad volume config: still a short, finite segment
    return static_cast<uint32_t>(hal_->valveflow(volume_L * 1000.0f) * margin * 1000.0f);
}

void PlantOSController::startFillSegment(FillSegment segment, const char *tag) {
    static const char *const NAMES[] = {"BELOW_EMPTY", "EMPTY_TO_LOW", "LOW_TO_HIGH", "TOP_UP"};
    fill_segment_ = segment;
    fill_segment_start_ms_ = esphome::millis();
    fill_segment_limit_ms_ = fillSegmentLimitMs(segment);
    ESP_LOGI(TAG, "[%s] Segment %s, limit %u s", tag, NAMES[static_cast<int>(segment)],
             (unsigned)(fill_segment_limit_ms_ / 1000));
}

void PlantOSController::latchWaterLevelFault(const char *alert_type, const std::string &reason,
                                             const std::string &root_cause, const std::string &user_action) {
    water_level_fault_latched_ = true;
    water_level_fault_reason_ = reason;
    water_level_fault_auto_logged_ = false;
    if (psm_) {
        psm_->saveState(NVS_KEY_WL_FAULT, true);
    }
    ESP_LOGE(TAG, "Water level fault LATCHED (%s): %s - fills blocked until 'Water Level Fault Reset'", alert_type,
             reason.c_str());
    alerts().raiseWithContext(alert_type, reason, root_cause, user_action,
                              "Water valve closed. Fill, fresh fill and reservoir change are blocked",
                              "Check the level sensors by eye, then press 'Water Level Fault Reset'", 0);
    alerts().raise("WATER_LEVEL_FAULT_LATCHED", reason);
}

std::string PlantOSController::waterLevelFaultText() const {
    return water_level_fault_latched_ ? "LATCHED: " + water_level_fault_reason_ : std::string("OK");
}

void PlantOSController::resetWaterLevelFault() {
    if (!water_level_fault_latched_) {
        ESP_LOGI(TAG, "Water level fault reset: nothing latched");
        return;
    }
    water_level_fault_latched_ = false;
    water_level_fault_reason_.clear();
    water_level_fault_auto_logged_ = false;
    if (psm_) {
        psm_->saveState(NVS_KEY_WL_FAULT, false);
    }
    for (const char *type : {"WATER_LEVEL_FAULT_LATCHED", "WATER_LEVEL_IMPLAUSIBLE", "HARDWARE_WATER_SENSOR_HIGH",
                             "HARDWARE_WATER_SENSOR_LOW", "HARDWARE_WATER_SENSOR_EMPTY",
                             "WATER_LEVEL_SENSOR_MISSING_VISUAL"}) {
        alerts().resolve(type);
    }
    ESP_LOGW(TAG, "Water level fault reset by operator - fills allowed again");
}

PlantOSController::FillStart PlantOSController::beginGuardedFill(const char *tag) {
    if (water_level_fault_latched_) {
        ESP_LOGE(TAG, "[%s] Water level fault latched (%s) - fill refused", tag, water_level_fault_reason_.c_str());
        return FillStart::REFUSED;
    }
    // SAFETY: no blind time-based filling without level feedback (overflow risk)
    if (!hal_ || !hal_->hasWaterLevelSensors()) {
        ESP_LOGE(TAG, "[%s] No water level sensors - refusing blind fill", tag);
        alertWaterSensorsMissing("Fill refused before opening the valve");
        return FillStart::REFUSED;
    }
    if (hal_->valveflow(1000.0f) <= 0.0f) {
        ESP_LOGE(TAG, "[%s] Valve flow rate invalid - cannot compute fill limits, fill refused", tag);
        return FillStart::REFUSED;
    }

    const bool high = hal_->readWaterLevelHigh();
    const bool low = hal_->readWaterLevelLow();
    const bool empty = hal_->readWaterLevelEmpty();

    // Impossible: a higher sensor sees water while a lower one does not
    if ((high && (!low || !empty)) || (low && !empty)) {
        char buf[80];
        snprintf(buf, sizeof(buf), "Impossible level before fill (H/L/E=%d%d%d)", high, low, empty);
        latchWaterLevelFault("WATER_LEVEL_IMPLAUSIBLE", buf,
                             "A lower sensor reads 'no water' while a higher one reads 'water': detached, "
                             "slipped or unplugged sensor",
                             "Check that the three sensors sit at their marks and their cables are plugged in");
        return FillStart::REFUSED;
    }
    if (high) {
        ESP_LOGI(TAG, "[%s] HIGH already on - tank full, nothing to fill", tag);
        return FillStart::ALREADY_FULL;
    }

    const FillSegment segment = low ? FillSegment::TOP_UP
                              : (empty ? FillSegment::EMPTY_TO_LOW : FillSegment::BELOW_EMPTY);
    startFillSegment(segment, tag);

    // ASG request: worst case over the remaining segments, clamped to the ASG max (the hardware backstop)
    uint32_t path_ms = fill_segment_limit_ms_;
    if (segment == FillSegment::BELOW_EMPTY) path_ms += fillSegmentLimitMs(FillSegment::EMPTY_TO_LOW);
    if (segment == FillSegment::BELOW_EMPTY || segment == FillSegment::EMPTY_TO_LOW) {
        path_ms += fillSegmentLimitMs(FillSegment::LOW_TO_HIGH);
    }
    uint32_t asg_sec = path_ms / 1000 + 5;
    if (safety_gate_) {
        const uint32_t asg_max = safety_gate_->getMaxDurationSeconds(WATER_VALVE);
        if (asg_max > 0 && asg_sec > asg_max) asg_sec = asg_max;
        if (!safety_gate_->executeCommand(WATER_VALVE, true, asg_sec)) {
            ESP_LOGE(TAG, "[%s] SafetyGate rejected WaterValve (%u s)", tag, (unsigned)asg_sec);
            alerts().raiseWithContext("PUMP_REJECTION_WATER_VALVE", "Water valve rejected by SafetyGate",
                                      "SafetyGate rejected water valve command",
                                      "Check the valve and the SafetyGate max duration", "Fill aborted",
                                      "Manual intervention required.", 0);
            return FillStart::REFUSED;
        }
    }
    fill_last_progress_log_ms_ = esphome::millis();
    ESP_LOGI(TAG, "[%s] Valve open (start H/L/E=0%d%d, gate max %u s)", tag, low, empty, (unsigned)asg_sec);
    return FillStart::STARTED;
}

PlantOSController::FillProgress PlantOSController::updateGuardedFill(const char *tag) {
    if (!hal_->hasWaterLevelSensors()) {
        ESP_LOGE(TAG, "[%s] Water level sensors lost - valve closed, fill aborted", tag);
        stopWaterActuator(WATER_VALVE);
        return FillProgress::FAULT;
    }
    const bool high = hal_->readWaterLevelHigh();
    const bool low = hal_->readWaterLevelLow();
    const bool empty = hal_->readWaterLevelEmpty();

    // HIGH alone ends every fill (never wait for LOW as well: overflow risk)
    if (high) {
        stopWaterActuator(WATER_VALVE);
        if (!low || !empty) {
            char buf[80];
            snprintf(buf, sizeof(buf), "HIGH reached but H/L/E=%d%d%d", high, low, empty);
            latchWaterLevelFault(!low ? "HARDWARE_WATER_SENSOR_LOW" : "HARDWARE_WATER_SENSOR_EMPTY", buf,
                                 "Tank full but a lower sensor still reads 'no water': detached, slipped or "
                                 "unplugged sensor",
                                 !low ? "Check the LOW sensor (GPIO23): position and cable"
                                      : "Check the EMPTY sensor (GPIO22): position and cable");
        }
        return FillProgress::FULL;
    }
    if (low && !empty) {
        stopWaterActuator(WATER_VALVE);
        latchWaterLevelFault("HARDWARE_WATER_SENSOR_EMPTY", "LOW on but EMPTY off during fill",
                             "LOW sees water, EMPTY below it does not: detached, slipped or unplugged sensor",
                             "Check the EMPTY sensor (GPIO22): position and cable");
        return FillProgress::FAULT;
    }

    // A sensor crossing fixes the level: re-anchor the segment timer
    if (fill_segment_ == FillSegment::BELOW_EMPTY && empty) startFillSegment(FillSegment::EMPTY_TO_LOW, tag);
    if (fill_segment_ == FillSegment::EMPTY_TO_LOW && low) startFillSegment(FillSegment::LOW_TO_HIGH, tag);

    const uint32_t now = esphome::millis();
    const uint32_t seg_elapsed = now - fill_segment_start_ms_;
    if (seg_elapsed >= fill_segment_limit_ms_) {
        stopWaterActuator(WATER_VALVE);
        if (fill_segment_ == FillSegment::TOP_UP) {
            ESP_LOGW(TAG, "[%s] Top-up cap %.1f L reached without HIGH - valve closed (level inside LOW-HIGH "
                     "unknown; start another fill to add more)", tag, hal_->getTankVolumeDelta() * FILL_TOP_UP_FRACTION);
            return FillProgress::TOP_UP_DONE;
        }
        const char *sensor = "HIGH", *alert = "HARDWARE_WATER_SENSOR_HIGH", *pin = "GPIO17";
        if (fill_segment_ == FillSegment::BELOW_EMPTY) {
            sensor = "EMPTY"; alert = "HARDWARE_WATER_SENSOR_EMPTY"; pin = "GPIO22";
        } else if (fill_segment_ == FillSegment::EMPTY_TO_LOW) {
            sensor = "LOW"; alert = "HARDWARE_WATER_SENSOR_LOW"; pin = "GPIO23";
        }
        char reason[96], action[112];
        snprintf(reason, sizeof(reason), "%s not on within %u s of filling", sensor,
                 (unsigned)(fill_segment_limit_ms_ / 1000));
        snprintf(action, sizeof(action), "Check the %s sensor (%s): position and cable; check the water supply",
                 sensor, pin);
        latchWaterLevelFault(alert, reason,
                             "The segment volume + 10 % has flowed in but the sensor never saw water: detached or "
                             "unplugged sensor, or no water pressure",
                             action);
        return FillProgress::FAULT;
    }

    if (now - fill_last_progress_log_ms_ >= 30000) {
        fill_last_progress_log_ms_ = now;
        ESP_LOGI(TAG, "[%s] Filling H/L/E=0%d%d, segment %u/%u s", tag, low, empty, (unsigned)(seg_elapsed / 1000),
                 (unsigned)(fill_segment_limit_ms_ / 1000));
    }
    return FillProgress::RUNNING;
}

// ============================================================================
// WATER_FILLING
// ============================================================================

void PlantOSController::handleWaterFilling() {
    // Blue solid LED handled by LedBehaviorSystem. Limits: guarded fill (segment timeouts).

    // ENTRY: open the valve once per entry (state_entry_executed_ is reset by transitionTo)
    if (!state_entry_executed_) {
        state_entry_executed_ = true;
        if (beginGuardedFill("WATER_FILLING") != FillStart::STARTED) {
            // REFUSED (reason logged / alerted) or ALREADY_FULL (nothing to do)
            auto_ph_correction_pending_ = false;
            clearPsmEvent();
            transitionTo(ControllerState::IDLE);
        }
        return;
    }

    const FillProgress progress = updateGuardedFill("WATER_FILLING");
    if (progress == FillProgress::RUNNING) return;

    clearPsmEvent();
    if (progress == FillProgress::FAULT) {
        // Valve closed, fault latched: no EC/pH follow-up on an unknown level
        auto_ph_correction_pending_ = false;
        transitionTo(ControllerState::IDLE);
        return;
    }

    // FULL or TOP_UP_DONE: water was added
    ESP_LOGI(TAG, "[WATER_FILLING] %s after %u s - valve closed, EC check and pH correction queued",
             progress == FillProgress::FULL ? "HIGH reached" : "Top-up done", (unsigned)(getStateElapsed() / 1000));
    alerts().resolve("PUMP_REJECTION_WATER_VALVE");
    queuePostFillChecks();
    transitionTo(ControllerState::IDLE);
}

// ============================================================================
// WATER_EMPTYING
// ============================================================================

void PlantOSController::handleWaterEmptying() {
    // Purple pulse LED handled by LedBehaviorSystem
    uint32_t elapsed = getStateElapsed();

    // Empty duration: 300 seconds (fallback if sensors unavailable)
    static constexpr uint32_t EMPTY_DURATION_MS = 300000;

    // Shelly integration switched off mid-drain: the HAL already queued WastewaterPump OFF.
    // Abort the drain (and a running reservoir change) to IDLE.
    if (!hal_->isShellyEnabled()) {
        ESP_LOGE(TAG, "[WATER_EMPTYING] Shelly integration disabled - drain aborted");
        stopWaterActuator(WASTEWATER_PUMP);
        clearPsmEvent();
        auto_ph_correction_pending_ = false;
        transitionTo(ControllerState::IDLE);
        return;
    }

    // ENTRY: start the pump once per entry (state_entry_executed_ is reset by transitionTo)
    if (!state_entry_executed_) {
        state_entry_executed_ = true;

        // Check EMPTY sensor before starting (prevent dry-pump immediately)
        if (hal_->hasWaterLevelSensors() && !hal_->readWaterLevelEmpty()) {
            ESP_LOGW(TAG, "[WATER_EMPTYING] EMPTY already off - nothing to drain");
            clearPsmEvent();
            finishDrain();
            return;
        }

        // Request wastewater pump on (300s max duration as safety backup)
        if (safety_gate_ && !safety_gate_->executeCommand(WASTEWATER_PUMP, true, EMPTY_DURATION_MS / 1000)) {
            ESP_LOGE(TAG, "[WATER_EMPTYING] SafetyGate rejected WastewaterPump (%u s)%s",
                     (unsigned)(EMPTY_DURATION_MS / 1000), auto_ph_correction_pending_ ? " - reservoir change aborted" : "");
            alerts().raiseWithContext(
                "PUMP_REJECTION_WASTEWATER",
                "Wastewater pump rejected by SafetyGate",
                "SafetyGate rejected wastewater pump command",
                "Check the pump and the SafetyGate max duration",
                "Water emptying aborted",
                "Manual intervention required.",
                0
            );
            clearPsmEvent();
            auto_ph_correction_pending_ = false;  // reservoir change sequence aborted
            transitionTo(ControllerState::IDLE);
            return;
        }

        ESP_LOGI(TAG, "[WATER_EMPTYING] Wastewater pump on (max %u s)", (unsigned)(EMPTY_DURATION_MS / 1000));
        return;
    }

    bool sensors = hal_->hasWaterLevelSensors();

    // SUCCESS: EMPTY sensor OFF (tank below minimum safe level)
    if (sensors && !hal_->readWaterLevelEmpty()) {
        ESP_LOGI(TAG, "[WATER_EMPTYING] EMPTY cleared after %u s - pump off", (unsigned)(elapsed / 1000));
        stopWaterActuator(WASTEWATER_PUMP);
        alerts().resolve("PUMP_REJECTION_WASTEWATER");
        alerts().resolve("HARDWARE_WATER_SENSOR_EMPTY");
        clearPsmEvent();
        finishDrain();
        return;
    }

    // TIMEOUT: Safety backup - 300s max drain time (the only end without level sensors)
    if (elapsed >= EMPTY_DURATION_MS) {
        stopWaterActuator(WASTEWATER_PUMP);
        clearPsmEvent();
        if (sensors) {
            ESP_LOGE(TAG, "[WATER_EMPTYING] EMPTY not cleared in %u s - pump off (sensor fault or clog?)",
                     (unsigned)(EMPTY_DURATION_MS / 1000));
            alerts().raiseWithContext(
                "HARDWARE_WATER_SENSOR_EMPTY",
                "EMPTY water level sensor never cleared during drain",
                "EMPTY still on after the 300 s drain timeout",
                "Check the EMPTY sensor (GPIO22) and the drain for clogs",
                "Water emptying ended by timeout",
                "Tank may not be fully drained or the sensor faulty. Check by hand.",
                0
            );
        } else {
            ESP_LOGW(TAG, "[WATER_EMPTYING] No level sensors - pump off after %u s", (unsigned)(EMPTY_DURATION_MS / 1000));
        }
        finishDrain();
        return;
    }
}

// ============================================================================
// FEED_FILLING
// ============================================================================

void PlantOSController::handleFeedFilling() {
    // Blue solid LED handled by LedBehaviorSystem (same as WATER_FILLING)
    // First phase of the Feed operation. Limits: guarded fill (segment timeouts).

    // ENTRY: safety checks and open the valve (only once)
    if (!state_entry_executed_) {
        state_entry_executed_ = true;

        // Level check: a fresh fill (also the daily auto-feed at H/L/E=001) needs HIGH and LOW off and
        // doses for the LOW->HIGH delta. A reservoir change needs all 3 off: its drain must have reached
        // EMPTY, because it doses for the total volume (a drain that timed out stops here).
        if (hal_ && hal_->hasWaterLevelSensors()) {
            bool high_sensor = hal_->readWaterLevelHigh();
            bool low_sensor = hal_->readWaterLevelLow();
            bool empty_sensor = hal_->readWaterLevelEmpty();
            if (high_sensor || low_sensor || (is_reservoir_change_ && empty_sensor)) {
                ESP_LOGE(TAG, "[FEED_FILLING] Tank not low enough (H/L/E=%d%d%d) for a %s - aborted, drain it first",
                         high_sensor, low_sensor, empty_sensor, is_reservoir_change_ ? "reservoir change" : "fresh fill");
                auto_ph_correction_pending_ = false;
                clearPsmEvent();
                transitionTo(ControllerState::IDLE);
                return;
            }
        }

        // Latch, sensors, plausibility and the valve command are checked inside
        if (beginGuardedFill("FEED_FILLING") != FillStart::STARTED) {
            auto_ph_correction_pending_ = false;
            clearPsmEvent();
            transitionTo(ControllerState::IDLE);
        }
        return;
    }

    const FillProgress progress = updateGuardedFill("FEED_FILLING");
    if (progress == FillProgress::RUNNING) return;

    if (progress == FillProgress::FULL) {
        ESP_LOGI(TAG, "[FEED_FILLING] Full after %u s - valve closed", (unsigned)(getStateElapsed() / 1000));
        // auto_ph_correction_pending_ stays set for the pH check after feeding
        transitionTo(ControllerState::FEEDING);
        return;
    }

    // FAULT (TOP_UP_DONE cannot happen: the fill starts below LOW). The volume in the tank is
    // unknown, so never dose nutrients into it.
    ESP_LOGE(TAG, "[FEED_FILLING] HIGH not reached - feed aborted, no nutrients dosed");
    stopWaterActuator(WATER_VALVE);
    auto_ph_correction_pending_ = false;
    clearPsmEvent();
    transitionTo(ControllerState::IDLE);
}

} // namespace plantos_controller
