#include "alert_service.h"
#include "esphome/core/hal.h"
#include "esphome/core/log.h"
#include <algorithm>
#include <cstdio>
#include <cstring>
#include <ctime>

#if __has_include("esphome/core/defines.h")
#include "esphome/core/defines.h"
#endif
#ifdef USE_MQTT
#include "esphome/components/mqtt/mqtt_client.h"
#endif

namespace alert_service {

static const char *const TAG = "alert";

const char *level_name(AlertLevel level) {
    switch (level) {
        case AlertLevel::CRITICAL: return "critical";
        case AlertLevel::WARNING:  return "warning";
        default:                   return "info";
    }
}

// ============================================================================
// Type table: short title (web UI "Alert State", Telegram) and level
// ============================================================================

namespace {

struct TypeInfo {
    const char *type;
    const char *title;
    AlertLevel level;
    bool prefix;
};

constexpr AlertLevel C = AlertLevel::CRITICAL, W = AlertLevel::WARNING, I = AlertLevel::INFO;

// First match wins (prefix entries after the exact ones they would shadow).
const TypeInfo TYPES[] = {
    {"PH_CRITICAL", "pH Critical", C, false},
    {"PH_TOO_LOW", "pH Too Low", C, false},
    {"PH_SENSOR_CRITICAL", "pH Sensor Fail", C, false},
    {"PH_SENSOR_HARDWARE_FAILURE", "pH Hardware Fail", C, false},
    {"NO_PH_READINGS", "No pH Readings", C, false},
    {"PH_RANGE", "pH Out of Range", W, false},
    {"PH_MAX_ATTEMPTS", "pH Max Attempts", W, false},
    {"PH_OVERDOSE", "pH Overdose", C, false},
    {"ACID_LEAK", "Acid Leak?", W, false},
    {"PH_K_OUT_OF_RANGE", "pH K Out of Range", W, false},
    {"PH_PLAUSIBILITY", "pH Implausible", W, false},
    {"EC_PLAUSIBILITY", "EC Implausible", W, false},
    {"EC_HIGH", "EC High", W, false},
    {"EC_LOW", "EC Low", W, false},
    {"EC_CALIB_ERROR", "EC Calibration Error", W, false},
    {"PH_CALIBRATION_DUE", "pH Calibration Due", I, false},
    {"EC_CALIBRATION_DUE", "EC Calibration Due", I, false},
    {"CALIBRATION_FAILED", "Calibration Fail", W, true},
    {"PUMP_REJECTION_ACID", "Pump Reject: Acid", W, false},
    {"PUMP_REJECTION_WATER_VALVE", "Pump Reject: Water", W, false},
    {"PUMP_REJECTION_WASTEWATER", "Pump Reject: Waste", W, false},
    {"PUMP_REJECTION_", "Pump Rejected", W, true},
    {"PUMP_FAILURE", "Pump Failure", C, false},
    {"SAFETY_GATE_REJECT", "Safety Reject", W, true},
    {"DURATION_ADAPTED", "Duration Adapted", I, true},
    {"HARDWARE_WATER_SENSOR_HIGH", "Water Sensor: High", C, false},
    {"HARDWARE_WATER_SENSOR_LOW", "Water Sensor: Low", C, false},
    {"HARDWARE_WATER_SENSOR_EMPTY", "Water Sensor: Empty", C, false},
    {"WATER_LEVEL_IMPLAUSIBLE", "Water Level Implausible", C, false},
    {"WATER_LEVEL_SENSOR_MISSING_VISUAL", "Camera: Sensor Missing", C, false},
    {"CAMERA_PROFILE_MISMATCH", "Camera: Wrong Profile", W, false},
    {"CAMERA_MOVED", "Camera Moved", W, false},
    {"CAMERA_OFFLINE", "Camera Offline", W, false},
    {"CAMERA_PROTOCOL", "Camera Firmware Mismatch", W, false},
    {"GROW_LIGHT_MISMATCH", "Grow Light Dark", W, false},
    {"WATER_LEVEL_FAULT_LATCHED", "Fills Blocked", C, false},
    {"HARDWARE_WATER_SENSORS_MISSING", "Water Sensors Missing", C, false},
    {"WATER_LOW", "Water Low", W, false},
    {"WATER_LEVEL_LOGIC_ERROR", "Water Level Sensors Disagree", W, false},
    {"HARDWARE_HAL_MISSING", "HAL Missing", C, false},
    {"SHELLY_OFFLINE", "Shelly Offline", W, false},
    {"TEMP_CRITICAL", "Temp Critical", C, false},
    {"TEMPERATURE", "Temp High", W, false},
    {"TEMP_HIGH", "Temp High", W, false},
    {"TEMP_LOW", "Temp Low", W, false},
    {"SPILL", "Spill Detected", C, false},
    {"PSM_TEST_OK", "PSM Test OK", I, false},
    {"PSM_TEST_WARNING", "PSM Warning", W, false},
    {"PSM_RECOVERY", "PSM Recovery", I, false},
    {"PSM_TEST_UNPLUG", "PSM Test Active", I, false},
};

const TypeInfo *find_type(const std::string &type) {
    for (const auto &t : TYPES) {
        if (t.prefix ? type.compare(0, strlen(t.type), t.type) == 0 : type == t.type) return &t;
    }
    return nullptr;
}

void json_str(std::string &out, const std::string &s) {
    out += '"';
    for (unsigned char c : s) {
        switch (c) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (c < 0x20) {
                    char buf[8];
                    snprintf(buf, sizeof(buf), "\\u%04x", c);
                    out += buf;
                } else {
                    out += (char) c;
                }
        }
    }
    out += '"';
}

void json_member(std::string &out, const char *key, const std::string &value) {
    out += ",\"";
    out += key;
    out += "\":";
    json_str(out, value);
}

// Unix time if SNTP has set the clock, else 0
long long unix_now() {
    time_t t = time(nullptr);
    return t > 1600000000 ? (long long) t : 0;
}

}  // namespace

