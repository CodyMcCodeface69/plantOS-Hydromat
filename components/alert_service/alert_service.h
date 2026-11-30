#pragma once

// AlertService: the one place that knows the controller's alerts.
//
//   raise(type, reason[, context])  condition present. First call = RAISED event; later calls
//                                   only refresh the text (no event).
//   resolve(type)                   condition gone. RESOLVED event if it was active.
//   notify(level, title, msg)       one-shot notice (reboot, state restored, ...), 30 min per title.
//
// Events go to every backend: LogAlertBackend (always) and MqttAlertBackend (YAML `mqtt_topic:`),
// which publishes JSON to <topic> and a retained snapshot of the active alerts to <topic>/active.
// Levels and short titles come from one table (alert_service.cpp), not from the call sites.
// Contract with the server (kelso plantos-alerts): log texts "ALERT: <TYPE> - <reason>" and
// "[RESOLVED] <TYPE>", payloads in docs/TELEGRAM_ALERTS_PLAN.md. Semantics pinned by tests/test_alerts.cpp.

#include "esphome/core/component.h"
#include <cstdint>
#include <functional>
#include <string>
#include <vector>

namespace alert_service {

enum class AlertLevel { INFO, WARNING, CRITICAL };
enum class AlertEventKind { RAISED, RESOLVED, NOTICE };

const char *level_name(AlertLevel level);  // "info" | "warning" | "critical"

// Extra text for raise(); written to the log once when the alert is raised.
struct AlertContext {
    std::string root_cause;
    std::string user_action;
    std::string operation_context;
    std::string recovery_plan;
};

struct ActiveAlert {
    std::string type;    // e.g. "PH_CRITICAL", "SAFETY_GATE_REJECT_AcidPump"
    std::string reason;  // latest text
    std::string action;  // next step for the operator (may be empty)
    AlertLevel level;
    uint32_t since_ms;   // millis() when raised
};

struct AlertEvent {
    AlertEventKind kind;
    std::string type;    // empty for NOTICE
    AlertLevel level;
    std::string title;   // short title ("pH Critical") or the notice title
    std::string msg;     // reason / notice text
    std::string action;
    uint32_t active_s;   // RESOLVED: how long it was active
};

class AlertBackend {
public:
    virtual ~AlertBackend() = default;
    virtual void onEvent(const AlertEvent &event, const AlertContext *ctx) = 0;
    virtual void onActiveChanged(const std::vector<ActiveAlert> &) {}
    virtual void poll(uint32_t) {}
};

class LogAlertBackend : public AlertBackend {
public:
    void onEvent(const AlertEvent &event, const AlertContext *ctx) override;
};

// JSON events to MQTT. Publishing goes through an injected function (ESPHome's MQTT client on the
// device, a fake in the host tests). Events wait in a ring buffer while MQTT is down.
class MqttAlertBackend : public AlertBackend {
public:
    using Publisher = std::function<bool(const std::string &topic, const std::string &payload, bool retain)>;
    using ContextProvider = std::function<std::string()>;  // extra JSON members: ,"state":"IDLE",...

    static constexpr size_t QUEUE_MAX = 8;
    static constexpr uint32_t SNAPSHOT_INTERVAL_MS = 600000;  // retained snapshot every 10 min

    void setTopic(const std::string &topic) { topic_ = topic; }
    const std::string &topic() const { return topic_; }
    void setPublisher(Publisher p) { publish_ = std::move(p); }
    void setContextProvider(ContextProvider p) { context_ = std::move(p); }

    void onEvent(const AlertEvent &event, const AlertContext *ctx) override;
    void onActiveChanged(const std::vector<ActiveAlert> &active) override;
    void poll(uint32_t now_ms) override;

    size_t queued() const { return queue_.size(); }
    uint32_t dropped() const { return dropped_; }

private:
    std::string topic_;
    Publisher publish_;
    ContextProvider context_;
    std::vector<std::string> queue_;
    std::string snapshot_;
    bool snapshot_dirty_{true};
    uint32_t last_snapshot_ms_{0};
    bool snapshot_sent_once_{false};
    uint32_t dropped_{0};
};

class AlertService : public esphome::Component {
public:
    static constexpr uint32_t NOTICE_RATE_LIMIT_MS = 1800000;  // same notice title at most every 30 min
    static constexpr uint32_t REPEAT_QUIET_MS = 600000;        // re-raise within 10 min of a resolve: silent

    AlertService();

    void setup() override;
    void loop() override;
    float get_setup_priority() const override { return esphome::setup_priority::LATE; }

    void addBackend(AlertBackend *backend);
    // YAML `mqtt_topic:` - registers the MQTT backend (publisher wired to ESPHome's client on the device)
    void set_mqtt_topic(const std::string &topic);
    MqttAlertBackend &mqtt() { return mqtt_; }

    void raise(const std::string &type, const std::string &reason, const AlertContext &ctx = AlertContext());
    // Same as raise() with the context fields spelled out (the controller's former updateAlertWithContext)
    void raiseWithContext(const std::string &type, const std::string &reason, const std::string &root_cause,
                          const std::string &user_action, const std::string &operation_context,
                          const std::string &recovery_plan, uint8_t /*max_retries*/ = 0) {
        raise(type, reason, AlertContext{root_cause, user_action, operation_context, recovery_plan});
    }
    void resolve(const std::string &type);
    // Operator "Clear Alerts": resolve every active alert (normal RESOLVED events). Conditions still
    // present are raised again by their next check. Returns how many were active.
    size_t clearAll();
    void notify(AlertLevel level, const std::string &title, const std::string &msg);

    bool isActive(const std::string &type) const;
    const std::vector<ActiveAlert> &active() const { return active_; }
    // "Alert State" web UI text: "Clear", "pH Critical", "Temp High (+1 more)"
    std::string stateShort() const;
    // Status report lines ("Alerts: none" or one line per active alert)
    void logActive(const char *tag) const;

    static AlertLevel levelFor(const std::string &type);
    static std::string titleFor(const std::string &type);

private:
    struct History {
        std::string key;
        uint32_t last_ms;
    };

    LogAlertBackend log_backend_;
    MqttAlertBackend mqtt_;
    std::vector<AlertBackend *> backends_;
    std::vector<ActiveAlert> active_;
    std::vector<std::string> quiet_;     // raised inside REPEAT_QUIET_MS: no events until resolved
    std::vector<History> resolved_at_;   // type -> millis() of the last resolve
    std::vector<History> notices_;       // notice title -> millis() of the last send

    void dispatch(const AlertEvent &event, const AlertContext *ctx);
    void activeChanged();
    static uint32_t lookup(const std::vector<History> &h, const std::string &key, bool *found);
    static void remember(std::vector<History> &h, const std::string &key, uint32_t now);
};

}  // namespace alert_service
