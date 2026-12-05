// Operator API: the calls behind the web UI buttons, switches, numbers and text sensors in
// plantOS.yaml. Each YAML lambda is one call into this file (or a start*/set* method), so
// the logic and the logging live here and actuator commands go Controller -> SafetyGate -> HAL.
// Part of PlantOSController (declared in controller.h).
#include "controller.h"
#include "dosing_math.h"
#include "esphome/components/plantos_hal/hal.h"
#include "esphome/components/actuator_safety_gate/ActuatorSafetyGate.h"
#include "esphome/components/calendar_manager/CalendarManager.h"
#include "esphome/components/persistent_state_manager/persistent_state_manager.h"
#include "esphome/components/number/number.h"
#include "esphome/components/time/real_time_clock.h"
#ifdef ESP_PLATFORM
#include <esp_system.h>
#endif
#include <cmath>
#include <cstdio>
#include <cstring>

namespace plantos_controller {

void PlantOSController::set_ph_k_number(esphome::number::Number* number) {
    if (!number) return;
    set_ph_k_update_callback([number](float k) { number->publish_state(k); });
}

void PlantOSController::set_ph_k_factor(float k) {
    if (k < PH_K_MIN) k = PH_K_MIN;
    if (k > PH_K_MAX) k = PH_K_MAX;
    ESP_LOGI(TAG, "pH K set by operator: %.4f -> %.4f (preset %s, saved)", ph_K_, k, profile_.active_name());
    ph_K_ = k;
    alerts().resolve("PH_K_OUT_OF_RANGE");
    if (psm_) psm_->saveFloat(phKKey(), ph_K_);  // survives reboot (before 2026-12-05 the slider was RAM-only)
    if (ph_k_update_callback_) ph_k_update_callback_(ph_K_);  // slider shows the clamped value at once
}

// ============================================================================
// pH calibration (web UI)
// ============================================================================

void PlantOSController::confirmPhCalibrationStep() {
    int offset = static_cast<int>(calib_step_) - static_cast<int>(CalibrationStep::MID_PROMPT);
    if (current_state_ != ControllerState::PH_CALIBRATING || offset < 0 || offset >= 12 || offset % 4 != 0) {
        ESP_LOGW(TAG, "pH Calibration: Next ignored (no buffer prompt open)");
        return;
    }
    calib_confirmed_ = true;
}

void PlantOSController::cancelPhCalibration() {
    if (current_state_ != ControllerState::PH_CALIBRATING) {
        ESP_LOGW(TAG, "pH Calibration: Cancel ignored (not calibrating)");
        return;
    }
    onLeavePhCalibration("cancelled by operator");
    if (psm_) psm_->clearEvent();
    transitionTo(calib_return_state_);
}

std::string PlantOSController::phCalibrationText() const {
    static const float BUFFERS[3] = {7.00f, 4.00f, 10.01f};
    int offset = static_cast<int>(calib_step_) - static_cast<int>(CalibrationStep::MID_PROMPT);
    if (current_state_ != ControllerState::PH_CALIBRATING || offset < 0 || offset >= 12) {
        return calib_result_.empty() ? std::string("Not running. Start with 'Start pH Calibration'") : calib_result_;
    }
    const int point = offset / 4;
    const float ph = BUFFERS[point];
    char buf[200];
    switch (offset % 4) {
        case 0:
            snprintf(buf, sizeof(buf), "Step %d/3: %s%srinse the probe, put it into pH %.2f buffer, then press 'pH Calibration: Next'",
                     point + 1, calib_note_.c_str(), calib_note_.empty() ? "" : ". ", ph);
            break;
        case 1:
            if (calib_readings_in_batch_ == 0 && calib_current_batch_ == 0) {
                snprintf(buf, sizeof(buf), "Step %d/3 pH %.2f: measuring - keep the probe still", point + 1, ph);
            } else {
                snprintf(buf, sizeof(buf), "Step %d/3 pH %.2f: measuring until stable, batch %u/%u, reads %.2f - keep the probe still",
                         point + 1, ph, (unsigned)(calib_current_batch_ + 1), (unsigned)CALIB_TOTAL_BATCHES,
                         calib_last_reading_);
            }
            break;
        default:
            snprintf(buf, sizeof(buf), "Step %d/3 pH %.2f: stable at %.2f, saving", point + 1, ph, calib_stable_mean_);
            break;
    }
    return buf;
}

// ============================================================================
// Manual actuator commands and timed tests
// ============================================================================

bool PlantOSController::commandActuator(const char* actuator_id, bool on) {
    // ON for an actuator the active preset lacks: refused here with the reason (the gate would
    // reject it too). OFF always passes. The gate logs approvals and rejections itself.
    if (on && !actuatorAvailable(actuator_id, actuator_id)) return false;
    return requestPump(actuator_id, on, 0);
}

void PlantOSController::startActuatorTest(const char* actuator_id, uint32_t run_ms, uint32_t gate_max_s) {
    ActuatorTest* slot = nullptr;
    for (auto& t : actuator_tests_) {
        if (t.id && strcmp(t.id, actuator_id) == 0) {
            ESP_LOGW(TAG, "Test %s already running", actuator_id);
            return;
        }
        if (!t.id && !slot) slot = &t;
    }
    if (!slot) {
        ESP_LOGW(TAG, "Test %s refused: too many tests running", actuator_id);
        return;
    }
    if (!actuatorAvailable(actuator_id, "Actuator test")) return;
    if (!requestPump(actuator_id, true, gate_max_s)) {
        ESP_LOGW(TAG, "Test %s rejected by safety gate", actuator_id);
        return;
    }
    slot->id = actuator_id;
    slot->start_ms = esphome::millis();
    slot->run_ms = run_ms;
    ESP_LOGI(TAG, "Test %s ON for %.2f s", actuator_id, run_ms / 1000.0f);
}

void PlantOSController::startPumpTest(const char* pump_id) {
    if (hal_) {
        ESP_LOGI(TAG, "Pump test %s: 10 s at %.0f%% PWM, measure the volume (mL / 10 = mL/s)", pump_id,
                 hal_->getPumpConfig(pump_id).pwm_intensity * 100.0f);
    }
    startActuatorTest(pump_id, 10000, 10);
}

void PlantOSController::startPumpDoseTest(const char* pump_id, float ml) {
    if (!hal_) return;
    float duration_s = hal_->pumpflow(pump_id, ml);
    if (!(duration_s > 0.0f)) {
        ESP_LOGW(TAG, "Dose test %s: no valid duration for %.1f mL", pump_id, ml);
        return;
    }
    uint32_t run_ms = static_cast<uint32_t>(duration_s * 1000.0f);
    ESP_LOGI(TAG, "Dose test %s: %.1f mL = %.2f s, check the dispensed volume", pump_id, ml, duration_s);
    startActuatorTest(pump_id, run_ms, static_cast<uint32_t>(std::ceil(duration_s)));
}

void PlantOSController::startValveTest() {
    startActuatorTest(WATER_VALVE, 3000, 10);
}

void PlantOSController::startAcidPulseTest(int which) {
    if (which < 0 || which > 1) return;
    if (acid_pulse_test_.which >= 0) {
        ESP_LOGW(TAG, "Acid pulse test already running");
        return;
    }
    switch (current_state_) {
        case ControllerState::IDLE:
        case ControllerState::PAUSE:
        case ControllerState::SHUTDOWN: break;
        default:
            ESP_LOGW(TAG, "Acid pulse test refused in %s (IDLE, PAUSE or SHUTDOWN only)", getStateAsString().c_str());
            return;
    }
    if (!actuatorAvailable(ACID_PUMP, "Acid pulse test")) return;
    acid_pulse_test_ = AcidPulseTest{};
    acid_pulse_test_.which = which;
    acid_pulse_test_.left = ACID_PULSES;
    acid_pulse_test_.t_ms = esphome::millis() - ACID_PULSE_PAUSE_MS;  // first pulse right away
    ESP_LOGW(TAG, "Acid pulse test: %u pulses of %.1f s at %.0f%% PWM - acid hose into a measuring cylinder, "
             "enter the total volume afterwards", (unsigned)ACID_PULSES, ACID_PULSE_MS[which] / 1000.0f,
             hal_ ? hal_->getPumpConfig(ACID_PUMP).pwm_intensity * 100.0f : 0.0f);
}

void PlantOSController::updateAcidPulseTest() {
    AcidPulseTest &t = acid_pulse_test_;
    if (t.which < 0) return;
    const uint32_t now = esphome::millis();
    if (t.on) {
        if (now - t.t_ms < ACID_PULSE_MS[t.which]) return;
        requestPump(ACID_PUMP, false, 0);
        const uint32_t ran = esphome::millis() - t.t_ms;
        t.on = false;
        t.sum_on_ms += ran;
        t.done++;
        t.t_ms = now;
        if (t.done == ACID_PULSES) {
            acid_pulse_avg_s_[t.which] = t.sum_on_ms / 1000.0f / ACID_PULSES;
            acid_pulse_ml_[t.which] = 0.0f;  // a new run needs a new volume
            ESP_LOGI(TAG, "Acid pulse test %.1f s done: %u pulses, %.3f s each on average - enter the volume",
                     ACID_PULSE_MS[t.which] / 1000.0f, (unsigned)ACID_PULSES, acid_pulse_avg_s_[t.which]);
            t = AcidPulseTest{};
        }
        return;
    }
    if (now - t.t_ms < ACID_PULSE_PAUSE_MS) return;
    if (!requestPump(ACID_PUMP, true, 2)) {
        ESP_LOGW(TAG, "Acid pulse test aborted: pump rejected by the safety gate");
        t = AcidPulseTest{};
        return;
    }
    t.on = true;
    t.t_ms = esphome::millis();
}

void PlantOSController::setAcidPulseVolume(int which, float ml) {
    if (which < 0 || which > 1 || !(ml >= 0.0f)) return;
    acid_pulse_ml_[which] = ml;
    if (ml > 0.0f) ESP_LOGI(TAG, "Acid pulse test %.1f s: %.2f mL entered", ACID_PULSE_MS[which] / 1000.0f, ml);
}

void PlantOSController::applyAcidPulseCalibration() {
    char buf[160];
    if (acid_pulse_avg_s_[0] <= 0.0f || acid_pulse_avg_s_[1] <= 0.0f) {
        acid_cal_result_ = "Run both pulse tests first (0.3 s and 1 s)";
    } else if (acid_pulse_ml_[0] <= 0.0f || acid_pulse_ml_[1] <= 0.0f) {
        acid_cal_result_ = "Enter both measured volumes first";
    } else {
        const auto c = dosing_math::pulseCalibration(acid_pulse_avg_s_[0], acid_pulse_ml_[0] / ACID_PULSES,
                                                     acid_pulse_avg_s_[1], acid_pulse_ml_[1] / ACID_PULSES);
        if (!c.ok) {
            snprintf(buf, sizeof(buf), "Not saved: %s (%.2f mL in 10 x %.3f s, %.2f mL in 10 x %.3f s)", c.error,
                     acid_pulse_ml_[0], acid_pulse_avg_s_[0], acid_pulse_ml_[1], acid_pulse_avg_s_[1]);
            acid_cal_result_ = buf;
        } else {
            const float old_flow = acidFlowMlS(), old_dead = acid_dead_s_;
            const float pwm = hal_ ? hal_->getPumpConfig(ACID_PUMP).pwm_intensity : 1.0f;
            if (hal_) hal_->setPumpConfig(ACID_PUMP, c.flow_ml_s, pwm);
            acid_dead_s_ = c.dead_s;
            acid_cal_pwm_ = pwm;
            if (psm_) {
                psm_->saveFloat("AcidFlow", c.flow_ml_s);
                psm_->saveFloat("AcidDead", c.dead_s);
                psm_->saveFloat("AcidCalPwm", pwm);
            }
            ESP_LOGI(TAG, "Acid pump calibrated: %.3f -> %.3f mL/s, dead time %.3f -> %.3f s at %.0f%% PWM "
                     "(10 x %.3f s = %.2f mL, 10 x %.3f s = %.2f mL)", old_flow, c.flow_ml_s, old_dead, c.dead_s,
                     pwm * 100.0f, acid_pulse_avg_s_[0], acid_pulse_ml_[0], acid_pulse_avg_s_[1], acid_pulse_ml_[1]);
            int n = snprintf(buf, sizeof(buf), "Saved: %.3f mL/s, dead time %.3f s at %.0f%% PWM", c.flow_ml_s,
                             c.dead_s, pwm * 100.0f);
            if (hal_ && hal_->hasTime() && n > 0 && n < (int)sizeof(buf)) {
                time_t now = static_cast<time_t>(hal_->getCurrentTimestamp());
                struct tm tm_buf;
                localtime_r(&now, &tm_buf);
                snprintf(buf + n, sizeof(buf) - n, " (%02d.%02d. %02d:%02d)", tm_buf.tm_mday, tm_buf.tm_mon + 1,
                         tm_buf.tm_hour, tm_buf.tm_min);
            }
            acid_cal_result_ = buf;
            acid_pulse_avg_s_[0] = acid_pulse_avg_s_[1] = 0.0f;
            acid_pulse_ml_[0] = acid_pulse_ml_[1] = 0.0f;
        }
    }
    ESP_LOGI(TAG, "Acid pulse calibration: %s", acid_cal_result_.c_str());
}

std::string PlantOSController::acidPumpCalibrationText() const {
    char buf[200];
    const auto &t = acid_pulse_test_;
    if (t.which >= 0) {
        snprintf(buf, sizeof(buf), "Pulse test %.1f s: pulse %u of %u - hose into the measuring cylinder",
                 ACID_PULSE_MS[t.which] / 1000.0f, (unsigned)(t.done + (t.on ? 1 : 0)), (unsigned)ACID_PULSES);
        return buf;
    }
    if (acid_pulse_avg_s_[0] > 0.0f || acid_pulse_avg_s_[1] > 0.0f) {
        auto part = [&](int i, char *out, size_t len) {
            if (acid_pulse_avg_s_[i] <= 0.0f) snprintf(out, len, "%.1f s: not run", ACID_PULSE_MS[i] / 1000.0f);
            else if (acid_pulse_ml_[i] <= 0.0f) snprintf(out, len, "%.1f s: done, enter the volume", ACID_PULSE_MS[i] / 1000.0f);
            else snprintf(out, len, "%.1f s: %.2f mL", ACID_PULSE_MS[i] / 1000.0f, acid_pulse_ml_[i]);
        };
        char a[48], b[48];
        part(0, a, sizeof(a));
        part(1, b, sizeof(b));
        snprintf(buf, sizeof(buf), "%s | %s%s", a, b,
                 acid_pulse_ml_[0] > 0.0f && acid_pulse_ml_[1] > 0.0f ? " - press Apply" : "");
        return buf;
    }
    if (!acid_cal_result_.empty()) return acid_cal_result_;
    if (acid_cal_pwm_ >= 0.0f) {
        snprintf(buf, sizeof(buf), "%.3f mL/s, dead time %.3f s at %.0f%% PWM", acidFlowMlS(), acid_dead_s_,
                 acid_cal_pwm_ * 100.0f);
    } else {
        snprintf(buf, sizeof(buf), "Not pulse-calibrated: %.3f mL/s (YAML), dead time 0", acidFlowMlS());
    }
    return buf;
}

void PlantOSController::updateActuatorTests() {
    updateAcidPulseTest();
    uint32_t now = esphome::millis();
    for (auto& t : actuator_tests_) {
        if (t.id && now - t.start_ms >= t.run_ms) {
            requestPump(t.id, false, 0);
            ESP_LOGI(TAG, "Test %s OFF after %.2f s", t.id, t.run_ms / 1000.0f);
            t = ActuatorTest{};
        }
    }
}

void PlantOSController::cancelActuatorTests() {
    // Called from turnOffAllPumps(), which switches everything off except the grow light
    if (acid_pulse_test_.which >= 0) {
        acid_pulse_test_ = AcidPulseTest{};
        ESP_LOGW(TAG, "Acid pulse test cancelled (all pumps off)");
    }
    for (auto& t : actuator_tests_) {
        if (t.id && strcmp(t.id, "GrowLight") != 0) t = ActuatorTest{};
    }
}

// ============================================================================
// Settings
// ============================================================================

void PlantOSController::setAirPumpCycling(bool enabled, float on_period_s, float off_period_s) {
    if (!safety_gate_) return;
    if (!profile_.has(preset_model::FN_AIR_PUMP)) {
        // The gate stores the mode and sends nothing; it applies once a preset has the air pump
        ESP_LOGI(TAG, "Air pump cycling %s stored: preset %s has no air pump", enabled ? "ON" : "OFF",
                 profile_.active_name());
    }
    if (enabled) {
        uint32_t on_s = static_cast<uint32_t>(on_period_s);
        uint32_t off_s = static_cast<uint32_t>(off_period_s);
        ESP_LOGI(TAG, "Air pump cycling ON: %us ON / %us OFF", (unsigned)on_s, (unsigned)off_s);
        safety_gate_->setCyclingPeriods(AIR_PUMP, on_s, off_s);
        safety_gate_->enableCycling(AIR_PUMP, true);
    } else {
        ESP_LOGI(TAG, "Air pump cycling OFF (runs 24/7)");
        safety_gate_->enableCycling(AIR_PUMP, false);
    }
}

void PlantOSController::sendPhTempCompensationFromSensor() {
    if (!hal_ || !hal_->hasTemperature()) {
        ESP_LOGE(TAG, "pH temperature compensation: temperature sensor not available");
        return;
    }
    sendPhTempCompensation(hal_->readTemperature());
}

void PlantOSController::sendPhTempCompensation(float temp_c) {
    if (!hal_) return;
    if (hal_->sendPhTemperatureCompensation(temp_c)) {
        ESP_LOGI(TAG, "pH temperature compensation %.1f C sent", temp_c);
    } else {
        ESP_LOGE(TAG, "pH temperature compensation %.1f C failed", temp_c);
    }
}

void PlantOSController::forceTimeSync() {
    if (!time_source_) return;
    ESP_LOGW(TAG, "Force NTP sync: restarting SNTP (time valid before: %s)",
             time_source_->now().is_valid() ? "YES" : "NO");
    time_source_->setup();
}

void PlantOSController::startEcCalibration(float target_us_cm) {
    setEcCalibrationTarget(target_us_cm);
    startEcCalibration();
}

bool PlantOSController::changeGrowDay(int delta) {
    if (!calendar_manager_ || delta == 0) return false;
    bool ok = delta > 0 ? calendar_manager_->advance_day() : calendar_manager_->go_back_day();
    if (ok) {
        ESP_LOGI(TAG, "Grow day %s: now day %u", delta > 0 ? "+1" : "-1",
                 (unsigned)calendar_manager_->get_current_day());
    } else {
        ESP_LOGE(TAG, "Grow day %s failed", delta > 0 ? "+1" : "-1");
    }
    return ok;
}

void PlantOSController::onWifiConnected(const std::string& ip) {
    snprintf(wifi_ip_, sizeof(wifi_ip_), "%s", ip.c_str());
}

// ============================================================================
// Text sensors
// ============================================================================

std::string PlantOSController::uptimeText() const {
    uint32_t sec = esphome::millis() / 1000;
    char buf[12];
    snprintf(buf, sizeof(buf), "%02u:%02u:%02u", (unsigned)(sec / 3600), (unsigned)((sec % 3600) / 60),
             (unsigned)(sec % 60));
    return buf;
}

std::string PlantOSController::resetReasonText() const {
#ifndef ESP_PLATFORM
    return "Host";
#else
    switch (esp_reset_reason()) {
        case ESP_RST_POWERON:   return "Power on";
        case ESP_RST_EXT:       return "External pin";
        case ESP_RST_SW:        return "Software reset";
        case ESP_RST_PANIC:     return "Panic (exception)";
        case ESP_RST_INT_WDT:   return "Interrupt watchdog";
        case ESP_RST_TASK_WDT:  return "Task watchdog";
        case ESP_RST_WDT:       return "Other watchdog (RTC/MWDT)";
        case ESP_RST_DEEPSLEEP: return "Deep sleep wake";
        case ESP_RST_BROWNOUT:  return "Brownout";
        case ESP_RST_SDIO:      return "SDIO";
        default:                return "Unknown (" + std::to_string((int) esp_reset_reason()) + ")";
    }
#endif
}

std::string PlantOSController::tdsText() const {
    if (!hal_ || !hal_->hasECValue()) return "N/A";
    char buf[32];
    snprintf(buf, sizeof(buf), "%.0f ppm", hal_->readEC() * 0.5f);
    return buf;
}

std::string PlantOSController::tankVolumeText() const {
    if (!hal_) return "";
    char buf[80];
    snprintf(buf, sizeof(buf), "Delta: %.1fL (LOW→HIGH) | Total: %.1fL (EMPTY→HIGH)", hal_->getTankVolumeDelta(),
             hal_->getTotalTankVolume());
    return buf;
}

std::string PlantOSController::currentTimeText() const {
    if (!time_source_) return "Not initialized";
    auto time = time_source_->now();
    if (!time.is_valid()) return "Not initialized";
    char buf[64];
    snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d", time.year, time.month, time.day_of_month, time.hour,
             time.minute, time.second);
    return buf;
}

std::string PlantOSController::growDayText() const {
    if (!calendar_manager_) return "";
    char buf[32];
    return preset_model::formatGrowDay(buf, sizeof(buf), calendar_manager_->get_current_day(),
                                       calendar_manager_->get_defined_days());
}

std::string PlantOSController::alertStateText() const { return alerts().stateShort(); }

void PlantOSController::clearAlerts() {
    size_t n = alerts().clearAll();
    // A PSM event belongs to a running operation (crash recovery); only a leftover one is cleared.
    bool resting = false;
    switch (current_state_) {
        case ControllerState::IDLE:
        case ControllerState::NIGHT:
        case ControllerState::SHUTDOWN:
        case ControllerState::PAUSE:
        case ControllerState::ERROR:
            resting = true;
            break;
        default:
            break;
    }
    if (resting) {
        clearPsmEvent();
    } else if (psm_ && psm_->hasEvent()) {
        ESP_LOGI(TAG, "Clear Alerts: PSM event kept (operation running: %s)", stateName(current_state_));
    }
    if (n == 0) ESP_LOGI(TAG, "Clear Alerts: no active alerts");
}

}  // namespace plantos_controller
