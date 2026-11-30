// AlertService: the controller's alert book and its events (raise / resolve / notify), the level and
// title table, the "Alert State" text, the log contract lines the server parses, and the MQTT backend.
// Real code under test: components/alert_service/alert_service.*  (+ controller health checks)
// Replaces the CentralStatusLogger alert-book pins of 2026-11-15: since 2026-11-30 an alert raised
// again after its resolve is active again and reported again (was: stayed resolved, SUSPECT).
#include <string>
#include <vector>
#include "minitest.h"
#include "fixture.h"
#include "esphome/components/alert_service/alert_service.h"

using namespace alert_service;

namespace {

struct Recorder : AlertBackend {
  std::vector<AlertEvent> events;
  std::vector<std::vector<ActiveAlert>> snapshots;
  void onEvent(const AlertEvent &e, const AlertContext *) override { events.push_back(e); }
  void onActiveChanged(const std::vector<ActiveAlert> &a) override { snapshots.push_back(a); }
  int count(AlertEventKind k, const std::string &type = "") const {
    int n = 0;
    for (auto &e : events) n += e.kind == k && (type.empty() || e.type == type);
    return n;
  }
};

struct Svc {
  AlertService s;
  Recorder rec;
  Svc() {
    host::set_millis(1000);
    s.addBackend(&rec);
  }
};

struct Logs {
  std::vector<std::string> lines;
  Logs() { host::log_sink = &lines; }
  ~Logs() { host::log_sink = nullptr; }
  bool has(const std::string &t, char level = 0) const {
    for (auto &l : lines)
      if (l.find(t) != std::string::npos && (!level || l[1] == level)) return true;
    return false;
  }
};

struct FakeMqtt {
  bool connected = true;
  std::vector<std::string> topics, payloads;
  std::vector<bool> retains;
  MqttAlertBackend::Publisher fn() {
    return [this](const std::string &t, const std::string &p, bool r) {
      if (!connected) return false;
      topics.push_back(t);
      payloads.push_back(p);
      retains.push_back(r);
      return true;
    };
  }
  std::vector<std::string> on(const std::string &topic) const {
    std::vector<std::string> out;
    for (size_t i = 0; i < topics.size(); i++)
      if (topics[i] == topic) out.push_back(payloads[i]);
    return out;
  }
};

bool contains(const std::string &s, const std::string &part) { return s.find(part) != std::string::npos; }

}  // namespace

// ---------------------------------------------------------------------------
// Alert book
// ---------------------------------------------------------------------------

TEST(alerts, empty_is_clear) {
  AlertService s;
  CHECK(s.active().empty());
  CHECK_EQ(s.stateShort(), std::string("Clear"));
}

TEST(alerts, raise_once_then_refresh_without_event) {
  Svc v;
  v.s.raise("EC_HIGH", "first");
  host::set_millis(5000);
  v.s.raise("EC_HIGH", "second");
  v.s.raise("EC_HIGH", "second");
  REQUIRE(v.s.active().size() == 1);
  CHECK_EQ(v.s.active()[0].reason, std::string("second"));
  CHECK_EQ(v.s.active()[0].since_ms, (uint32_t)1000);  // age kept
  CHECK_EQ(v.rec.count(AlertEventKind::RAISED), 1);
  CHECK_EQ((int)v.rec.snapshots.size(), 2);  // raise + text change, not the identical repeat
  CHECK_EQ(v.s.stateShort(), std::string("EC High"));
}

TEST(alerts, resolve_sends_event_with_duration) {
  Svc v;
  v.s.raise("TEMP_HIGH", "29 C");
  host::set_millis(61000);
  v.s.resolve("TEMP_HIGH");
  v.s.resolve("TEMP_HIGH");  // not active: no-op
  v.s.resolve("NOT_THERE");
  CHECK(v.s.active().empty());
  REQUIRE(v.rec.count(AlertEventKind::RESOLVED) == 1);
  CHECK_EQ(v.rec.events.back().active_s, (uint32_t)60);
  CHECK_EQ(v.s.stateShort(), std::string("Clear"));
}

TEST(alerts, raise_with_empty_reason_resolves) {
  Svc v;
  v.s.raise("TEMP_HIGH", "29 C");
  v.s.raise("TEMP_HIGH", "");
  CHECK(v.s.active().empty());
  CHECK_EQ(v.rec.count(AlertEventKind::RESOLVED), 1);
}

TEST(alerts, raised_again_after_resolve_is_reported_again) {
  Svc v;
  v.s.raise("EC_HIGH", "first");
  v.s.resolve("EC_HIGH");
  host::advance_millis(AlertService::REPEAT_QUIET_MS + 1000);
  v.s.raise("EC_HIGH", "again");
  CHECK(v.s.isActive("EC_HIGH"));
  CHECK_EQ(v.rec.count(AlertEventKind::RAISED, "EC_HIGH"), 2);
}

