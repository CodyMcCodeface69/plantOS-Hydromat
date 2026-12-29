// Camera check, controller side: asks the camera node through the HAL and turns the answers into alerts.
// Part of PlantOSController (declared in controller.h). Decisions: camera_check.* (pure, host-tested).
// FSMINFO.md "Camera Check" is authoritative for the behavior.
#include "controller.h"
#include "esphome/components/alert_service/alert_service.h"
#include "esphome/components/plantos_hal/hal.h"
#include "esphome/components/time/real_time_clock.h"
#include <cctype>
#include <cmath>

namespace plantos_controller {

static const char *const CAMERA_ALERTS[] = {"CAMERA_OFFLINE", "CAMERA_PROTOCOL", "CAMERA_PROFILE_MISMATCH",
                                            "CAMERA_MOVED", "GROW_LIGHT_MISMATCH"};

std::string PlantOSController::cameraProfileForPreset() const {
    std::string name = activePresetName();
    for (char &c : name) c = static_cast<char>(tolower(static_cast<unsigned char>(c)));
    return name;
}

void PlantOSController::setCameraCheckEnabled(bool enabled) {
    if (!hal_ || enabled == camera_check_enabled_) return;
    camera_check_enabled_ = enabled;
    camera_check_time_.clear();
    camera_watch_.restart(esphome::millis());
    if (enabled) {
        ESP_LOGI(TAG, "Camera check ON");
    } else {
        ESP_LOGI(TAG, "Camera check OFF");
        // A latched water level fault stays: only the operator clears it
        for (const char *type : CAMERA_ALERTS) alerts().resolve(type);
    }
}

void PlantOSController::requestCameraCheckNow() {
    if (!camera_check_enabled_) {
        refuse("Camera check", "switch \"Camera Check\" is off");
        return;
    }
    camera_watch_.restart(esphome::millis());
}

void PlantOSController::updateCameraWatch() {
    if (!hal_ || !camera_check_enabled_) return;
    // Only at rest: a running operation has its own guards and must not be disturbed
    if (current_state_ != ControllerState::IDLE && current_state_ != ControllerState::NIGHT) return;
    const uint32_t now = esphome::millis();

    plantos_hal::CameraReply reply;
    if (hal_->takeCameraReply(&reply)) {
        CameraAnswer a = parseCameraAnswer(reply.status, reply.body);
        // Asked before a preset change or before a long operation: worthless now
        const bool stale = now - camera_requested_ms_ > CAMERA_REPLY_MAX_AGE_MS || reply.expect != cameraProfileForPreset();
        if (a.kind == CameraAnswer::Kind::VALID && a.expect != reply.expect) a.kind = CameraAnswer::Kind::BAD;
        if (!stale) applyCameraAnswer(a, now);
    }

    CameraWatch::Lamp lamp = CameraWatch::Lamp::UNKNOWN;
    if (hasFunction(preset_model::FN_GROW_LIGHT) && hal_->isShellyEnabled() && hal_->isShellyReachable()) {
        lamp = hal_->getShellySwitchState(3) ? CameraWatch::Lamp::ON : CameraWatch::Lamp::OFF;
    }
    if (camera_watch_.due(now, lamp) && hal_->requestCameraCheck(cameraProfileForPreset())) {
        camera_watch_.requested(now);
        camera_requested_ms_ = now;
    }
}

void PlantOSController::applyCameraAnswer(const CameraAnswer &a, uint32_t now) {
    const CameraWatch::Decision d = camera_watch_.onAnswer(a, hasFunction(preset_model::FN_WATER_FILL), now);
    if (time_source_) {
        auto t = time_source_->now();
        char buf[8];
        snprintf(buf, sizeof(buf), "%02d:%02d", t.hour, t.minute);
        camera_check_time_ = t.is_valid() ? buf : "";
    }
    ESP_LOGI(TAG, "Camera: %s", cameraText().c_str());

    auto apply = [this](CameraWatch::Act act, const char *type, const std::string &reason) {
        if (act == CameraWatch::Act::RAISE) alerts().raise(type, reason);
        if (act == CameraWatch::Act::RESOLVE) alerts().resolve(type);
    };
    apply(d.offline, "CAMERA_OFFLINE", "Camera node gives no usable answer, the level sensors are not watched");
    apply(d.protocol, "CAMERA_PROTOCOL", "Camera and controller firmware do not match, flash both from the same commit");
    apply(d.profile, "CAMERA_PROFILE_MISMATCH", "Camera watches " + a.profile + ", controller runs " + a.expect);
    apply(d.moved, "CAMERA_MOVED", "The picture does not fit the calibration, activate the profile again on the camera page");
    apply(d.light, "GROW_LIGHT_MISMATCH", "Shelly says the grow light is on, the camera sees it dark");

    if (!d.missing.empty() && !water_level_fault_latched_) {
        latchWaterLevelFault("WATER_LEVEL_SENSOR_MISSING_VISUAL", "Camera: sensor not in place: " + d.missing,
                             "Sensor fell off or slipped", "Look at the sensor and put it back at its mark");
    }
}

std::string PlantOSController::cameraText() const {
    if (!camera_check_enabled_) return "Off";
    if (!camera_watch_.has_answer()) return "Waiting for the first check";
    const CameraAnswer &a = camera_watch_.last();
    const std::string when = camera_check_time_.empty() ? "" : " (" + camera_check_time_ + ")";
    switch (a.kind) {
        case CameraAnswer::Kind::NONE: return "No answer" + when;
        case CameraAnswer::Kind::BAD: return "Unreadable answer" + when;
        case CameraAnswer::Kind::PROTO: return "Other firmware version" + when;
        case CameraAnswer::Kind::VALID: break;
    }
    if (a.error == "profile_mismatch") return "WRONG PROFILE: camera " + a.profile + ", controller " + a.expect + when;
    if (a.error == "not_confirmed") return a.profile + ": NOT CALIBRATED" + when;
    if (a.error == "scene_mismatch") return a.profile + ": camera was moved" + when;
    if (a.error == "profile_switching") return "Calibration page is open" + when;
    if (a.error == "img_bad") return a.profile + ": picture not usable" + when;
    if (!a.error.empty()) return a.profile + ": " + a.error + when;

    std::string gone, unwatched;
    if (hasFunction(preset_model::FN_WATER_FILL)) {
        const std::pair<const char *, Tri> sensors[] = {{" HIGH", a.high}, {" LOW", a.low}, {" EMPTY", a.empty}};
        for (const auto &s : sensors) {
            if (s.second == Tri::NO) gone += s.first;
            if (s.second == Tri::UNKNOWN) unwatched += s.first;
        }
    }
    std::string out = a.profile + ": ";
    if (!gone.empty()) out += "SENSOR MISSING:" + gone;
    else if (!unwatched.empty()) out += "not watched:" + unwatched;
    else out += "ok";
    if (a.light != Tri::UNKNOWN) out += a.light == Tri::YES ? ", light on" : ", light off";
    char scene[24];
    snprintf(scene, sizeof(scene), ", scene %d %%", static_cast<int>(lroundf(a.scene * 100.0f)));
    return out + scene + when;
}

}  // namespace plantos_controller