AlertLevel AlertService::levelFor(const std::string &type) {
    const TypeInfo *t = find_type(type);
    return t ? t->level : AlertLevel::WARNING;
}

std::string AlertService::titleFor(const std::string &type) {
    const TypeInfo *t = find_type(type);
    if (t) return t->title;
    std::string s = type;
    std::replace(s.begin(), s.end(), '_', ' ');
    return s;
}

// ============================================================================
// LogAlertBackend
// ============================================================================

void LogAlertBackend::onEvent(const AlertEvent &e, const AlertContext *ctx) {
    switch (e.kind) {
        case AlertEventKind::RAISED:
            // "ALERT: <TYPE> - <reason>" is parsed by the server (contract, see header)
            if (e.level == AlertLevel::CRITICAL) {
                ESP_LOGE(TAG, "ALERT: %s - %s", e.type.c_str(), e.msg.c_str());
            } else if (e.level == AlertLevel::WARNING) {
                ESP_LOGW(TAG, "ALERT: %s - %s", e.type.c_str(), e.msg.c_str());
            } else {
                ESP_LOGI(TAG, "ALERT: %s - %s", e.type.c_str(), e.msg.c_str());
            }
            if (ctx) {
                if (!ctx->root_cause.empty()) ESP_LOGI(TAG, "  Root Cause: %s", ctx->root_cause.c_str());
                if (!ctx->user_action.empty()) ESP_LOGI(TAG, "  Next Steps: %s", ctx->user_action.c_str());
                if (!ctx->operation_context.empty()) ESP_LOGI(TAG, "  Context: %s", ctx->operation_context.c_str());
                if (!ctx->recovery_plan.empty()) ESP_LOGI(TAG, "  Recovery: %s", ctx->recovery_plan.c_str());
            }
            break;
        case AlertEventKind::RESOLVED:
            ESP_LOGI(TAG, "[RESOLVED] %s (was active for %u s)", e.type.c_str(), (unsigned) e.active_s);
            break;
        case AlertEventKind::NOTICE:
            if (e.level == AlertLevel::CRITICAL) {
                ESP_LOGE(TAG, "[NOTICE] %s - %s", e.title.c_str(), e.msg.c_str());
            } else if (e.level == AlertLevel::WARNING) {
                ESP_LOGW(TAG, "[NOTICE] %s - %s", e.title.c_str(), e.msg.c_str());
            } else {
                ESP_LOGI(TAG, "[NOTICE] %s - %s", e.title.c_str(), e.msg.c_str());
            }
            break;
    }
}

