// Health checks: hardware and Shelly status, temperature alerts, sensor plausibility, calibration reminders, operation retry bookkeeping.
// Part of PlantOSController (declared in controller.h). FSMINFO.md is authoritative for FSM behavior.
#include "controller.h"
#include "esphome/components/plantos_hal/hal.h"
#include "esphome/components/actuator_safety_gate/ActuatorSafetyGate.h"
#include "esphome/components/persistent_state_manager/persistent_state_manager.h"
#include "esphome/components/calendar_manager/CalendarManager.h"
#include "esphome/components/time/real_time_clock.h"
#include "esphome/components/alert_service/alert_service.h"
#include <algorithm>
#include <cmath>

namespace plantos_controller {

// ============================================================================
// Hardware detection and monitoring
// ============================================================================

void PlantOSController::checkShellyHealth() {
    if (!hal_) {
        return;
    }

    uint32_t now = hal_->getSystemTime();

    // Only update status logger every 30 seconds
    if (now - last_shelly_check_time_ < SHELLY_CHECK_INTERVAL) {
        return;
    }
    last_shelly_check_time_ = now;

    // Shelly switched off on purpose: no offline alert
    if (!hal_->isShellyEnabled()) {
        alerts().resolve("SHELLY_OFFLINE");
        return;
    }

    // Cached by the HAL's Shelly worker task
    bool reachable = hal_->isShellyReachable();
    ESP_LOGD(TAG, "Shelly %s (uptime %us)", reachable ? "online" : "offline", (unsigned) hal_->getShellyUptime());

    // Update alert status based on reachability
    if (!reachable) {
        alerts().raise("SHELLY_OFFLINE",
            "Shelly Plus 4PM not responding to HTTP ping");
    } else {
        alerts().resolve("SHELLY_OFFLINE");
    }
}

// ============================================================================
// Sensor health checks
// ============================================================================

void PlantOSController::checkTemperatureAlerts() {
    if (!hal_ || !hal_->hasTemperature()) return;

    float temp = hal_->readTemperature();

    if (temp > 32.0f) {
        char msg[64];
        snprintf(msg, sizeof(msg), "Water temp CRITICAL: %.1f\xC2\xB0""C (limit: >32\xC2\xB0""C)", temp);
        alerts().raise("TEMP_CRITICAL", msg);
        alerts().resolve("TEMP_HIGH");
        alerts().resolve("TEMP_LOW");
        ESP_LOGE(TAG, "[TEMP_ALERT] %s", msg);
        temp_alert_active_ = true;
    } else if (temp > 28.0f) {
        char msg[64];
        snprintf(msg, sizeof(msg), "Water temp high: %.1f\xC2\xB0""C (warn: >28\xC2\xB0""C)", temp);
        alerts().raise("TEMP_HIGH", msg);
        alerts().resolve("TEMP_CRITICAL");
        alerts().resolve("TEMP_LOW");
        ESP_LOGW(TAG, "[TEMP_ALERT] %s", msg);
        temp_alert_active_ = true;
    } else if (temp < 15.0f) {
        char msg[64];
        snprintf(msg, sizeof(msg), "Water temp low: %.1f\xC2\xB0""C (warn: <15\xC2\xB0""C)", temp);
        alerts().raise("TEMP_LOW", msg);
        alerts().resolve("TEMP_CRITICAL");
        alerts().resolve("TEMP_HIGH");
        ESP_LOGW(TAG, "[TEMP_ALERT] %s", msg);
        temp_alert_active_ = true;
    } else {
        alerts().resolve("TEMP_CRITICAL");
        alerts().resolve("TEMP_HIGH");
        alerts().resolve("TEMP_LOW");
        if (temp_alert_active_) {
            ESP_LOGI(TAG, "[TEMP_ALERT] Temperature back in normal range: %.1f\xC2\xB0""C", temp);
        }
        temp_alert_active_ = false;
    }
}

void PlantOSController::checkSensorPlausibility() {
    if (!hal_) return;

    uint32_t now = hal_->getSystemTime();

    // pH plausibility checks
    if (hal_->hasPhValue()) {
        float ph = hal_->readPH();

        // Range check: valid pH 3.0–10.0
        if (ph < 3.0f || ph > 10.0f) {
            char msg[80];
            snprintf(msg, sizeof(msg), "pH %.2f outside valid range [3.0-10.0] - sensor error?", ph);
            alerts().raise("PH_PLAUSIBILITY", msg);
            ESP_LOGE(TAG, "[PLAUSIBILITY] %s", msg);
        } else {
            // Rate-of-change check: > 1.0 pH/min = likely sensor error
            if (last_ph_plausibility_time_ > 0 && hal_->hasTime()) {
                int64_t current_ts = hal_->getCurrentTimestamp();
                int64_t dt_s = current_ts - last_ph_plausibility_time_;
                // Only check if interval is sane (5s–120s)
                if (dt_s >= 5 && dt_s <= 120) {
                    float rate = std::abs(ph - last_ph_plausibility_value_) / (dt_s / 60.0f);
                    if (rate > 1.0f) {
                        char msg[100];
                        snprintf(msg, sizeof(msg),
                                 "pH change %.2f pH/min exceeds 1.0/min limit (%.2f→%.2f in %llds)",
                                 rate, last_ph_plausibility_value_, ph, (long long)dt_s);
                        alerts().raise("PH_PLAUSIBILITY", msg);
                        ESP_LOGW(TAG, "[PLAUSIBILITY] %s", msg);
                    } else {
                        alerts().resolve("PH_PLAUSIBILITY");
                    }
                }
            } else {
                alerts().resolve("PH_PLAUSIBILITY");
            }

            checkPhAlertsFromLiveValue(ph);

            // Update tracking values
            last_ph_plausibility_value_ = ph;
            last_ph_plausibility_time_ = hal_->hasTime() ? hal_->getCurrentTimestamp()
                                                         : (int64_t)(now / 1000);
        }
    }

    // EC plausibility checks
    if (hal_->hasECValue()) {
        float ec = hal_->readEC();  // µS/cm

        // Range check: 0–5000 µS/cm
        if (ec < 0.0f || ec > 5000.0f) {
            char msg[80];
            snprintf(msg, sizeof(msg), "EC %.1f uS/cm outside valid range [0-5000] - sensor error?", ec);
            alerts().raise("EC_PLAUSIBILITY", msg);
            ESP_LOGE(TAG, "[PLAUSIBILITY] %s", msg);
        } else {
            // Jump check: > 1000 µS/cm between consecutive 1-min checks = suspicious
            if (last_ec_plausibility_value_ >= 0.0f) {
                float jump = std::abs(ec - last_ec_plausibility_value_);
                if (jump > 1000.0f) {
                    char msg[100];
                    snprintf(msg, sizeof(msg),
                             "EC jump %.1f uS/cm between checks (%.1f→%.1f) exceeds 1000 uS/cm limit",
                             jump, last_ec_plausibility_value_, ec);
                    alerts().raise("EC_PLAUSIBILITY", msg);
                    ESP_LOGW(TAG, "[PLAUSIBILITY] %s", msg);
                } else {
                    alerts().resolve("EC_PLAUSIBILITY");
                }
            }
            last_ec_plausibility_value_ = ec;
        }
    }
}

void PlantOSController::checkPhAlertsFromLiveValue(float ph) {
    // PH_CRITICAL / PH_TOO_LOW are raised by a correction cycle and used to wait for the next cycle's
    // measurement to clear. After a manual fix (water fill, base) the live pH resolves them: 10 checks
    // in a row (1 per minute, IDLE only) inside the range.
    if (ph >= 5.0f && ph <= 7.5f) {
        if (ph_live_ok_checks_ < PH_LIVE_RESOLVE_CHECKS) ph_live_ok_checks_++;
    } else {
        ph_live_ok_checks_ = 0;
    }
    float target_min, target_max;
    phTargetRange(target_min, target_max);
    if (ph >= target_min) {
        if (ph_live_above_min_checks_ < PH_LIVE_RESOLVE_CHECKS) ph_live_above_min_checks_++;
    } else {
        ph_live_above_min_checks_ = 0;
    }

    if (ph_live_ok_checks_ >= PH_LIVE_RESOLVE_CHECKS && alerts().isActive("PH_CRITICAL")) {
        ESP_LOGI(TAG, "Live pH %.2f in 5.0-7.5 for %u min - PH_CRITICAL resolved", ph,
                 (unsigned)PH_LIVE_RESOLVE_CHECKS);
        clearPsmEventIf(psm_event::PH_CRITICAL);
        alerts().resolve("PH_CRITICAL");
    }
    if (ph_live_above_min_checks_ >= PH_LIVE_RESOLVE_CHECKS &&
        (alerts().isActive("PH_TOO_LOW") || alerts().isActive("PH_OVERDOSE"))) {
        ESP_LOGI(TAG, "Live pH %.2f >= %.2f for %u min - PH_TOO_LOW / PH_OVERDOSE resolved", ph, target_min,
                 (unsigned)PH_LIVE_RESOLVE_CHECKS);
        alerts().resolve("PH_TOO_LOW");
        alerts().resolve("PH_OVERDOSE");
    }
}

void PlantOSController::checkWaterLevelPlausibility() {
    if (!hal_ || !hal_->hasWaterLevelSensors()) return;

    bool high = hal_->readWaterLevelHigh();
    bool empty = hal_->readWaterLevelEmpty();

    // EMPTY is the lowest sensor (~bottom of tank) — always ON when there's any water.
    // HIGH=ON + EMPTY=ON is normal (full tank). The impossible state is HIGH=ON + EMPTY=OFF.
    if (high && !empty) {
        alerts().raise("WATER_LEVEL_LOGIC_ERROR",
            "Water level sensors contradictory: HIGH active but EMPTY inactive (sensor fault?)");
        ESP_LOGE(TAG, "[PLAUSIBILITY] Water level logic error: HIGH=ON but EMPTY=OFF — possible sensor fault");
    } else {
        alerts().resolve("WATER_LEVEL_LOGIC_ERROR");
    }
}

// The [CALIB_REMINDER] log line at most once per local calendar day. The day is kept in NVS (one write per
// day), so reboots and OTA updates do not repeat it.
void PlantOSController::logCalibReminderOncePerDay(const char *key, int32_t &logged_day, const char *msg) {
    int32_t today = getLocalDateOrdinal();
    if (today <= 0) return;
    if (logged_day < 0) {
        logged_day = psm_ ? psm_->loadInt32(key, 0) : 0;
    }
    if (logged_day == today) return;
    logged_day = today;
    if (psm_) psm_->saveInt32(key, today);
    ESP_LOGW(TAG, "[CALIB_REMINDER] %s", msg);
}

void PlantOSController::checkCalibrationReminders() {
    if (!hal_ || !hal_->hasTime()) return;

    int64_t current_ts = hal_->getCurrentTimestamp();
    if (current_ts <= 0) return;

    // pH calibration reminder (every 14 days)
    if (last_ph_calibration_ts_ > 0) {
        int64_t elapsed_s = current_ts - last_ph_calibration_ts_;
        if (elapsed_s >= PH_CALIB_INTERVAL_S) {
            int64_t days = elapsed_s / 86400;
            char msg[80];
            snprintf(msg, sizeof(msg), "pH calibration overdue: %lld days since last calibration", (long long)days);
            alerts().raise("PH_CALIBRATION_DUE", msg);
            logCalibReminderOncePerDay(NVS_KEY_PH_CALIB_LOGGED_DAY, ph_calib_reminder_logged_day_, msg);
        } else {
            alerts().resolve("PH_CALIBRATION_DUE");
        }
    }

    // EC calibration reminder (every 30 days)
    if (last_ec_calibration_ts_ > 0) {
        int64_t elapsed_s = current_ts - last_ec_calibration_ts_;
        if (elapsed_s >= EC_CALIB_INTERVAL_S) {
            int64_t days = elapsed_s / 86400;
            char msg[80];
            snprintf(msg, sizeof(msg), "EC calibration overdue: %lld days since last calibration", (long long)days);
            alerts().raise("EC_CALIBRATION_DUE", msg);
            logCalibReminderOncePerDay(NVS_KEY_EC_CALIB_LOGGED_DAY, ec_calib_reminder_logged_day_, msg);
        } else {
            alerts().resolve("EC_CALIBRATION_DUE");
        }
    }
}

} // namespace plantos_controller