TEST(alerts, flapping_within_10_min_is_silent_but_visible) {
  Svc v;
  v.s.raise("PH_PLAUSIBILITY", "jump");
  host::advance_millis(60000);
  v.s.resolve("PH_PLAUSIBILITY");
  host::advance_millis(60000);
  v.s.raise("PH_PLAUSIBILITY", "jump again");  // 1 min after the resolve
  CHECK(v.s.isActive("PH_PLAUSIBILITY"));     // web UI and snapshot still show it
  host::advance_millis(60000);
  v.s.resolve("PH_PLAUSIBILITY");
  CHECK_EQ(v.rec.count(AlertEventKind::RAISED), 1);
  CHECK_EQ(v.rec.count(AlertEventKind::RESOLVED), 1);
}

TEST(alerts, context_is_logged_once_and_action_kept) {
  Svc v;
  Logs log;
  v.s.raiseWithContext("PUMP_REJECTION_ACID", "rejected", "root", "check pump", "ctx", "plan", 3);
  v.s.raiseWithContext("PUMP_REJECTION_ACID", "rejected 2", "root", "check pump 2", "ctx", "plan", 3);
  REQUIRE(v.s.active().size() == 1);
  CHECK_EQ(v.s.active()[0].reason, std::string("rejected 2"));
  CHECK_EQ(v.s.active()[0].action, std::string("check pump 2"));
  CHECK(log.has("ALERT: PUMP_REJECTION_ACID - rejected", 'W'));
  CHECK(log.has("  Root Cause: root"));
  CHECK(log.has("  Next Steps: check pump"));
  int alert_lines = 0;
  for (auto &l : log.lines) alert_lines += contains(l, "ALERT: ");
  CHECK_EQ(alert_lines, 1);
}

TEST(alerts, log_contract_lines) {
  // Parsed by kelso plantos-alerts (fallback when no MQTT events): keep the texts
  AlertService s;
  Logs log;
  host::set_millis(1000);
  s.raise("TEMP_CRITICAL", "Water temp CRITICAL: 33.0 C");
  host::set_millis(11000);
  s.resolve("TEMP_CRITICAL");
  s.notify(AlertLevel::INFO, "System rebooted", "boot complete");
  CHECK(log.has("ALERT: TEMP_CRITICAL - Water temp CRITICAL: 33.0 C", 'E'));
  CHECK(log.has("[RESOLVED] TEMP_CRITICAL (was active for 10 s)", 'I'));
  CHECK(log.has("[NOTICE] System rebooted - boot complete", 'I'));
}

TEST(alerts, levels_and_titles) {
  struct Case {
    const char *type, *title;
    AlertLevel level;
  } cases[] = {
      {"PH_CRITICAL", "pH Critical", AlertLevel::CRITICAL},
      {"PH_TOO_LOW", "pH Too Low", AlertLevel::CRITICAL},
      {"PH_SENSOR_CRITICAL", "pH Sensor Fail", AlertLevel::CRITICAL},
      {"PH_SENSOR_HARDWARE_FAILURE", "pH Hardware Fail", AlertLevel::CRITICAL},
      {"NO_PH_READINGS", "No pH Readings", AlertLevel::CRITICAL},
      {"PH_RANGE", "pH Out of Range", AlertLevel::WARNING},
      {"CALIBRATION_FAILED_MID", "Calibration Fail", AlertLevel::WARNING},
      {"PUMP_REJECTION_ACID", "Pump Reject: Acid", AlertLevel::WARNING},
      {"PUMP_REJECTION_WATER_VALVE", "Pump Reject: Water", AlertLevel::WARNING},
      {"PUMP_REJECTION_WASTEWATER", "Pump Reject: Waste", AlertLevel::WARNING},
      {"PUMP_REJECTION_NUTRIENT_A", "Pump Rejected", AlertLevel::WARNING},
      {"SAFETY_GATE_REJECT_AcidPump", "Safety Reject", AlertLevel::WARNING},
      {"HARDWARE_WATER_SENSOR_HIGH", "Water Sensor: High", AlertLevel::CRITICAL},
      {"HARDWARE_WATER_SENSOR_EMPTY", "Water Sensor: Empty", AlertLevel::CRITICAL},
      {"HARDWARE_WATER_SENSORS_MISSING", "Water Sensors Missing", AlertLevel::CRITICAL},
      {"WATER_LEVEL_LOGIC_ERROR", "Water Level Sensors Disagree", AlertLevel::WARNING},
      {"HARDWARE_HAL_MISSING", "HAL Missing", AlertLevel::CRITICAL},
      {"SHELLY_OFFLINE", "Shelly Offline", AlertLevel::WARNING},
      {"TEMP_CRITICAL", "Temp Critical", AlertLevel::CRITICAL},
      {"TEMP_HIGH", "Temp High", AlertLevel::WARNING},
      {"TEMP_LOW", "Temp Low", AlertLevel::WARNING},
      {"EC_HIGH", "EC High", AlertLevel::WARNING},
      {"EC_LOW", "EC Low", AlertLevel::WARNING},
      {"EC_CALIB_ERROR", "EC Calibration Error", AlertLevel::WARNING},
      {"PH_PLAUSIBILITY", "pH Implausible", AlertLevel::WARNING},
      {"EC_PLAUSIBILITY", "EC Implausible", AlertLevel::WARNING},
      {"PH_CALIBRATION_DUE", "pH Calibration Due", AlertLevel::INFO},
      {"EC_CALIBRATION_DUE", "EC Calibration Due", AlertLevel::INFO},
      {"SOMETHING_NEW", "SOMETHING NEW", AlertLevel::WARNING},  // unknown: '_' -> ' ', warning
  };
  for (auto &c : cases) {
    CHECK_EQ(AlertService::titleFor(c.type), std::string(c.title));
    CHECK_EQ((int)AlertService::levelFor(c.type), (int)c.level);
  }
}