// ============================================================================
// MqttAlertBackend
// ============================================================================

void MqttAlertBackend::onEvent(const AlertEvent &e, const AlertContext *) {
    if (topic_.empty()) return;
    static const char *const KINDS[] = {"raised", "resolved", "notice"};
    std::string p = "{\"event\":\"";
    p += KINDS[(int) e.kind];
    p += '"';
    if (!e.type.empty()) json_member(p, "type", e.type);
    json_member(p, "level", level_name(e.level));
    json_member(p, "title", e.title);
    json_member(p, "msg", e.msg);
    if (!e.action.empty()) json_member(p, "action", e.action);
    if (e.kind == AlertEventKind::RESOLVED) p += ",\"active_s\":" + std::to_string(e.active_s);
    if (context_) p += context_();
    p += ",\"ts\":" + std::to_string(unix_now()) + "}";
    if (queue_.size() >= QUEUE_MAX) {
        queue_.erase(queue_.begin());
        dropped_++;
    }
    queue_.push_back(std::move(p));
}

void MqttAlertBackend::onActiveChanged(const std::vector<ActiveAlert> &active) {
    std::string p = "{\"alerts\":[";
    bool first = true;
    uint32_t now = esphome::millis();
    for (const auto &a : active) {
        if (!first) p += ',';
        first = false;
        p += "{\"type\":";
        json_str(p, a.type);
        json_member(p, "level", level_name(a.level));
        json_member(p, "title", AlertService::titleFor(a.type));
        json_member(p, "msg", a.reason);
        p += ",\"active_s\":" + std::to_string((now - a.since_ms) / 1000) + "}";
    }
    p += "]";
    snapshot_ = p;  // ts is added when it is sent
    snapshot_dirty_ = true;
}

void MqttAlertBackend::poll(uint32_t now_ms) {
    if (topic_.empty() || !publish_) return;
    while (!queue_.empty()) {
        if (!publish_(topic_, queue_.front(), false)) return;  // not connected: keep, retry next loop
        queue_.erase(queue_.begin());
    }
    if (snapshot_.empty()) snapshot_ = "{\"alerts\":[]";
    if (snapshot_dirty_ || !snapshot_sent_once_ || now_ms - last_snapshot_ms_ >= SNAPSHOT_INTERVAL_MS) {
        std::string p = snapshot_ + ",\"ts\":" + std::to_string(unix_now()) + "}";
        if (publish_(topic_ + "/active", p, true)) {
            snapshot_dirty_ = false;
            snapshot_sent_once_ = true;
            last_snapshot_ms_ = now_ms;
        }
    }
}

// ============================================================================
// AlertService
// ============================================================================

AlertService::AlertService() { backends_.push_back(&log_backend_); }

void AlertService::setup() {
    ESP_LOGI(TAG, "AlertService ready (%u backends%s%s)", (unsigned) backends_.size(),
             mqtt_.topic().empty() ? "" : ", MQTT ", mqtt_.topic().c_str());
}

void AlertService::loop() {
    uint32_t now = esphome::millis();
    for (auto *b : backends_) b->poll(now);
}

void AlertService::addBackend(AlertBackend *backend) {
    if (backend) backends_.push_back(backend);
}

void AlertService::set_mqtt_topic(const std::string &topic) {
    mqtt_.setTopic(topic);
#ifdef USE_MQTT
    mqtt_.setPublisher([](const std::string &t, const std::string &payload, bool retain) {
        auto *client = esphome::mqtt::global_mqtt_client;
        return client != nullptr && client->is_connected() && client->publish(t, payload, 1, retain);
    });
#endif
    addBackend(&mqtt_);
}

void AlertService::dispatch(const AlertEvent &event, const AlertContext *ctx) {
    for (auto *b : backends_) b->onEvent(event, ctx);
}

void AlertService::activeChanged() {
    for (auto *b : backends_) b->onActiveChanged(active_);
}

uint32_t AlertService::lookup(const std::vector<History> &h, const std::string &key, bool *found) {
    for (const auto &e : h) {
        if (e.key == key) {
            *found = true;
            return e.last_ms;
        }
    }
    *found = false;
    return 0;
}

void AlertService::remember(std::vector<History> &h, const std::string &key, uint32_t now) {
    for (auto &e : h) {
        if (e.key == key) {
            e.last_ms = now;
            return;
        }
    }
    h.push_back({key, now});
}

