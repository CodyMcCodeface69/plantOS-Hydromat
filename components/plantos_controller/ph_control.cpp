// pH control: PH_* state handlers, pH calibration, acid dose and K-factor learning.
// Part of PlantOSController (declared in controller.h). FSMINFO.md is authoritative for FSM behavior.
#include "controller.h"
#include "dosing_math.h"
#include "esphome/components/plantos_hal/hal.h"
#include "esphome/components/actuator_safety_gate/ActuatorSafetyGate.h"
#include "esphome/components/persistent_state_manager/persistent_state_manager.h"
#include "esphome/components/calendar_manager/CalendarManager.h"
#include "esphome/components/time/real_time_clock.h"
#include "esphome/components/alert_service/alert_service.h"
#include <algorithm>
#include <cmath>
#include <ctime>

namespace plantos_controller {

// ============================================================================
// pH correction state handlers
// ============================================================================

void PlantOSController::handlePhProcessing() {
    // Yellow pulse - Processing periodic pH reading to decide if correction needed
    // Called every 2 hours (configurable in HAL) to check if pH is in range

    if (!hal_) {
        ESP_LOGE(TAG, "HAL not configured - cannot process pH");

        // Set comprehensive alert before ERROR transition
        alerts().raiseWithContext(
            "HARDWARE_HAL_MISSING",
            "HAL not configured",
            "Hardware Abstraction Layer pointer is null - dependency injection failed",
            "Critical system error - check plantOS.yaml configuration and ESPHome logs",
            "System initialization incomplete",
            "System cannot operate without HAL. Restart required.",
            0
        );

        transitionTo(ControllerState::ERROR);
        return;
    }

    // Read current pH value
    float ph_value = hal_->readPH();

    if (!hal_->hasPhValue()) {
        ESP_LOGW(TAG, "No pH value available - returning to IDLE");
        transitionTo(ControllerState::IDLE);
        return;
    }

    // Get pH range from HAL configuration
    float ph_min = hal_->get_ph_min();
    float ph_max = hal_->get_ph_max();

    ESP_LOGI(TAG, "pH check: %.2f, range %.2f-%.2f", ph_value, ph_min, ph_max);

    // Check if pH is within range
    if (ph_value >= ph_min && ph_value <= ph_max) {
        transitionTo(ControllerState::IDLE);
    } else if (ph_value > ph_max) {
        ESP_LOGI(TAG, "pH above range - starting correction");

        resetPhCycle();

        // Log event for crash recovery
        if (psm_) {
            psm_->logEvent(psm_event::PH_CORRECTION, 0);  // 0 = STARTED
        }

        transitionTo(ControllerState::PH_MEASURING);
    } else {
        ESP_LOGW(TAG, "pH below range - no base pump, raise pH by hand");
        transitionTo(ControllerState::IDLE);
    }
}

void PlantOSController::handlePhMeasuring() {
    // Yellow pulse - stabilizing pH reading (5 minutes)
    // All pumps OFF for accurate measurement

    uint32_t elapsed = getStateElapsed();

    // On entry: Turn off all pumps for stabilization (only once!)
    if (!state_entry_executed_) {
        state_entry_executed_ = true;
        turnOffAllPumps();

        // Select stabilization duration based on context (docs/CONTROL_LOGIC.md)
        uint32_t stabilize_ms = PH_MEASURING_DURATION;
        if (ph_post_fill_stabilize_) {
            stabilize_ms = POST_FILL_STABILIZE_MS;
            ESP_LOGI(TAG, "pH measuring: pumps OFF, 600 s settle (after water fill)");
        } else if (ph_post_feed_stabilize_) {
            stabilize_ms = POST_FEED_STABILIZE_MS;
            ESP_LOGI(TAG, "pH measuring: pumps OFF, 300 s settle (after EC feeding)");
        } else {
            ESP_LOGI(TAG, "pH measuring: pumps OFF, %us settle", (unsigned)(stabilize_ms / 1000));
        }

        // Consume the stabilization intent flags: latch the chosen duration for
        // this measuring run and clear the flags immediately, so they can never
        // linger past a single PH_MEASURING entry (e.g. if this state is aborted).
        ph_measuring_duration_ms_ = stabilize_ms;
        ph_post_fill_stabilize_ = false;
        ph_post_feed_stabilize_ = false;

        ph_readings_.clear(); // Reset readings buffer
        ph_reading_t_.clear();
        ph_predictor_.reset();
        ph_prediction_valid_ = false;

        // Send temperature compensation before starting pH measurements
        sendTemperatureCompensation();

        return;
    }

    // Take pH readings every 5 seconds
    uint32_t reading_interval = elapsed / 5000; // Every 5 seconds
    if (reading_interval > state_counter_) {
        state_counter_ = reading_interval;

        if (hasPhValue()) {
            // Sensor has value - check if recovering from failures
            if (sensor_retry_state_.consecutive_failures > 0) {
                ESP_LOGI(TAG, "pH sensor recovered after %u failures", (unsigned)sensor_retry_state_.consecutive_failures);
                sensor_retry_state_.reset();
                alerts().resolve("PH_SENSOR_CRITICAL");
            }

            float ph = readPH();
            ph_readings_.push_back(ph);
            ESP_LOGD(TAG, "pH reading #%u: %.2f", (unsigned)ph_readings_.size(), ph);
            if (ph_attempt_count_ > 0) {
                const uint32_t since_dose = esphome::millis() - ph_dose_end_ms_;
                ph_reading_t_.push_back(since_dose / 1000.0f);
                if (since_dose >= PH_PREDICT_AFTER_DOSE_MS && !ph_prediction_valid_) {
                    auto r = ph_predictor_.update(ph_reading_t_.data(), ph_readings_.data(), ph_readings_.size(),
                                                  ph_tau1_s_, ph_tau2_s_);
                    if (r.valid) {
                        ph_prediction_valid_ = true;
                        ph_prediction_ = r.fit.end > r.last ? r.fit.end : r.last;
                        ESP_LOGI(TAG, "pH end predicted %u s after the dose: %.2f (now %.2f; %.2f - %.2f e^(-t/%.1f min) - "
                                 "%.2f e^(-t/%.1f min), rms %.3f)",
                                 (unsigned)(since_dose / 1000), ph_prediction_, r.last, r.fit.end, r.fit.a,
                                 ph_tau1_s_ / 60.0f, r.fit.b, ph_tau2_s_ / 60.0f, r.fit.rms);
                    } else if (since_dose - ph_prediction_logged_ms_ >= 60000 || ph_prediction_logged_ms_ > since_dose) {
                        ph_prediction_logged_ms_ = since_dose;
                        if (r.fit.ok) {
                            ESP_LOGI(TAG, "pH %u s after the dose: now %.2f, end so far %.2f (rms %.3f) - not stable yet",
                                     (unsigned)(since_dose / 1000), r.last, r.fit.end, r.fit.rms);
                        } else {
                            ESP_LOGI(TAG, "pH %u s after the dose: now %.2f, too little rise after the plume yet",
                                     (unsigned)(since_dose / 1000), r.last);
                        }
                    }
                }
            }

            // PH_CRITICAL is judged on the measured value at the end (a plume of acid passing the
            // probe right after a dose must not raise it)
        } else {
            // Sensor has no value - implement retry logic with exponential backoff
            {
                sensor_retry_state_.recordFailure();

                if (!sensor_retry_state_.shouldRetry()) {
                    // Max retries exceeded - abort with comprehensive error
                    ESP_LOGE(TAG, "pH sensor no value after %u attempts - aborting measurement",
                             (unsigned)sensor_retry_state_.consecutive_failures);

                    alerts().raiseWithContext(
                        "PH_SENSOR_CRITICAL",
                        "pH sensor not responding after " + std::to_string(sensor_retry_state_.consecutive_failures) + " attempts",
                        "Sensor has no value: hasPhValue() returned false for " +
                            std::to_string(sensor_retry_state_.consecutive_failures) + " consecutive readings",
                        "Check sensor wiring (UART TX=GPIO18, RX=GPIO19), verify sensor power (5V), try sensor calibration from web UI",
                        "pH measurement phase, " + std::to_string(ph_readings_.size()) +
                            " readings collected before failure",
                        "Aborting to IDLE. System will retry pH correction on next cycle.",
                        0
                    );

                    sensor_retry_state_.reset();

                    clearPsmEventIf(psm_event::PH_CRITICAL);  // measurement failed

                    transitionTo(ControllerState::IDLE);
                    return;
                }

                // Check if backoff period is complete
                uint32_t current_time = hal_ ? hal_->getSystemTime() : 0;
                if (!sensor_retry_state_.isBackoffComplete(current_time)) {
                    // Still in backoff - wait
                    uint32_t wait_time = (current_time - sensor_retry_state_.last_failure_time) / 1000;
                    uint32_t backoff_sec = sensor_retry_state_.backoff_delay_ms / 1000;
                    ESP_LOGD(TAG, "Sensor backoff: waiting %u/%u seconds", (unsigned)wait_time, (unsigned)backoff_sec);
                    return;
                }

                // Backoff complete - ready for retry
                ESP_LOGW(TAG, "pH sensor no value, retry %u/%u (backoff %u ms)",
                         (unsigned)sensor_retry_state_.consecutive_failures,
                         (unsigned)sensor_retry_state_.MAX_SENSOR_RETRIES,
                         (unsigned)sensor_retry_state_.backoff_delay_ms);
            }
        }
    }

    // Wait for stabilization period (duration latched at entry - see entry block above)
    if (elapsed < ph_measuring_duration_ms_) {
        return;
    }

    // After a dose in this cycle: wait for a trustworthy prediction of the end value (ph_settle.h)
    const bool after_dose = ph_attempt_count_ > 0;
    if (after_dose && !ph_prediction_valid_) {
        if (esphome::millis() - ph_dose_end_ms_ < PH_STABLE_MAX_MS) return;
        ESP_LOGW(TAG, "pH end not predictable %u min after the dose - using the last 30 s",
                 (unsigned)(PH_STABLE_MAX_MS / 60000));
        ph_cycle_unstable_ = true;
    }

    // Measurement period complete - calculate robust average
    if (ph_readings_.empty()) {
        ESP_LOGE(TAG, "No pH readings in the settle time - aborting correction");

        // Set comprehensive alert before ERROR transition
        alerts().raiseWithContext(
            "NO_PH_READINGS",
            "No pH readings collected during 5-minute measurement phase",
            "Sensor returned no values: hasPhValue() was false for entire measurement period",
            "Check pH sensor UART connection (TX=GPIO18, RX=GPIO19), verify sensor power (5V), try sensor calibration from web UI",
            "pH correction aborted during measurement phase after 5 minutes",
            "System will return to IDLE and can retry on next cycle",
            0
        );

        clearPsmEventIf(psm_event::PH_CRITICAL);  // measurement failed

        transitionTo(ControllerState::ERROR);
        return;
    }

    if (after_dose && ph_prediction_valid_) {
        ph_current_ = ph_prediction_;
        ESP_LOGI(TAG, "pH measured: %.2f (predicted end value, now %.2f)", ph_current_, ph_readings_.back());
    } else if (after_dose) {
        ph_current_ = dosing_math::robustAverageLast(ph_readings_, PH_STABLE_WINDOW);
        ESP_LOGI(TAG, "pH measured: %.2f (trimmed mean of the last %u of %u readings)", ph_current_,
                 (unsigned)std::min(ph_readings_.size(), PH_STABLE_WINDOW), (unsigned)ph_readings_.size());
    } else {
        ph_current_ = calculateRobustPhAverage();
        ESP_LOGI(TAG, "pH measured: %.2f (trimmed mean of %u readings)", ph_current_, (unsigned)ph_readings_.size());
    }

    // Critical pH (outside the safe range 5.0-7.5) on the measured value
    if (ph_current_ < 5.0f || ph_current_ > 7.5f) {
        ESP_LOGE(TAG, "CRITICAL pH %.2f (safe 5.0-7.5)", ph_current_);
        if (psm_) psm_->logEvent(psm_event::PH_CRITICAL, 2);  // 2 = ERROR status
        char alert_msg[48];
        snprintf(alert_msg, sizeof(alert_msg), "pH outside safe range: %.2f (safe: 5.0-7.5)", ph_current_);
        alerts().raise("PH_CRITICAL", alert_msg);
    } else if (clearPsmEventIf(psm_event::PH_CRITICAL)) {
        alerts().resolve("PH_CRITICAL");
        ESP_LOGI(TAG, "pH back in safe range - PH_CRITICAL cleared");
    }

    transitionTo(ControllerState::PH_CALCULATING);
}

void PlantOSController::handlePhCalculating() {
    // Yellow fast blink - determining pH adjustment
    // Decision point: Does pH need correction?

    float target_min, target_max;
    phTargetRange(target_min, target_max);
    if (calendar_manager_) {
        ESP_LOGI(TAG, "pH %.2f, target day %d: %.2f-%.2f", ph_current_, calendar_manager_->get_current_day(),
                 target_min, target_max);
    } else {
        ESP_LOGI(TAG, "pH %.2f, target (default): %.2f-%.2f", ph_current_, target_min, target_max);
    }

    // Check if pH is within target range
    if (ph_current_ >= target_min && ph_current_ <= target_max) {
        ESP_LOGI(TAG, "pH in target range");

        // K is learned from the full settle curve, 60 min after the last dose (updatePhSettleWatch)

        // Resolve any active pH-related alerts
        alerts().resolve("PH_TOO_LOW");
        alerts().resolve("PH_OVERDOSE");
        alerts().resolve("PH_MAX_ATTEMPTS");
        {
            alerts().resolve("PH_CRITICAL");
            alerts().resolve("NO_PH_READINGS");
            alerts().resolve("PUMP_REJECTION_ACID");
            alerts().resolve("PH_SENSOR_CRITICAL");
        }

        // Clear PSM event - pH correction complete
        if (psm_) {
            psm_->clearEvent();
        }

        transitionTo(ControllerState::IDLE);
        return;
    }

    // Check if pH is too low (cannot correct without a base pump)
    if (ph_current_ < target_min) {
        ESP_LOGW(TAG, "pH %.2f below %.2f - no base pump, alert raised", ph_current_, target_min);
        if (ph_attempt_count_ > 0 && ph_cycle_total_ml_ > 0.1f) {
            // This cycle's acid pushed pH below the target: K was too high. Learn from it (stronger weight)
            // and say so, instead of only "pH too low".
            float ph_drop = ph_cycle_start_ph_ - ph_current_;
            float tank_L = hal_ ? hal_->getTankVolume() : 10.0f;
            float k_seen = (ph_drop > 0.0f && tank_L > 0.0f) ? ph_cycle_total_ml_ / (ph_drop * tank_L) : 0.0f;
            char msg[160];
            snprintf(msg, sizeof(msg),
                     "pH %.2f -> %.2f after %.1f mL acid (%.1f L), %.2f below target %.2f; K %.2f too high, seen %.2f",
                     ph_cycle_start_ph_, ph_current_, ph_cycle_total_ml_, tank_L, target_min - ph_current_,
                     target_min, ph_K_, k_seen);
            ESP_LOGW(TAG, "Overdose: %s (K is learned from the settle curve in 60 min)", msg);
            alerts().raise("PH_OVERDOSE", msg);
        }
        char reason_buf[80];
        snprintf(reason_buf, sizeof(reason_buf), "pH %.2f below minimum %.2f", ph_current_, target_min);
        alerts().raiseWithContext(
            "PH_TOO_LOW",
            reason_buf,
            "pH too acidic — manual base addition required",
            "Detected in PH_CALCULATING after measurement cycle",
            "No base pump configured in system",
            "Add base solution manually or check acid pump for leaks"
        );
        transitionTo(ControllerState::IDLE);
        return;
    }

    // pH is too high - dose toward PH_CORRECTION_TARGET
    float dose_ml = calculateAcidDoseML(ph_current_);

    // Check minimum dose threshold (avoid tiny corrections)
    if (dose_ml < 0.5f) {
        ESP_LOGI(TAG, "Acid dose %.2f mL < 0.5 mL - no correction", dose_ml);
        transitionTo(ControllerState::IDLE);
        return;
    }

    // Convert mL to seconds using HAL pumpflow
    float dose_seconds = acidDoseRunS(dose_ml);
    uint32_t dose_ms = static_cast<uint32_t>(dose_seconds * 1000.0f);

    // Check max attempts to prevent infinite loops
    if (ph_attempt_count_ >= MAX_PH_ATTEMPTS) {
        ESP_LOGE(TAG, "Max pH correction attempts reached (%d) - aborting", MAX_PH_ATTEMPTS);
        // The acid that went in still tells how strong it is (K too low): the settle watch of the
        // last dose learns from it
        char msg[96];
        snprintf(msg, sizeof(msg), "pH %.2f still above %.2f after %u attempts, %.1f mL acid", ph_current_,
                 target_max, (unsigned)MAX_PH_ATTEMPTS, ph_cycle_total_ml_);
        alerts().raise("PH_MAX_ATTEMPTS", msg);
        transitionTo(ControllerState::IDLE);
        return;
    }

    // Proceed with injection
    ph_dose_ml_ = dose_ml;
    ph_dose_duration_ms_ = dose_ms;
    ph_attempt_count_++;

    // Track cycle start pH for K-factor learning (only on first injection)
    if (ph_attempt_count_ == 1) {
        ph_cycle_start_ph_ = ph_current_;
        ph_cycle_total_ml_ = 0.0f;
        ph_cycle_water_filled_ = false;
        ph_cycle_aborted_ = false;
        ph_cycle_unstable_ = false;
    }

    ESP_LOGI(TAG, "pH correction attempt %u/%u: %.2f above %.2f, dose %.2f mL = %.2f s (cycle start pH %.2f)",
             (unsigned)ph_attempt_count_, (unsigned)MAX_PH_ATTEMPTS, ph_current_, target_max, dose_ml, dose_seconds,
             ph_cycle_start_ph_);

    transitionTo(ControllerState::PH_INJECTING);
}

void PlantOSController::handlePhInjecting() {
    // Cyan pulse - acid dosing in progress
    // Air pump + Acid pump active (or acid pump only if no air pump)

    uint32_t elapsed = getStateElapsed();

    // On entry: Activate pumps (only once!)
    if (!state_entry_executed_) {
        state_entry_executed_ = true;

        // Calculate injection duration in seconds (round up)
        uint32_t injection_sec = (ph_dose_duration_ms_ + 999) / 1000;


        // OPTIONAL: air pump cycling during pH injection — disabled based on test results.
        // Re-enable if poor acid mixing or pH measurement drift is observed.
        // if (safety_gate_) {
        //     uint32_t total_air_pump_sec = injection_sec + (calculatePhMixingDuration() + 999) / 1000;
        //     std::vector<uint32_t> pattern = {total_air_pump_sec};
        //     if (!safety_gate_->setAirPumpPattern(pattern, true)) {
        //         ESP_LOGW(TAG, "AirPump pattern rejected - falling back to simple ON");
        //         requestPump(AIR_PUMP, true, 0);
        //     } else {
        //         ESP_LOGI(TAG, "AirPump pattern sent: %u sec", total_air_pump_sec);
        //     }
        // }

        // Request acid pump via SafetyGate with adaptive duration (will auto-adapt if needed)
        if (!requestPumpAdaptive(ACID_PUMP, true, injection_sec, false)) {
            ESP_LOGE(TAG, "Acid pump rejected by SafetyGate even after adaptation - aborting");
            // OPTIONAL: stop air pump sequence on abort — disabled (air pump not used during pH injection).
            // if (safety_gate_) { safety_gate_->stopAirPumpSequence(true); }

            // Set comprehensive alert before ERROR transition
            alerts().raiseWithContext(
                "PUMP_REJECTION_ACID",
                "Acid pump rejected by SafetyGate",
                "SafetyGate rejected acid pump command even after duration adaptation",
                "Check acid pump wiring, verify pump not stuck, check SafetyGate max duration config",
                "pH correction attempt " + std::to_string(ph_attempt_count_ + 1) + "/" +
                    std::to_string(MAX_PH_ATTEMPTS) + ", injection phase",
                "Aborting pH correction. Will retry on next cycle.",
                0
            );

            transitionTo(ControllerState::ERROR);
            return;
        }

        acid_on_ms_ = esphome::millis();
        ESP_LOGI(TAG, "Acid pump ON: %.2f mL, %u ms (flow %.3f mL/s, dead time %.3f s)", ph_dose_ml_,
                 (unsigned)ph_dose_duration_ms_, acidFlowMlS(), acid_dead_s_);

        // CRITICAL FIX: Reset timer to start from NOW (after HTTP delays)
        // The AirPump HTTP request is async, but we reset timer for consistency.
        state_start_time_ = hal_->getSystemTime();
        ESP_LOGD(TAG, "Timer reset: injection duration starts now");

        return;
    }

    // Run exactly the dose time (until 05.12.2026 it ran +200 ms: +0.47 mL on every dose)
    (void) elapsed;
    const uint32_t ran_ms = esphome::millis() - acid_on_ms_;
    if (ran_ms >= ph_dose_duration_ms_) {
        requestPump(ACID_PUMP, false);
        const uint32_t run_ms = esphome::millis() - acid_on_ms_;

        // Count what the pump really delivered in the time it ran (pulse model)
        const float dosed = dosing_math::pulseVolumeMl(run_ms / 1000.0f, acidFlowMlS(), acid_dead_s_);
        ph_cycle_total_ml_ += dosed;
        ESP_LOGI(TAG, "Acid dosed: %.2f mL (planned %.2f, pump ran %u ms; cycle total %.2f mL)", dosed, ph_dose_ml_,
                 (unsigned)run_ms, ph_cycle_total_ml_);
        ph_dose_end_ms_ = esphome::millis();
        startPhSettleWatch();

        transitionTo(ControllerState::PH_MIXING);
    }
}

void PlantOSController::handlePhMixing() {
    // Blue pulse - mixing after acid injection
    // Air pump runs to distribute acid throughout tank (duration varies by tank volume)
    // NOTE: AirPump is controlled via Shelly pattern API - pattern was sent in PH_INJECTING
    uint32_t elapsed = getStateElapsed();

    // On entry: Calculate mixing duration for timer only (air pump already running via pattern)
    if (!state_entry_executed_) {
        state_entry_executed_ = true;

        // Calculate mixing duration based on tank volume (linear: 1.7L→30s, 70L→600s)
        ph_mixing_duration_ms_ = calculatePhMixingDuration();

        ESP_LOGI(TAG, "pH mixing %u s, then measuring until the end value can be predicted",
                 (unsigned)(ph_mixing_duration_ms_ / 1000));

        // No air pump commands here - Shelly pattern handles the full injection+mixing duration
    }

    if (elapsed >= ph_mixing_duration_ms_) {

        // OPTIONAL: restore air pump cycling after pH mixing — disabled (air pump not used during pH correction).
        // Re-enable if mixing quality needs improvement:
        // if (safety_gate_ && safety_gate_->isCyclingEnabled(AIR_PUMP)) {
        //     ESP_LOGI(TAG, "Restoring AirPump cycling pattern");
        //     safety_gate_->enableCycling(AIR_PUMP, true);
        // }

        // Loop back to PH_MEASURING to verify correction
        // Will continue until pH is in range OR max attempts reached
        ESP_LOGD(TAG, "Re-measuring pH (attempt %u/%u)", (unsigned)ph_attempt_count_, (unsigned)MAX_PH_ATTEMPTS);

        transitionTo(ControllerState::PH_MEASURING);
    }
}

// ============================================================================
// pH calibration
// ============================================================================
// 3 points, each PROMPT -> STABILIZING -> CALIBRATE -> COMPLETE (see CalibrationStep, 4 enum
// values per point in the order mid, low, high), then CalibrationStep::COMPLETE.
// PROMPT waits for the operator ("pH Calibration: Next", 30 min timeout); the web UI text
// "pH Calibration" (phCalibrationText) says which buffer. CALIBRATE refuses a stable reading more
// than CALIB_MAX_DEVIATION off the buffer (wrong buffer, probe still in the tank) and prompts again.

namespace {
struct CalibPoint {
    const char *name;
    float ph;
    int index;          // point index for HAL::startPhCalibration (0 mid, 1 low, 2 high)
    const char *alert;  // alert type raised when the calibration command fails
};
const CalibPoint CALIB_POINTS[3] = {
    {"mid", 7.00f, 0, "CALIBRATION_FAILED_MID"},
    {"low", 4.00f, 1, "CALIBRATION_FAILED_LOW"},
    {"high", 10.01f, 2, "CALIBRATION_FAILED_HIGH"},
};
enum CalibPhase { CALIB_PROMPT = 0, CALIB_STABILIZING = 1, CALIB_CALIBRATE = 2, CALIB_POINT_DONE = 3 };
}  // namespace

void PlantOSController::logPhCalibrationPrompt(int point) {
    calib_confirmed_ = false;
    ESP_LOGW(TAG, "pH calibration %d/3: %srinse the probe, put it into pH %.2f buffer, then press 'pH Calibration: Next'",
             point + 1, calib_note_.empty() ? "" : (calib_note_ + ". ").c_str(), CALIB_POINTS[point].ph);
}

void PlantOSController::advancePhCalibrationStep(uint32_t now) {
    // MID_COMPLETE + 1 = LOW_PROMPT, HIGH_COMPLETE + 1 = COMPLETE (enum order)
    calib_step_ = static_cast<CalibrationStep>(static_cast<int>(calib_step_) + 1);
    calib_step_start_time_ = now;
    int offset = static_cast<int>(calib_step_) - static_cast<int>(CalibrationStep::MID_PROMPT);
    if (calib_step_ != CalibrationStep::COMPLETE && offset % 4 == CALIB_PROMPT) {
        logPhCalibrationPrompt(offset / 4);
    }
}

void PlantOSController::handlePhCalibrating() {
    // Yellow fast blink - pH sensor calibration with robust averaging
    // 3-point calibration sequence: Mid (7.00) → Low (4.00) → High (10.01)
    // Each point waits for stable readings before proceeding

    if (!hal_) {
        ESP_LOGE(TAG, "HAL not configured - cannot calibrate");
        transitionTo(ControllerState::ERROR);
        return;
    }

    // Check if sensor hardware is actually connected and responding
    if (!hal_->isPhSensorReady()) {
        ESP_LOGE(TAG, "pH calibration aborted: sensor not responding (UART GPIO18/19, power)");
        alerts().raiseWithContext(
            "PH_SENSOR_HARDWARE_FAILURE",
            "pH sensor hardware not responding",
            "isPhSensorReady() returned false",
            "Check UART (TX=GPIO18, RX=GPIO19) and sensor power",
            "pH calibration",
            "Calibration aborted. Fix the sensor and start it again.",
            0
        );
        // Ensure verbose mode is off even on error
        hal_->setPhVerbose(false);
        transitionTo(ControllerState::ERROR);
        return;
    }

    uint32_t now = esphome::millis();
    uint32_t elapsed = now - calib_step_start_time_;

    if (calib_step_ == CalibrationStep::COMPLETE) {
        finishPhCalibration();
        return;
    }
    int offset = static_cast<int>(calib_step_) - static_cast<int>(CalibrationStep::MID_PROMPT);
    if (offset < 0 || offset >= 12) {  // IDLE or out of range
        ESP_LOGW(TAG, "Unexpected calibration step");
        transitionTo(ControllerState::IDLE);
        return;
    }
    const CalibPoint &point = CALIB_POINTS[offset / 4];

    switch (offset % 4) {
        case CALIB_PROMPT:
            if (calib_confirmed_) {
                calib_confirmed_ = false;
                calib_note_.clear();
                ESP_LOGI(TAG, "pH calibration %d/3: probe in pH %.2f, measuring until stable", offset / 4 + 1, point.ph);
                sendTemperatureCompensation();  // before the calibration readings
                resetCalibrationBatch();
                advancePhCalibrationStep(now);
            } else if (elapsed >= CALIB_CONFIRM_TIMEOUT_MS) {
                ESP_LOGW(TAG, "pH calibration: no 'Next' within %u min - cancelled",
                         (unsigned)(CALIB_CONFIRM_TIMEOUT_MS / 60000));
                onLeavePhCalibration("no 'Next' within 30 min");
                if (psm_) psm_->clearEvent();
                transitionTo(calib_return_state_);
            }
            break;

        case CALIB_STABILIZING:
            if (stepPhCalibrationBatch(point.name, now)) {
                advancePhCalibrationStep(now);
            }
            break;

        case CALIB_CALIBRATE:
            if (std::fabs(calib_stable_mean_ - point.ph) > CALIB_MAX_DEVIATION) {
                // Never calibrate a wrong liquid as this buffer: ask again
                char note[96];
                snprintf(note, sizeof(note), "Probe read %.2f, expected %.2f - wrong buffer or still in the tank?",
                         calib_stable_mean_, point.ph);
                calib_note_ = note;
                ESP_LOGW(TAG, "pH calibration %s point: %s Not calibrated", point.name, note);
                calib_step_ = static_cast<CalibrationStep>(static_cast<int>(CalibrationStep::MID_PROMPT) +
                                                           (offset / 4) * 4 + CALIB_PROMPT);
                calib_step_start_time_ = now;
                logPhCalibrationPrompt(offset / 4);
                break;
            }
            if (!hal_->startPhCalibration(point.ph, point.index)) {
                ESP_LOGE(TAG, "pH calibration %s point (pH %.2f): command FAILED", point.name, point.ph);
                char reason[48];
                snprintf(reason, sizeof(reason), "pH %.2f calibration command failed", point.ph);
                alerts().raiseWithContext(
                    point.alert, reason, "HAL startPhCalibration() returned false",
                    "Check the buffer solution and the probe, then start the calibration again",
                    "3-point pH calibration", "Calibration aborted.", 0);
                // Ensure verbose mode is off even on error
                hal_->setPhVerbose(false);
                transitionTo(ControllerState::ERROR);
                return;
            }
            ESP_LOGI(TAG, "pH calibration %s point (pH %.2f) saved on the EZO (probe read %.2f)", point.name,
                     point.ph, calib_stable_mean_);
            calib_points_done_++;
            advancePhCalibrationStep(now);
            break;

        case CALIB_POINT_DONE:
            if (elapsed >= 1000) {  // Wait 1s for command to complete
                advancePhCalibrationStep(now);
            }
            break;
    }
}

bool PlantOSController::stepPhCalibrationBatch(const char *point_name, uint32_t now) {
    // 5 batches of 20 readings at 1 s. NOTE: CALIB_BATCH_WAIT (30 s between batches) was never
    // effective: the next reading was always taken before the wait was checked. The dead wait
    // check was removed on 2026-11-14; timing is unchanged (pinned in tests/test_ph_calibration.cpp).
    if (calib_readings_in_batch_ < CALIB_READINGS_PER_BATCH) {
        if (now - calib_last_reading_time_ >= CALIB_READING_INTERVAL) {
            float ph_value;
            if (hal_->takeSinglePhReading(ph_value)) {
                calib_batch_sum_ += ph_value;
                calib_readings_in_batch_++;
                calib_last_reading_time_ = now;
                calib_last_reading_ = ph_value;
                ESP_LOGD(TAG, "pH calib %s: batch %u reading %u: %.2f", point_name, (unsigned)(calib_current_batch_ + 1),
                         (unsigned)calib_readings_in_batch_, ph_value);
            } else {
                ESP_LOGD(TAG, "pH calib %s: reading failed, retrying", point_name);
            }
        }
        return false;
    }

    // Batch complete
    float batch_avg = calib_batch_sum_ / CALIB_READINGS_PER_BATCH;
    calib_batch_averages_[calib_current_batch_] = batch_avg;
    ESP_LOGI(TAG, "pH calib %s: batch %u/%u mean %.2f", point_name, (unsigned)(calib_current_batch_ + 1),
             (unsigned)CALIB_TOTAL_BATCHES, batch_avg);
    calib_current_batch_++;

    if (calib_current_batch_ >= CALIB_TOTAL_BATCHES) {
        if (checkCalibrationStability()) {
            calib_stable_mean_ = (calib_batch_averages_[calib_current_batch_ - 1] +
                                  calib_batch_averages_[calib_current_batch_ - 2] +
                                  calib_batch_averages_[calib_current_batch_ - 3]) / 3.0f;
            return true;
        }
        ESP_LOGW(TAG, "pH calib %s: not stable - restarting the stability check", point_name);
        resetCalibrationBatch();
    } else {
        calib_readings_in_batch_ = 0;  // next batch
        calib_batch_sum_ = 0.0f;
    }
    return false;
}

void PlantOSController::finishPhCalibration() {
    ESP_LOGI(TAG, "3-point pH calibration complete - rinse the probe and put it back into the tank");
    {
        char buf[96];
        if (hal_ && hal_->hasTime()) {
            time_t t = static_cast<time_t>(hal_->getCurrentTimestamp());
            struct tm tm_buf;
            localtime_r(&t, &tm_buf);
            snprintf(buf, sizeof(buf), "Done %02d.%02d. %02d:%02d: 3 points saved. Rinse the probe, put it back into the tank",
                     tm_buf.tm_mday, tm_buf.tm_mon + 1, tm_buf.tm_hour, tm_buf.tm_min);
        } else {
            snprintf(buf, sizeof(buf), "Done: 3 points saved. Rinse the probe, put it back into the tank");
        }
        calib_result_ = buf;
    }

    // Disable verbose mode - calibration complete
    hal_->setPhVerbose(false);

    // Query calibration status to verify
    hal_->queryPhCalibrationStatus();

    // Clear any calibration failure alerts from previous attempts
    for (const CalibPoint &p : CALIB_POINTS) {
        alerts().resolve(p.alert);
    }

    // Save pH calibration timestamp for reminder tracking (Phase 7)
    if (psm_ && hal_ && hal_->hasTime()) {
        last_ph_calibration_ts_ = hal_->getCurrentTimestamp();
        psm_->saveInt32(NVS_KEY_PH_CALIB_TS, (int32_t)last_ph_calibration_ts_);
        alerts().resolve("PH_CALIBRATION_DUE");
    }

    // Clear PSM event
    if (psm_) {
        psm_->clearEvent();
    }

    calib_step_ = CalibrationStep::IDLE;
    transitionTo(calib_return_state_);  // back to PAUSE when started there
}

void PlantOSController::onLeavePhCalibration(const char *reason) {
    if (hal_) hal_->setPhVerbose(false);
    if (calib_step_ == CalibrationStep::IDLE || calib_step_ == CalibrationStep::COMPLETE) {
        calib_step_ = CalibrationStep::IDLE;
        return;
    }
    int offset = static_cast<int>(calib_step_) - static_cast<int>(CalibrationStep::MID_PROMPT);
    char buf[160];
    if (calib_points_done_ == 0) {
        snprintf(buf, sizeof(buf), "Cancelled at step %d/3 (%s). Nothing changed on the probe", offset / 4 + 1, reason);
    } else {
        // EZO: a mid calibration clears low/high, so a partial run leaves a 1- or 2-point calibration
        snprintf(buf, sizeof(buf), "Cancelled at step %d/3 (%s). %u of 3 points saved: run the full calibration again",
                 offset / 4 + 1, reason, (unsigned)calib_points_done_);
    }
    calib_result_ = buf;
    ESP_LOGW(TAG, "pH calibration: %s", buf);
    calib_step_ = CalibrationStep::IDLE;
    calib_confirmed_ = false;
    calib_note_.clear();
}

void PlantOSController::resetCalibrationBatch() {
    // Reset all calibration batch tracking variables
    ESP_LOGD(TAG, "Resetting calibration batch tracking");

    for (size_t i = 0; i < CALIB_TOTAL_BATCHES; i++) {
        calib_batch_averages_[i] = 0.0f;
    }

    calib_current_batch_ = 0;
    calib_readings_in_batch_ = 0;
    calib_batch_sum_ = 0.0f;
    calib_last_reading_time_ = 0;
}

bool PlantOSController::checkCalibrationStability() {
    // Check if last 3 batches are within 0.1 pH difference
    // Requires at least 3 batches to check

    if (calib_current_batch_ < 3) {
        ESP_LOGW(TAG, "Calibration stability: need 3 batches, have %u", (unsigned)calib_current_batch_);
        return false;
    }

    // Get last 3 batch averages
    float batch1 = calib_batch_averages_[calib_current_batch_ - 3];
    float batch2 = calib_batch_averages_[calib_current_batch_ - 2];
    float batch3 = calib_batch_averages_[calib_current_batch_ - 1];

    // Calculate max difference between any two batches
    float max_diff = dosing_math::maxPairwiseDiff(batch1, batch2, batch3);

    bool is_stable = max_diff <= CALIB_STABILITY_THRESHOLD;
    ESP_LOGI(TAG, "Calibration stability: last batches %.2f / %.2f / %.2f, spread %.3f (max %.1f) -> %s",
             batch1, batch2, batch3, max_diff, CALIB_STABILITY_THRESHOLD, is_stable ? "stable" : "NOT stable");
    return is_stable;
}

void PlantOSController::sendTemperatureCompensation() {
    if (!hal_->hasTemperature()) {
        ESP_LOGD(TAG, "No temperature - pH compensation skipped");
        return;
    }

    float temp = hal_->readTemperature();
    ESP_LOGD(TAG, "pH temperature compensation %.1f C", temp);

    if (hal_->sendPhTemperatureCompensation(temp)) {
        ESP_LOGD(TAG, "Temperature compensation successful");
    } else {
        ESP_LOGW(TAG, "pH temperature compensation (%.1f C) failed", temp);
    }
}

// ============================================================================
// pH dosing helpers
// ============================================================================

uint32_t PlantOSController::calculatePhMixingDuration() const {
    // Linear formula based on tank volume (docs/CONTROL_LOGIC.md, 70L-optimized):
    // - 1.7L → 30 seconds  (30,000 ms)
    // - 70L  → 600 seconds (600,000 ms = 10 min)
    // The formula itself is dosing_math::phMixingDurationRawMs().

    float volume_L = 10.0f;  // Default fallback
    if (hal_) {
        volume_L = hal_->getTankVolume();
    }

    // Apply linear formula
    float duration_ms = dosing_math::phMixingDurationRawMs(volume_L);

    // Safety bounds: min 30s, max 600s (10 min)
    if (duration_ms < 30000.0f) {
        ESP_LOGD(TAG, "pH mixing %.1f s -> 30 s minimum", duration_ms / 1000.0f);
        duration_ms = 30000.0f;
    } else if (duration_ms > 600000.0f) {
        ESP_LOGD(TAG, "pH mixing %.1f s -> 600 s maximum", duration_ms / 1000.0f);
        duration_ms = 600000.0f;
    }

    uint32_t duration_ms_int = static_cast<uint32_t>(duration_ms);
    ESP_LOGD(TAG, "pH mixing %.1f s for %.1f L", duration_ms / 1000.0f, volume_L);

    // No longer x no_air_settle_factor_ in a preset without a PlantOS air pump: PH_MEASURING waits
    // for the predicted end value anyway (Mutter has its own air pump running all the time).
    return duration_ms_int;
}

float PlantOSController::calculateAcidDoseML(float current_ph) {
    // Adaptive K-factor formula (docs/CONTROL_LOGIC.md):
    // dose_ml = (current_ph - PH_CORRECTION_TARGET) * tank_volume_L * ph_K_
    // PH_CORRECTION_TARGET (5.85) is the biological target, not the trigger threshold.

    float ph_delta = current_ph - PH_CORRECTION_TARGET;
    if (ph_delta <= 0.0f) {
        return 0.0f;  // Already at or below target
    }

    float tank_volume_L = hal_ ? hal_->getTankVolume() : 10.0f;
    // dose = pH_delta × volume_L × K × PH_DOSE_FRACTION, clamped to [PH_MIN_DOSE_ML, cap by tank size]:
    // undershoot and dose again rather than overshoot (no base pump).
    float max_ml = dosing_math::acidMaxDoseMl(tank_volume_L, PH_MAX_DOSE_ML_PER_L, PH_MIN_DOSE_ML, PH_MAX_DOSE_ML);
    float dose_ml = dosing_math::acidDoseMl(ph_delta, tank_volume_L, ph_K_ * PH_DOSE_FRACTION, PH_MIN_DOSE_ML,
                                            max_ml);

    ESP_LOGI(TAG, "Acid dose: dpH %.3f x %.1f L x K %.4f x %.1f = %.2f mL (limits %.1f-%.2f)",
             ph_delta, tank_volume_L, ph_K_, PH_DOSE_FRACTION, dose_ml, PH_MIN_DOSE_ML, max_ml);

    return dose_ml;
}

const char *PlantOSController::phKKey() const {
    static const char *const KEYS[preset_model::PRESET_COUNT] = {"PhK0", "PhK1", "PhK"};
    return KEYS[profile_.active()];
}

void PlantOSController::loadPhKForActivePreset() {
    if (!psm_) return;
    float k = psm_->loadFloat(phKKey(), -1.0f);
    if (k < 0.0f) {
        ph_K_ = ph_K_default_;
    } else if (!(k >= PH_K_MIN && k <= PH_K_MAX)) {
        ESP_LOGW(TAG, "pH K %.4f (%s) in NVS outside %.2f-%.2f - using default %.4f", k, profile_.active_name(),
                 PH_K_MIN, PH_K_MAX, ph_K_default_);
        char msg[112];
        snprintf(msg, sizeof(msg), "pH K %.2f of preset %s was outside %.2f-%.2f, reset to %.2f - check the slider",
                 k, profile_.active_name(), PH_K_MIN, PH_K_MAX, ph_K_default_);
        alerts().raise("PH_K_OUT_OF_RANGE", msg);
        ph_K_ = ph_K_default_;
        psm_->saveFloat(phKKey(), ph_K_);
    } else {
        ph_K_ = k;
    }
    ESP_LOGI(TAG, "pH K %.4f (preset %s%s)", ph_K_, profile_.active_name(), k < 0.0f ? ", default" : "");

    // Settle time constants of this preset (ph_settle.h)
    const float t1 = psm_->loadFloat(phTauKey(1), -1.0f);
    const float t2 = psm_->loadFloat(phTauKey(2), -1.0f);
    ph_tau1_s_ = (t1 >= ph_settle::TAU1_MIN_S && t1 <= ph_settle::TAU1_MAX_S) ? t1 : ph_settle::DEFAULT_TAU1_S;
    ph_tau2_s_ = (t2 >= ph_settle::TAU2_MIN_S && t2 <= ph_settle::TAU2_MAX_S) ? t2 : ph_settle::DEFAULT_TAU2_S;
    ESP_LOGI(TAG, "pH settle tau %.1f / %.1f min (preset %s%s)", ph_tau1_s_ / 60.0f, ph_tau2_s_ / 60.0f,
             profile_.active_name(), t1 < 0.0f ? ", default" : "");
    if (ph_k_update_callback_) ph_k_update_callback_(ph_K_);  // slider shows the K in use
}

float PlantOSController::acidFlowMlS() const {
    const float f = hal_ ? hal_->getPumpConfig(ACID_PUMP).flow_rate_ml_s : 0.0f;
    return f > 0.0f ? f : 1.0f;  // unknown pump: 1 mL/s like pumpflow()
}

float PlantOSController::acidDoseRunS(float ml) const {
    return dosing_math::pulseRunS(ml, acidFlowMlS(), acid_dead_s_);
}

void PlantOSController::loadAcidPumpCalibration() {
    if (!psm_ || !hal_) return;
    const float flow = psm_->loadFloat("AcidFlow", -1.0f);
    const float dead = psm_->loadFloat("AcidDead", 0.0f);
    acid_cal_pwm_ = psm_->loadFloat("AcidCalPwm", -1.0f);
    if (flow >= 0.3f && flow <= 8.0f && dead >= -0.3f && dead <= 0.6f) {
        hal_->setPumpConfig(ACID_PUMP, flow, hal_->getPumpConfig(ACID_PUMP).pwm_intensity);
        acid_dead_s_ = dead;
        ESP_LOGI(TAG, "Acid pump: %.3f mL/s, dead time %.3f s (pulse calibration at %.0f%% PWM)", flow, dead,
                 acid_cal_pwm_ * 100.0f);
    } else {
        acid_cal_pwm_ = -1.0f;
        ESP_LOGI(TAG, "Acid pump: %.3f mL/s (YAML), no pulse calibration", acidFlowMlS());
    }
}

const char *PlantOSController::phTauKey(int which) const {
    static const char *const KEYS1[preset_model::PRESET_COUNT] = {"PhTa0", "PhTa1", "PhTa"};
    static const char *const KEYS2[preset_model::PRESET_COUNT] = {"PhTb0", "PhTb1", "PhTb"};
    return (which == 1 ? KEYS1 : KEYS2)[profile_.active()];
}

// ============================================================================
// pH settle watch: 60 min of pH after the last dose -> tau1/tau2 and K (ph_settle.h)
// ============================================================================

void PlantOSController::startPhSettleWatch() {
    if (settle_.active) ESP_LOGI(TAG, "pH settle watch: restarted by a further dose");
    settle_.active = true;
    settle_.fitting = false;
    settle_.start_ms = esphome::millis();
    settle_.last_sample_ms = settle_.start_ms - PH_SETTLE_SAMPLE_MS;  // first sample right away
    settle_.on_counts = tankActuatorOnCounts();
    settle_.preset = profile_.active();
    settle_.start_ph = ph_cycle_start_ph_;
    settle_.total_ml = ph_cycle_total_ml_;
    settle_.n = 0;
    settle_.i0 = 0;
}

void PlantOSController::abortPhSettleWatch(const char *why) {
    if (!settle_.active) return;
    settle_.active = false;
    settle_.fitting = false;
    ESP_LOGI(TAG, "pH settle watch aborted after %u min: %s (no K / tau learning)",
             (unsigned)((esphome::millis() - settle_.start_ms) / 60000), why);
}

void PlantOSController::updatePhSettleWatch() {
    if (!settle_.active) return;
    if (settle_.fitting) {
        if (settle_.fit.step(1)) finishPhSettleWatch();  // one grid point per loop (no FPU: a few ms)
        return;
    }
    // A further dose of the same cycle restarts the watch when it ends
    if (current_state_ == ControllerState::PH_INJECTING) return;
    if (profile_.active() != settle_.preset) return abortPhSettleWatch("preset switched");
    switch (current_state_) {
        case ControllerState::PH_CALIBRATING:
        case ControllerState::EC_CALIBRATING: return abortPhSettleWatch("calibration");
        case ControllerState::PAUSE: return abortPhSettleWatch("PAUSE");
        case ControllerState::SHUTDOWN: return abortPhSettleWatch("SHUTDOWN");
        case ControllerState::ERROR: return abortPhSettleWatch("ERROR");
        default: break;
    }
    if (tankActuatorOnCounts() != settle_.on_counts) return abortPhSettleWatch("a pump or valve changed the tank");

    const uint32_t now = esphome::millis();
    if (now - settle_.last_sample_ms >= PH_SETTLE_SAMPLE_MS && settle_.n < PhSettleWatch::CAP) {
        settle_.last_sample_ms = now;
        if (hal_ && hal_->hasPhValue()) {
            const float ph = hal_->readPH();
            if (ph >= 3.0f && ph <= 10.0f) {
                settle_.t[settle_.n] = (now - settle_.start_ms) / 1000.0f;
                settle_.ph[settle_.n] = ph;
                settle_.n++;
            }
        }
    }
    if (now - settle_.start_ms < PH_SETTLE_WATCH_MS) return;

    // Fit from the plume minimum (first 15 min) on
    size_t search = 0;
    while (search < settle_.n && settle_.t[search] <= 900.0f) search++;
    settle_.i0 = ph_settle::plumeMinIndex(settle_.ph, search);
    if (settle_.n < settle_.i0 + 40) return abortPhSettleWatch("too few pH readings");
    settle_.fit.start(settle_.t + settle_.i0, settle_.ph + settle_.i0, settle_.n - settle_.i0);
    settle_.fitting = true;
}

void PlantOSController::finishPhSettleWatch() {
    settle_.active = false;
    settle_.fitting = false;
    const ph_settle::Fit &f = settle_.fit.best();
    const size_t n = settle_.n;
    float last = 0.0f;
    for (size_t k = n - 4; k < n; k++) last += settle_.ph[k] / 4.0f;
    const float bottom = settle_.ph[settle_.i0];

    // The fitted end value, if it fits and is plausible against the last readings (the pH only
    // rises after the plume; 60 min cover >= 3 tau2 in Mutter)
    const bool fit_ok = f.ok && f.rms <= 0.03f && f.end >= last - 0.05f && f.end <= last + 0.3f;
    const float end = fit_ok ? f.end : last;
    ESP_LOGI(TAG, "pH settle fit (60 min after the dose, %u readings): %.3f - %.3f e^(-t/%.1f min) - %.3f e^(-t/%.1f min), "
             "rms %.4f%s; plume bottom %.2f, now %.2f, end %.2f",
             (unsigned)(n - settle_.i0), f.end, f.a, settle_.fit.tau1() / 60.0f, f.b, settle_.fit.tau2() / 60.0f, f.rms,
             fit_ok ? "" : " (not used)", bottom, last, end);

    // tau1/tau2: only from a clear two-phase rise
    if (fit_ok && end - bottom >= 0.1f && f.a >= 0.0f && f.b >= 0.03f) {
        const float old1 = ph_tau1_s_, old2 = ph_tau2_s_;
        ph_tau1_s_ = ph_settle::tauUpdate(ph_tau1_s_, settle_.fit.tau1(), ph_settle::TAU_EMA_ALPHA,
                                          ph_settle::TAU1_MIN_S, ph_settle::TAU1_MAX_S);
        ph_tau2_s_ = ph_settle::tauUpdate(ph_tau2_s_, settle_.fit.tau2(), ph_settle::TAU_EMA_ALPHA,
                                          ph_settle::TAU2_MIN_S, ph_settle::TAU2_MAX_S);
        if (psm_) {
            psm_->saveFloat(phTauKey(1), ph_tau1_s_);
            psm_->saveFloat(phTauKey(2), ph_tau2_s_);
        }
        ESP_LOGI(TAG, "pH settle tau update: %.1f -> %.1f min, %.1f -> %.1f min (preset %s)", old1 / 60.0f,
                 ph_tau1_s_ / 60.0f, old2 / 60.0f, ph_tau2_s_ / 60.0f, profile_.active_name());
    } else {
        ESP_LOGI(TAG, "pH settle tau kept (%.1f / %.1f min): no clear two-phase rise", ph_tau1_s_ / 60.0f,
                 ph_tau2_s_ / 60.0f);
    }

    // K from the end value; overshoot below the target range weighs more
    float target_min, target_max;
    phTargetRange(target_min, target_max);
    const bool below = end < target_min;
    updatePhKFactor(settle_.start_ph, end, settle_.total_ml, below ? PH_K_OVERSHOOT_ALPHA : PH_K_EMA_ALPHA);
    if (below) {
        char msg[128];
        snprintf(msg, sizeof(msg), "pH %.2f -> %.2f after %.1f mL acid (settled after 60 min), %.2f below target %.2f",
                 settle_.start_ph, end, settle_.total_ml, target_min - end, target_min);
        alerts().raise("PH_OVERDOSE", msg);
    } else {
        alerts().resolve("PH_OVERDOSE");
        alerts().resolve("PH_TOO_LOW");
    }
}

void PlantOSController::phTargetRange(float &target_min, float &target_max) const {
    target_min = PH_TARGET_MIN;  // Fallback: 5.5
    target_max = PH_TARGET_MAX;  // Fallback: 6.5
    if (calendar_manager_) {
        auto schedule = calendar_manager_->get_schedule(calendar_manager_->get_current_day());
        target_min = schedule.target_ph_min;
        target_max = schedule.target_ph_max;
    }
}

void PlantOSController::updatePhKFactor(float ph_before, float ph_after, float ml_total, float alpha) {
    float ph_delta = ph_before - ph_after;
    float tank_volume_L = hal_ ? hal_->getTankVolume() : 10.0f;

    // Guard conditions: only learn from clean, meaningful correction cycles
    if (ph_delta <= 0.05f) {
        ESP_LOGD(TAG, "K-factor update skipped: pH delta too small (%.3f < 0.05)", ph_delta);
        return;
    }
    if (ml_total <= 0.1f) {
        ESP_LOGD(TAG, "K-factor update skipped: ml dosed too small (%.2f < 0.1)", ml_total);
        return;
    }
    if (ph_cycle_water_filled_) {
        ESP_LOGD(TAG, "K-factor update skipped: water was added during cycle (dilution effect)");
        return;
    }
    if (ph_cycle_aborted_) {
        ESP_LOGD(TAG, "K-factor update skipped: cycle was aborted");
        return;
    }

    // K_observed = mL / (pH_delta × volume_L), clamped; K_new = EMA of K_observed and ph_K_
    const dosing_math::KUpdate k = dosing_math::phKUpdate(ml_total, ph_delta, tank_volume_L, ph_K_,
                                                          alpha, PH_K_MIN, PH_K_MAX);
    float K_observed = k.observed;
    float K_new = k.updated;

    ESP_LOGI(TAG, "pH K update: observed %.4f, new %.4f (was %.4f, weight %.2f); pH %.2f->%.2f (d %.3f), %.2f mL, %.1f L",
             K_observed, K_new, ph_K_, alpha, ph_before, ph_after, ph_delta, ml_total, tank_volume_L);

    ph_K_ = K_new;
    if (ph_k_update_callback_) ph_k_update_callback_(ph_K_);

    // Persist to NVS
    if (psm_) {
        psm_->saveFloat(phKKey(), ph_K_);
        ESP_LOGD(TAG, "pH K-factor saved to NVS: %.4f", ph_K_);
    }
}

float PlantOSController::calculateRobustPhAverage() {
    // Trimmed mean of ph_readings_ (10 % dropped from each end)
    return dosing_math::robustAverage(ph_readings_);
}
} // namespace plantos_controller