TEST(alerts, state_text_shows_most_severe_first) {
  AlertService s;
  s.raise("EC_CALIBRATION_DUE", "139 days");
  s.raise("TEMP_HIGH", "29 C");
  s.raise("PH_CRITICAL", "pH 4.8");
  CHECK_EQ(s.stateShort(), std::string("pH Critical (+2 more)"));
  s.resolve("PH_CRITICAL");
  CHECK_EQ(s.stateShort(), std::string("Temp High (+1 more)"));
}

TEST(alerts, notice_rate_limited_per_title) {
  Svc v;
  v.s.notify(AlertLevel::INFO, "System rebooted", "a");
  host::advance_millis(60000);
  v.s.notify(AlertLevel::INFO, "System rebooted", "b");
  v.s.notify(AlertLevel::WARNING, "Operation interrupted", "c");
  host::advance_millis(AlertService::NOTICE_RATE_LIMIT_MS);
  v.s.notify(AlertLevel::INFO, "System rebooted", "d");
  CHECK_EQ(v.rec.count(AlertEventKind::NOTICE), 3);
  CHECK(v.s.active().empty());  // notices are not alerts
}

// ---------------------------------------------------------------------------
// MQTT backend
// ---------------------------------------------------------------------------

TEST(alerts_mqtt, event_payload_and_snapshot) {
  AlertService s;
  FakeMqtt m;
  s.mqtt().setTopic("plantos/alerts");
  s.mqtt().setPublisher(m.fn());
  s.mqtt().setContextProvider([] { return std::string(",\"state\":\"IDLE\",\"preset\":\"Haupt\",\"day\":70"); });
  s.addBackend(&s.mqtt());
  host::set_millis(1000);
  s.raiseWithContext("TEMP_CRITICAL", "Water \"33\" C\nhot", "", "Cool the tank", "", "");
  s.loop();
  auto ev = m.on("plantos/alerts");
  REQUIRE(ev.size() == 1);
  CHECK(contains(ev[0], "{\"event\":\"raised\",\"type\":\"TEMP_CRITICAL\",\"level\":\"critical\","
                        "\"title\":\"Temp Critical\",\"msg\":\"Water \\\"33\\\" C\\nhot\",\"action\":\"Cool the tank\","
                        "\"state\":\"IDLE\",\"preset\":\"Haupt\",\"day\":70,\"ts\":"));
  auto snap = m.on("plantos/alerts/active");
  REQUIRE(snap.size() == 1);
  CHECK(contains(snap[0], "{\"alerts\":[{\"type\":\"TEMP_CRITICAL\",\"level\":\"critical\",\"title\":\"Temp Critical\""));
  CHECK(m.retains.back());  // snapshot retained, events not
  CHECK(!m.retains.front());

  host::set_millis(31000);
  s.resolve("TEMP_CRITICAL");
  s.loop();
  ev = m.on("plantos/alerts");
  REQUIRE(ev.size() == 2);
  CHECK(contains(ev[1], "\"event\":\"resolved\",\"type\":\"TEMP_CRITICAL\""));
  CHECK(contains(ev[1], "\"active_s\":30"));
  CHECK(contains(m.on("plantos/alerts/active").back(), "{\"alerts\":[],\"ts\":"));
}