void AlertService::raise(const std::string &type, const std::string &reason, const AlertContext &ctx) {
    if (reason.empty()) {
        resolve(type);
        return;
    }
    for (auto &a : active_) {
        if (a.type == type) {  // still active: refresh text only, no event
            if (a.reason != reason || (!ctx.user_action.empty() && a.action != ctx.user_action)) {
                a.reason = reason;
                if (!ctx.user_action.empty()) a.action = ctx.user_action;
                activeChanged();
            }
            return;
        }
    }
    uint32_t now = esphome::millis();
    AlertLevel level = levelFor(type);
    active_.push_back({type, reason, ctx.user_action, level, now});
    activeChanged();

    bool found;
    uint32_t last_resolved = lookup(resolved_at_, type, &found);
    if (found && now - last_resolved < REPEAT_QUIET_MS) {
        // Flapping: back within 10 min of its resolve. Stays visible in the snapshot and the
        // web UI, but no new event until it has been resolved and stayed away for 10 min.
        quiet_.push_back(type);
        ESP_LOGD(TAG, "%s raised again within 10 min - no event", type.c_str());
        return;
    }
    dispatch({AlertEventKind::RAISED, type, level, titleFor(type), reason, ctx.user_action, 0}, &ctx);
}

void AlertService::resolve(const std::string &type) {
    for (auto it = active_.begin(); it != active_.end(); ++it) {
        if (it->type != type) continue;
        uint32_t now = esphome::millis();
        AlertEvent e{AlertEventKind::RESOLVED, type, it->level, titleFor(type), it->reason, "",
                     (now - it->since_ms) / 1000};
        active_.erase(it);
        activeChanged();
        remember(resolved_at_, type, now);
        auto q = std::find(quiet_.begin(), quiet_.end(), type);
        if (q != quiet_.end()) {
            quiet_.erase(q);  // its raise was not reported, so neither is the resolve
            return;
        }
        dispatch(e, nullptr);
        return;
    }
}

size_t AlertService::clearAll() {
    size_t n = active_.size();
    if (n == 0) return 0;
    ESP_LOGI(TAG, "Operator cleared %u alert(s)", (unsigned) n);
    std::vector<std::string> types;
    for (const auto &a : active_) types.push_back(a.type);
    for (const auto &t : types) resolve(t);
    return n;
}

void AlertService::notify(AlertLevel level, const std::string &title, const std::string &msg) {
    uint32_t now = esphome::millis();
    bool found;
    uint32_t last = lookup(notices_, title, &found);
    if (found && now - last < NOTICE_RATE_LIMIT_MS) {
        ESP_LOGD(TAG, "Notice '%s' suppressed (30 min rate limit)", title.c_str());
        return;
    }
    remember(notices_, title, now);
    dispatch({AlertEventKind::NOTICE, "", level, title, msg, "", 0}, nullptr);
}

bool AlertService::isActive(const std::string &type) const {
    for (const auto &a : active_) {
        if (a.type == type) return true;
    }
    return false;
}

std::string AlertService::stateShort() const {
    if (active_.empty()) return "Clear";
    // The most severe first, so the one-line web UI text shows what matters
    const ActiveAlert *top = &active_.front();
    for (const auto &a : active_) {
        if ((int) a.level > (int) top->level) top = &a;
    }
    std::string text = titleFor(top->type);
    if (active_.size() > 1) {
        char buf[16];
        snprintf(buf, sizeof(buf), " (+%u more)", (unsigned) (active_.size() - 1));
        text += buf;
    }
    return text;
}

void AlertService::logActive(const char *tag) const {
    if (active_.empty()) {
        ESP_LOGI(tag, "Alerts: none");
        return;
    }
    ESP_LOGW(tag, "Alerts (%u):", (unsigned) active_.size());
    uint32_t now = esphome::millis();
    unsigned n = 0;
    for (const auto &a : active_) {
        ESP_LOGW(tag, "  [%u] %s %s: %s (%u s)%s%s", ++n, level_name(a.level), a.type.c_str(), a.reason.c_str(),
                 (unsigned) ((now - a.since_ms) / 1000), a.action.empty() ? "" : " - ", a.action.c_str());
    }
}

}  // namespace alert_service