TEST(alerts_mqtt, queue_while_offline_then_flush_in_order) {
  AlertService s;
  FakeMqtt m;
  s.set_mqtt_topic("plantos/alerts");  // host: no ESPHome client, publisher set below
  s.mqtt().setPublisher(m.fn());
  m.connected = false;
  for (int i = 0; i < 10; i++) s.notify(AlertLevel::INFO, "n" + std::to_string(i), "x");
  s.loop();
  CHECK(m.payloads.empty());
  CHECK_EQ((int)s.mqtt().queued(), (int)MqttAlertBackend::QUEUE_MAX);
  CHECK_EQ((int)s.mqtt().dropped(), 2);  // oldest dropped
  m.connected = true;
  s.loop();
  auto ev = m.on("plantos/alerts");
  REQUIRE(ev.size() == MqttAlertBackend::QUEUE_MAX);
  CHECK(contains(ev.front(), "\"title\":\"n2\""));
  CHECK(contains(ev.back(), "\"title\":\"n9\""));
  CHECK_EQ(m.on("plantos/alerts/active").size(), (size_t)1);  // first snapshot after connect
}

TEST(alerts_mqtt, snapshot_repeats_every_10_min) {
  AlertService s;
  FakeMqtt m;
  s.set_mqtt_topic("plantos/alerts");
  s.mqtt().setPublisher(m.fn());
  host::set_millis(1000);
  s.loop();
  s.loop();
  CHECK_EQ(m.on("plantos/alerts/active").size(), (size_t)1);
  host::advance_millis(MqttAlertBackend::SNAPSHOT_INTERVAL_MS);
  s.loop();
  CHECK_EQ(m.on("plantos/alerts/active").size(), (size_t)2);
}

// ---------------------------------------------------------------------------
// Controller: health-check alerts are no longer silent
// ---------------------------------------------------------------------------

TEST(alerts_controller, temperature_alert_raises_and_resolves_events) {
  ControllerFixture f;
  AlertService svc;
  Recorder rec;
  svc.addBackend(&rec);
  f.ctrl.setAlertService(&svc);
  f.hal.has_temperature = true;
  f.hal.temperature = 33.0f;
  f.ctrl.checkTemperatureAlerts();
  f.ctrl.checkTemperatureAlerts();
  CHECK_EQ(rec.count(AlertEventKind::RAISED, "TEMP_CRITICAL"), 1);
  CHECK_EQ(f.ctrl.alertStateText(), std::string("Temp Critical"));
  f.hal.temperature = 22.0f;
  f.ctrl.checkTemperatureAlerts();
  CHECK_EQ(rec.count(AlertEventKind::RESOLVED, "TEMP_CRITICAL"), 1);
  CHECK_EQ(f.ctrl.alertStateText(), std::string("Clear"));
}

TEST(alerts_controller, without_injected_service_uses_own_book) {
  ControllerFixture f;
  f.hal.has_temperature = true;
  f.hal.temperature = 29.0f;
  f.ctrl.checkTemperatureAlerts();
  CHECK(f.ctrl.alerts().isActive("TEMP_HIGH"));
}

// ---------------------------------------------------------------------------
// Operator "Clear" (web UI button "Clear Alerts"): resolves the book; conditions still present
// come back on the next check (silently, within the 10 min repeat window)
// ---------------------------------------------------------------------------

TEST(alerts, clear_all_resolves_every_active_alert) {
  Svc v;
  v.s.raise("TEMP_HIGH", "29 C");
  v.s.raise("PH_CALIBRATION_FAILED", "slope");
  CHECK_EQ(v.s.clearAll(), (size_t)2);
  CHECK(v.s.active().empty());
  CHECK_EQ(v.s.stateShort(), std::string("Clear"));
  CHECK_EQ(v.rec.count(AlertEventKind::RESOLVED), 2);
  CHECK_EQ(v.s.clearAll(), (size_t)0);
}

TEST(alerts_controller, clear_alerts_button_clears_book_and_stale_psm_event) {
  ControllerFixture f;
  f.hal.has_temperature = true;
  f.hal.temperature = 33.0f;
  f.ctrl.checkTemperatureAlerts();
  f.psm.logEvent("WATER_FILL", 0);
  f.force_state(plantos_controller::ControllerState::IDLE);
  f.ctrl.clearAlerts();
  CHECK_EQ(f.ctrl.alertStateText(), std::string("Clear"));
  CHECK(!f.psm.hasEvent() || std::string(f.psm.getLastEvent().eventID).empty());
  f.ctrl.checkTemperatureAlerts();  // still too hot: back on the next check
  CHECK(f.ctrl.alerts().isActive("TEMP_CRITICAL"));
}

TEST(alerts_controller, clear_alerts_keeps_psm_event_of_running_operation) {
  ControllerFixture f;
  f.psm.logEvent("WATER_FILL", 0);
  f.force_state(plantos_controller::ControllerState::WATER_FILLING);
  f.ctrl.clearAlerts();
  CHECK(f.psm.hasEvent());
  CHECK_EQ(std::string(f.psm.getLastEvent().eventID), std::string("WATER_FILL"));
}
