#pragma once

#include "esphome/core/component.h"
#include "esphome/core/log.h"
#include "esphome/core/hal.h"  // esphome::millis()
#include "led_behavior.h"
#include "CentralStatusLogger.h"  // I2C scan result for the status report
#include "esphome/components/alert_service/alert_service.h"
#include "camera_check.h"
#include "grow_profile.h"
#include "acid_leak.h"
#include "ph_settle.h"
#include "esphome/components/persistent_state_manager/psm_events.h"
#include <memory>
#include <string>
#include <vector>

// Forward declarations
namespace plantos_hal {
class HAL;
}

namespace esphome {
namespace actuator_safety_gate {
class ActuatorSafetyGate;
}
namespace persistent_state_manager {
class PersistentStateManager;
}
}

// Forward declaration - full definition in .cpp file to avoid circular dependencies
namespace esphome {
namespace calendar_manager {
class CalendarManager;
}
namespace number {
class Number;
}
namespace time {
class RealTimeClock;
}
}


namespace plantos_controller {

namespace psm_event = esphome::persistent_state_manager::psm_event;

/**
 * ControllerState - Unified FSM states for PlantOS Controller
 *
 * This replaces the old controller's states with a unified architecture.
 * LED behaviors are mapped to these states in LedBehaviorSystem.
 */
enum class ControllerState {
    INIT,              // Boot sequence (Red→Yellow→Green)
    IDLE,              // Ready state (Breathing Green)
    NIGHT,             // Night mode - no pH correction, feeding, or filling (Dim Green Breathing)
    SHUTDOWN,          // System shutdown - all actuators OFF, calendar disabled (Solid Yellow)
    PAUSE,             // System paused - actuators maintain state, calendar disabled (Solid Orange)
    ERROR,             // Error condition (Fast Red Flash)
    PH_PROCESSING,     // Processing pH reading to decide if correction needed (Yellow Pulse)
    PH_MEASURING,      // pH stabilization phase (Yellow Pulse)
    PH_CALCULATING,    // Determining pH adjustment (Yellow Fast Blink)
    PH_INJECTING,      // Acid dosing in progress (Cyan Pulse)
    PH_MIXING,         // Air pump mixing after injection (Blue Pulse)
    PH_CALIBRATING,    // pH sensor calibration (Yellow Fast Blink)
    FEEDING,           // Nutrient dosing (Orange Pulse)
    WATER_FILLING,     // Fresh water addition (Blue Solid)
    WATER_EMPTYING,    // Wastewater removal (Purple Pulse)
    FEED_FILLING,      // Fill tank before feeding (part of Feed operation) (Blue Solid)
    EC_PROCESSING,     // Check EC reading, decide if feeding needed (Yellow Pulse)
    EC_CALCULATING,    // Calculate nutrient doses from EC delta (Yellow Fast Blink)
    EC_FEEDING,        // Sequential nutrient pump A → B → C (Orange Pulse)
    EC_MIXING,         // Air pump mixing after EC nutrient dosing (Blue Pulse)
    EC_MEASURING,      // Re-measure EC, update K-factor (Yellow Pulse)
    EC_CALIBRATING     // EC single-point calibration (Yellow Fast Blink)
};

/**
 * PlantOSController - Unified Controller (Layer 1)
 *
 * Unified architecture replaces old Controller component:
 * - Uses HAL for all hardware access (sensors, LED)
 * - Delegates actuator control to SafetyGate → HAL
 * - LED patterns via LedBehaviorSystem
 * - Dependency injection for all subsystems
 *
 * Layer 1 (Controller) → Layer 2 (SafetyGate) → Layer 3 (HAL) → Hardware
 */
class PlantOSController : public esphome::Component {
public:
    PlantOSController();

    // ========================================================================
    // ESPHome Component Lifecycle
    // ========================================================================

    void setup() override;
    void loop() override;

    // ========================================================================
    // Dependency Injection (called from Python __init__.py)
    // ========================================================================

    /**
     * Set Hardware Abstraction Layer
     * REQUIRED - Controller needs HAL for sensors and LED
     */
    void setHAL(plantos_hal::HAL* hal) { hal_ = hal; }

    /**
     * Set Actuator Safety Gate
     * REQUIRED - Controller delegates all actuator control to SafetyGate
     */
    void setSafetyGate(esphome::actuator_safety_gate::ActuatorSafetyGate* gate) {
        safety_gate_ = gate;
    }

    /**
     * Set Persistent State Manager
     * OPTIONAL - Used for crash recovery and event persistence
     */
    void setPersistenceManager(esphome::persistent_state_manager::PersistentStateManager* psm) {
        psm_ = psm;
    }

    /**
     * Set Calendar Manager
     * OPTIONAL - Used for grow schedule and nutrient dosing
     */
    void setCalendarManager(esphome::calendar_manager::CalendarManager* calendar) {
        calendar_manager_ = calendar;
    }

    /**
     * Set Time Source (RealTimeClock)
     * OPTIONAL - Local date and time for night mode, schedules and the grow day sync
     */
    void setTimeSource(esphome::time::RealTimeClock* time_source) {
        time_source_ = time_source;
    }

    /**
     * Set Alert Service
     * OPTIONAL - Used for dispatching alerts to configured backends (log, Telegram, etc.)
     */
    void setAlertService(alert_service::AlertService* service) {
        alert_service_ = service;
    }

    /**
     * The alert book: the injected AlertService, or an internal one (log backend only) when none
     * is configured (host tests). All raise / resolve / notify calls go through here.
     */
    alert_service::AlertService& alerts() { return alert_service_ ? *alert_service_ : own_alerts_; }
    const alert_service::AlertService& alerts() const { return alert_service_ ? *alert_service_ : own_alerts_; }

    /** Web UI "Clear Alerts": resolve all alerts; also drop a stale PSM event when no operation runs */
    void clearAlerts();
    /** "Alert State" web UI text ("Clear", "pH Critical (+1 more)"); operator_api.cpp */
    std::string alertStateText() const;

    /**
     * Water level fault latch (overflow guard, water_ops.cpp). Set when a fill hits a segment
     * timeout or sees an impossible sensor combination. While set, fill, fresh fill and reservoir
     * change are refused (manual and automatic). Kept in NVS; only resetWaterLevelFault() clears it.
     */
    bool isWaterLevelFaultLatched() const { return water_level_fault_latched_; }
    /** "Water Level Fault" web UI text: "OK" or "LATCHED: <reason>" */
    std::string waterLevelFaultText() const;
    /** Web UI "Water Level Fault Reset", after a visual check of the sensors */
    void resetWaterLevelFault();

    /**
     * Camera check (camera_watch.cpp, FSMINFO.md "Camera Check"): the camera node looks whether the water level
     * sensors are in place. It can raise alerts and latch the water level fault, never start or release a fill.
     */
    void setCameraCheckEnabled(bool enabled);
    void requestCameraCheckNow();
    /** "Camera" web UI text */
    std::string cameraText() const;

    /// YAML default of one preset (`presets:` block), applied before setup() reads NVS
    void setPresetDefaults(uint8_t index, float delta_l, float total_l, uint8_t mask) {
        profile_.set_defaults(index, delta_l, total_l, mask);
    }

    /// YAML `ph_k_factor`: start value when NVS has no (valid) K; set before setup()
    void set_ph_k_default(float k) { ph_K_default_ = k; ph_K_ = k; }
    /// Web UI slider "pH K-Factor": clamps to [PH_K_MIN, PH_K_MAX], logs and saves to NVS (operator_api.cpp)
    void set_ph_k_factor(float k);
    float get_ph_k_factor() const { return ph_K_; }
    void set_ph_k_update_callback(std::function<void(float)> cb) {
        ph_k_update_callback_ = std::move(cb);
    }

    /**
     * Set Night Mode Configuration
     * @param enabled Enable/disable night mode
     * @param start_hour Start hour (0-23)
     * @param end_hour End hour (0-23)
     */
    void setNightModeConfig(bool enabled, uint8_t start_hour, uint8_t end_hour) {
        night_mode_enabled_ = enabled;
        night_mode_start_hour_ = start_hour;
        night_mode_end_hour_ = end_hour;
        ESP_LOGI(TAG, "Night mode %s (%u:00-%u:00)", enabled ? "ON" : "OFF", (unsigned)start_hour, (unsigned)end_hour);
    }

    /**
     * Check if currently in night mode hours
     * @return true if current time is within night mode hours
     */
    bool isNightModeHours() const;

    /**
     * Enable/disable grow light schedule control
     * When disabled, the controller will not automatically control the grow light
     * based on the calendar schedule. Use Shelly scripts for direct control instead.
     * @param enabled true to enable schedule control, false to disable (default: false)
     */
    void setGrowLightScheduleEnabled(bool enabled) {
        grow_light_schedule_enabled_ = enabled;
        ESP_LOGI(TAG, "Grow light schedule %s", enabled ? "ON" : "OFF");
    }

    // ========================================================================
    // Public API for External Control (ESPHome services, buttons, etc.)
    // ========================================================================

    /**
     * Start pH correction sequence
     * Transitions to PH_MEASURING state
     */
    void startPhCorrection();

    /**
     * Start 3-point pH calibration sequence
     * Transitions to PH_CALIBRATING state
     * Calibration points: 7.00 (mid), 4.00 (low), 10.01 (high); the operator confirms each buffer
     */
    void startPhCalibration();
    /// Web UI "pH Calibration: Next": the probe is in the buffer the "pH Calibration" text asks for
    void confirmPhCalibrationStep();
    /// Web UI "pH Calibration: Cancel": stop the calibration, back to IDLE
    void cancelPhCalibration();
    /// Web UI text "pH Calibration": what to do now, progress, or the last result (operator_api.cpp)
    std::string phCalibrationText() const;

    /**
     * Start feeding sequence
     * Transitions to FEEDING state
     */
    void startFeeding();

    /**
     * Dose nutrients for the mother plant into a separate container.
     * Single-pass A→B→C at fixed rates (1.44/0.96/0.48 mL/L), no EC loop, no mixing wait.
     * @param liters Volume of water in the target container (1–15 L)
     */
    void startMotherNutrients(float liters);

    /**
     * Start water fill operation
     * Transitions to WATER_FILLING state
     */
    void startFillTank();

    /**
     * Start water empty operation
     * Transitions to WATER_EMPTYING state
     */
    void startEmptyTank();

    /**
     * Start feed operation: Fill tank + add nutrients + pH correction
     * Sequence: FEED_FILLING → FEEDING → PH_PROCESSING
     */
    void startFeed();

    /**
     * Start complete reservoir change sequence
     * Sequence: Empty → Fill → Nutrients → pH correction
     * Uses wastewater pump (Shelly Socket 2) for automated tank drainage
     */
    void startReservoirChange();

    /**
     * Start EC check sequence
     * Transitions to EC_PROCESSING state which decides whether feeding is needed
     */
    void startEcCheck();

    /**
     * Start EC single-point calibration sequence
     * Transitions to EC_CALIBRATING state
     * Uses standard 1413 uS/cm calibration solution
     */
    void startEcCalibration();

    /**
     * Set the target EC value for calibration (uS/cm)
     * Default: 1413.0 (standard calibration solution)
     */
    void setEcCalibrationTarget(float target_us_cm) { ec_calib_target_ = target_us_cm; }

    /**
     * Reset EC calibration factor to 1.0 (factory default)
     * Calls HAL to reset and persist the factor
     */
    void resetEcCalibration();

    // ========================================================================
    // Operator API: what the web UI entities in plantOS.yaml call (operator_api.cpp).
    // Every YAML lambda is a single call into one of these or the start*/set* methods.
    // ========================================================================

    /// Publish every EMA K-factor update to this number (the "pH K-Factor" slider)
    void set_ph_k_number(esphome::number::Number* number);

    /// Manual actuator switch: one command through the safety gate (no duration limit request)
    bool commandActuator(const char* actuator_id, bool on);

    /// Timed actuator test through the safety gate: ON now, OFF after run_ms (from loop()).
    /// gate_max_s is the duration sent with the ON command (checked against the gate's max).
    /// actuator_id must point to a string with static storage (a literal or ID constant).
    void startActuatorTest(const char* actuator_id, uint32_t run_ms, uint32_t gate_max_s);
    /// Acid pump pulse calibration (operator_api.cpp): 10 pulses of 0.3 s (which 0) or 1 s (which 1)
    /// into a measuring cylinder, the operator enters both volumes, Apply -> flow + dead time (NVS).
    void startAcidPulseTest(int which);
    void setAcidPulseVolume(int which, float ml);
    void applyAcidPulseCalibration();
    std::string acidPumpCalibrationText() const;
    /// 10 s pump run at the configured PWM, to measure the flow rate (mL / 10 = mL/s)
    void startPumpTest(const char* pump_id);
    /// Run a pump for the time pumpflow() computes for `ml`, to check the calibration
    void startPumpDoseTest(const char* pump_id, float ml);
    /// 3 s water valve test
    void startValveTest();

    /// "Air Pump Cycling" switch: periods from the ON/OFF period numbers (seconds)
    void setAirPumpCycling(bool enabled, float on_period_s, float off_period_s);

    /// Send the current water temperature (or a fixed value) to the EZO pH circuit
    void sendPhTempCompensationFromSensor();
    void sendPhTempCompensation(float temp_c);

    /// Restart SNTP (SNTPComponent::update() is a no-op on ESP-IDF; setup() restarts the daemon)
    void forceTimeSync();

    /// Set the calibration solution value, then start EC calibration
    void startEcCalibration(float target_us_cm);

    /// Calendar day +1 / -1 (manual correction)
    bool changeGrowDay(int delta);

    /// WiFi connected: IP for the status report header
    void onWifiConnected(const std::string& ip);

    /// Text sensor values (formatted exactly like the former YAML lambdas)
    std::string uptimeText() const;
    /// Why the chip last restarted (esp_reset_reason()): the boot log only reaches USB
    std::string resetReasonText() const;
    std::string tdsText() const;
    std::string tankVolumeText() const;
    std::string currentTimeText() const;
    std::string growDayText() const;

    // ---- Presets (presets.cpp). Changes are refused unless the state is IDLE, NIGHT,
    // SHUTDOWN, PAUSE or ERROR; a refusal shows in lastRefusalText(). ----

    /// Switch to preset `index` (preset_model::ANZUCHT / MUTTER / HAUPT); true if active now
    bool requestPreset(uint8_t index);
    /// Same, by name ("Anzucht" / "Mutter" / "Haupt"): the "Preset" select
    bool requestPresetByName(const std::string& name);
    /// Turn one function (preset_model::FN_*) of the active preset on or off
    bool setPresetFunction(uint8_t fn, bool on);
    /// Tank volumes of the active preset (liters)
    bool setPresetVolumeDelta(float liters);
    bool setPresetVolumeTotal(float liters);
    /// "Restart Grow (Day 1)": the active preset's calendar starts again at day 1 today
    bool restartGrow();

    uint8_t activePreset() const { return profile_.active(); }
    std::string activePresetName() const { return profile_.active_name(); }
    bool hasFunction(uint8_t fn) const { return profile_.has(fn); }
    float presetVolumeDelta() const { return profile_.current().delta_l; }
    float presetVolumeTotal() const { return profile_.current().total_l; }
    /// "Haupt · Day 69/120 · Bloom (pH 6.0-6.4, EC 2.20)"
    std::string presetStatusText() const;
    /// Last refused action with its reason ("HH:MM Feed: night mode"), "None" before the first
    std::string lastRefusalText() const;

    /// Settle time factor for pH / EC mixing in presets without the air pump (placeholder, TO_MEASURE.md)
    void setNoAirPumpSettleFactor(float factor) { no_air_settle_factor_ = factor; }

    /**
     * Enable or disable automatic periodic pH correction
     * When enabled, pH correction runs on schedule (every N hours) from IDLE
     * NVS-persistent across power cycles
     * @param enabled true to enable auto pH correction
     */
    void setAutoPhCorrectionEnabled(bool enabled);

    /**
     * Check if automatic pH correction is enabled
     * @return true if auto pH correction is enabled
     */
    bool isAutoPhCorrectionEnabled() const { return auto_ph_correction_enabled_; }

    /**
     * Enable or disable automatic water fill
     * When enabled, fill triggers automatically when EMPTY sensor activates in IDLE state
     * NVS-persistent
     * @param enabled true to enable auto-fill
     */
    void setAutoFillEnabled(bool enabled);

    /**
     * Check if automatic water fill is enabled
     * @return true if auto-fill is enabled
     */
    bool isAutoFillEnabled() const { return auto_fill_enabled_; }

    /**
     * Set EC target multiplier (runtime, not persisted)
     * Scales the CalendarManager EC target: effective_target = schedule.ec_target * multiplier.
     * Doses are not scaled directly; they follow naturally from dosing toward the scaled target.
     * @param multiplier Scaling factor (1.0 = use calendar target as-is, 0.5 = 50%, 2.0 = 200%)
     */
    void setEcTargetMultiplier(float multiplier) {
        ec_target_multiplier_ = std::max(0.1f, std::min(2.0f, multiplier));
        ESP_LOGI(TAG, "EC target multiplier %.2f", ec_target_multiplier_);
    }

    /**
     * Enable or disable automatic feeding
     * When enabled, feeding triggers automatically once per day when water level reaches LOW
     * Conditions: IDLE state, not NIGHT/SHUTDOWN/PAUSE, sensors show LOW level (HIGH=OFF, LOW=OFF, EMPTY=ON)
     * @param enabled true to enable auto-feeding, false to disable
     */
    void setAutoFeedingEnabled(bool enabled);

    /**
     * Check if automatic feeding is enabled
     * @return true if auto-feeding is enabled
     */
    bool isAutoFeedingEnabled() const { return auto_feeding_enabled_; }

    // ========================================================================
    // Auto Reservoir Change API (Weekly)
    // ========================================================================

    /**
     * Enable or disable automatic weekly reservoir change
     * When enabled, reservoir change triggers automatically once per week on configured day
     * @param enabled true to enable auto reservoir change, false to disable
     */
    void setAutoReservoirChangeEnabled(bool enabled);

    /**
     * Check if automatic reservoir change is enabled
     * @return true if auto reservoir change is enabled
     */
    bool isAutoReservoirChangeEnabled() const { return auto_reservoir_change_enabled_; }

    /**
     * Set day of week for automatic reservoir change
     * @param day Day of week (0=Sunday, 1=Monday, ..., 6=Saturday)
     */
    void setAutoReservoirChangeDay(uint8_t day);

    /**
     * Set controller to SHUTDOWN state
     * Turns off all actuators and disables time-based events
     * Persists to NVS - will resume in SHUTDOWN if power cycled
     */
    void setToShutdown();

    /**
     * Set controller to PAUSE state
     * Maintains actuator states but disables time-based events
     * Persists to NVS - will resume in PAUSE if power cycled
     */
    void setToPause();

    /**
     * Set controller to IDLE state
     * Only way to exit SHUTDOWN or PAUSE states
     * Clears PSM state persistence
     */
    void setToIdle();

    /**
     * Activate air pump once (for WiFi on_connect)
     * Sends a single command to turn on the air pump
     * Does not set up periodic health checks - just a one-time activation
     */
    void activateAirPump();

    /**
     * Emergency stop: immediately cut all pumps/valves, then enter SHUTDOWN
     * Use when hardware must stop NOW regardless of current state
     */
    void emergencyStop();

    /**
     * Reset controller to INIT state
     * Used for error recovery
     */
    void resetToInit();

    /**
     * Get current controller state
     * @return Current ControllerState
     */
    ControllerState getCurrentState() const { return current_state_; }

    /**
     * Get current controller state as string
     * @return Current state name (e.g., "IDLE", "PH_MEASURING", "SHUTDOWN")
     */
    std::string getStateAsString() const;

    /// State name for logs ("UNKNOWN" for an out-of-range value)
    static const char *stateName(ControllerState state);

    /**
     * Get status logger instance
     * @return Pointer to the owned CentralStatusLogger
     */
    CentralStatusLogger* getStatusLogger() { return &status_logger_; }

    /**
     * Print one full status report on the next loop, even if periodic reports are off
     */
    void requestStatusReport() { status_report_requested_ = true; }

    /**
     * Periodic status report every 60 s on/off (debug switch "System Status Reports"; off at boot)
     */
    void setPeriodicStatusReport(bool enabled);

private:
    /**
     * Get today's LOCAL calendar date as a days-since-epoch ordinal.
     * Uses the timezone-adjusted broken-down fields of time_source_->now().
     * @return Local date ordinal (>0), or 0 if no valid time source.
     */
    int32_t getLocalDateOrdinal();

    // ========================================================================
    // Dependencies
    // ========================================================================

    plantos_hal::HAL* hal_{nullptr};
    esphome::actuator_safety_gate::ActuatorSafetyGate* safety_gate_{nullptr};
    esphome::persistent_state_manager::PersistentStateManager* psm_{nullptr};
    esphome::calendar_manager::CalendarManager* calendar_manager_{nullptr};
    esphome::time::RealTimeClock* time_source_{nullptr};
    alert_service::AlertService* alert_service_{nullptr};
    alert_service::AlertService own_alerts_;  // used by alerts() when no AlertService is injected

    // Real-world calendar day auto-advance (delta catch-up via SNTP)
    bool did_initial_date_sync_{false};  // Has the first post-NTP date sync run?
    uint32_t last_date_check_ms_{0};     // millis() of last date-sync check

    // Night mode configuration
    bool night_mode_enabled_{true};        // Night mode ON by default (22:00–09:00)
    uint8_t night_mode_start_hour_{22};   // Start hour (0-23), default 22:00
    uint8_t night_mode_end_hour_{9};      // End hour (0-23), default 09:00

    // Grow light schedule control (default: disabled - use Shelly scripts instead)
    bool grow_light_schedule_enabled_{false};

    // I2C scan result for the status report (the alert book moved to AlertService on 2026-11-30)
    CentralStatusLogger status_logger_;

    // Runtime presets (grow_profile.h, presets.cpp)
    GrowProfile profile_;
    /// setup(): read the preset store and apply the active preset (HAL volumes, gate, calendar)
    void setupPresets();
    /// Push the active preset into the HAL (tank volumes), the safety gate (blocked actuators)
    /// and the calendar manager (active calendar)
    void applyPresetToHardware();

    // ========================================================================
    // FSM State Management
    // ========================================================================

    ControllerState current_state_{ControllerState::INIT};
    uint32_t state_start_time_{0};        // millis() when state started
    uint32_t state_counter_{0};           // General-purpose counter for states
    bool state_entry_executed_{false};    // Prevents duplicate execution of state entry code

    // Boot recovery: State to restore after INIT completes (if PSM had persisted state)
    ControllerState boot_restore_state_{ControllerState::IDLE};
    bool boot_restore_pending_{false};
    bool recovery_drain_off_pending_{false};  // repeat the recovery's drain OFF once the Shelly answers

    // Guards one-time boot actions (sensor check, cooldown init, reboot alert)
    bool boot_alert_sent_{false};

    // ========================================================================
    // Periodic pH Monitoring State
    // ========================================================================

    int64_t last_ph_check_timestamp_{0};  // Last timestamp when pH check was triggered (Unix seconds)
    uint32_t last_ph_check_time_{0};      // Fallback: Last time we checked pH (millis()) if no time source

    // ========================================================================
    // Shelly Health Check State
    // ========================================================================

    uint32_t last_shelly_check_time_{0};              // Last time we checked Shelly health (millis())
    static constexpr uint32_t SHELLY_CHECK_INTERVAL = 30000;  // 30 seconds between checks

    // ========================================================================
    // Sensor Change Flags (ISR-safe)
    // ========================================================================
    // These flags are set by sensor callbacks which may run in ISR context.
    // Using volatile to ensure proper memory synchronization.

    volatile bool temperature_changed_{false};  // Set by ISR callback, cleared by loop()
    bool status_report_requested_{false};       // Set by requestStatusReport(), cleared by loop()
    bool status_report_periodic_{false};        // setPeriodicStatusReport()
    uint32_t last_status_report_ms_{0};
    static constexpr uint32_t STATUS_REPORT_INTERVAL_MS = 60000;
    char wifi_ip_[16]{};                        // onWifiConnected(), report header only
    float last_temperature_{0.0f};              // Last temperature value received

    // ========================================================================
    // Feed Operation State (Fill + Nutrients + pH)
    // ========================================================================

    bool auto_ph_correction_pending_{false};  // Flag: trigger pH correction after current operation

    // ========================================================================
    // Automatic Feeding State
    // ========================================================================

    /// Enable/disable automatic feeding (persisted to NVS)
    bool auto_feeding_enabled_{true};

    /// Local date (days since 1970-01-01, getLocalDateOrdinal()) of the last auto-feed.
    /// -1 = not read from NVS yet (read lazily on the first trigger check).
    int32_t last_auto_feed_day_{-1};

    /// NVS key (int32) for last_auto_feed_day_, per preset (Haupt: "AutoFeedDay").
    /// Written only when the day changes (<= once a day).
    const char* autoFeedDayKey() const;

    /// NVS key for auto-feeding enable/disable state
    static constexpr const char* NVS_KEY_AUTO_FEED_ENABLE = "AutoFeedEnable";

    // ========================================================================
    // Operation Context (for nutrient dosing volume selection)
    // ========================================================================

    /// True when running reservoir change sequence, false for normal daily feeding
    /// When true: use getTotalTankVolume() for nutrient dosing
    /// When false: use getTankVolumeDelta() for nutrient dosing
    bool is_reservoir_change_{false};

    /// True when running a mother plant nutrient mix — skips EC_MIXING and returns to IDLE directly
    bool is_mother_mix_{false};

    /// Were function-static in handleIdle / handleNight / loop (same initial values)
    uint32_t idle_psm_check_ms_{0};
    uint32_t night_psm_check_ms_{0};
    bool grow_light_on_{false};
    bool grow_light_first_run_{true};
    uint32_t ec_pump_duration_ms_{0};  // run time of the current EC_FEEDING pump (was function-static)
    uint32_t ec_pump_on_ms_{0};        // millis() when the current EC_FEEDING pump went ON
    float ec_feed_dosed_ml_{0.0f};     // mL A+B+C delivered in this EC_FEEDING pass (flow x measured run time)

    // ========================================================================
    // Auto Reservoir Change (Weekly)
    // ========================================================================

    /// Enable/disable automatic weekly reservoir change
    bool auto_reservoir_change_enabled_{false};

    /// Day of week for auto reservoir change (0=Sunday, 1=Monday, ..., 6=Saturday)
    uint8_t auto_reservoir_change_day_{0};

    /// Week number (getCurrentWeekNumber()) of the last auto reservoir change.
    /// -1 = not read from NVS yet (read lazily on the first trigger check).
    int32_t last_auto_res_week_{-1};

    /// NVS key (int32) for last_auto_res_week_, per preset (Haupt: "AutoResWeek").
    /// Written only when the week changes.
    const char* autoResWeekKey() const;

    /// NVS key for auto reservoir change enable/disable state
    static constexpr const char* NVS_KEY_AUTO_RES_ENABLE = "AutoResEnable";

    /// NVS key for auto reservoir change day of week
    static constexpr const char* NVS_KEY_AUTO_RES_DAY = "AutoResDay";

    // ========================================================================
    // Auto-Fill State
    // ========================================================================

    /// Enable/disable automatic water fill when EMPTY sensor triggers
    bool auto_fill_enabled_{false};

    /// NVS key for auto-fill enable/disable state
    static constexpr const char* NVS_KEY_AUTO_FILL_ENABLE = "AutoFillEn";

    // ========================================================================
    // Guarded fill (overflow protection, water_ops.cpp; FSMINFO.md "Guarded Fill")
    // ========================================================================
    // A fill is split into segments between sensor crossings. Each segment has its own time
    // limit from its volume (+ margin); a crossing re-anchors the timer, so a detached sensor
    // overfills by at most one segment's margin.
    enum class FillSegment : uint8_t {
        BELOW_EMPTY,   // all OFF -> EMPTY must switch ON within FILL_BELOW_EMPTY_FRACTION x total
        EMPTY_TO_LOW,  // EMPTY ON, LOW OFF -> LOW within (total - delta)
        LOW_TO_HIGH,   // LOW crossed during this fill -> HIGH within delta
        TOP_UP         // LOW already ON at start (level unknown) -> hard cap, no fault
    };
    enum class FillStart : uint8_t { STARTED, ALREADY_FULL, REFUSED };
    enum class FillProgress : uint8_t { RUNNING, FULL, TOP_UP_DONE, FAULT };

    FillSegment fill_segment_{FillSegment::BELOW_EMPTY};
    uint32_t fill_segment_start_ms_{0};
    uint32_t fill_segment_limit_ms_{0};
    uint32_t fill_last_progress_log_ms_{0};

    /// Extra volume per segment on top of its nominal volume (Haupt: 10 % of 27.4 L = 2.7 L = 1.3 cm)
    static constexpr float FILL_TIMEOUT_MARGIN = 0.10f;
    /// Max volume from a drained tank (all OFF) until EMPTY switches ON, as a share of the preset's
    /// EMPTY->HIGH volume (Haupt 9.5 L; placeholder, plan/TO_MEASURE.md)
    static constexpr float FILL_BELOW_EMPTY_FRACTION = 0.20f;
    /// Max volume of a top-up started with LOW already ON (the level inside LOW->HIGH is unknown),
    /// as a share of the preset's LOW->HIGH volume (Haupt 4.1 L = 2 cm, Mutter 0.8 L)
    static constexpr float FILL_TOP_UP_FRACTION = 0.15f;

    bool water_level_fault_latched_{false};
    std::string water_level_fault_reason_;
    bool water_level_fault_auto_logged_{false};  // IDLE logs the suspended auto triggers once
    static constexpr const char* NVS_KEY_WL_FAULT = "WlFault";

    // Camera check (camera_watch.cpp)
    void updateCameraWatch();
    void applyCameraAnswer(const CameraAnswer& a, uint32_t now);
    std::string cameraProfileForPreset() const;  // preset name as the camera spells it
    bool camera_check_enabled_{false};
    CameraWatch camera_watch_;
    uint32_t camera_requested_ms_{0};
    std::string camera_check_time_;              // "HH:MM" of the last answer
    static constexpr uint32_t CAMERA_REPLY_MAX_AGE_MS = 60000;

    // ========================================================================
    // Auto pH Correction State
    // ========================================================================

    /// Enable/disable automatic periodic pH correction from IDLE state
    bool auto_ph_correction_enabled_{true};

    /// NVS key for auto pH correction enable/disable state
    static constexpr const char* NVS_KEY_AUTO_PH_CORR = "AutoPHCorr";

    // ========================================================================
    // EC-Dependent Manual Feeding State
    // ========================================================================

    /// True when feeding was manually triggered and should use calendar-dose/5 installments
    bool feeding_manual_mode_{false};

    /// Safety cap on installment cycles for manual feeding
    static constexpr uint8_t FEEDING_MANUAL_MAX_CYCLES = 20;

    /// Fixed nutrient rates for mother plant mix (last grow-day values)
    static constexpr float MOTHER_MIX_A_ML_PER_L = 1.44f;
    static constexpr float MOTHER_MIX_B_ML_PER_L = 0.96f;
    static constexpr float MOTHER_MIX_C_ML_PER_L = 0.48f;

    // ========================================================================
    // Runtime Dose Override (Phase 6)
    // ========================================================================

    float ec_target_multiplier_{1.0f};  // Scales calendar EC target (1.0 = use calendar target as-is)

    // ========================================================================
    // EC Feeding State
    // ========================================================================

    // EC Adaptive K-factor (docs/CONTROL_LOGIC.md)
    // Dose (mL/L) = EC gap (µS/cm) * K. Start value 2.5 mL/L per mS/cm, about what the Haupt
    // calendar implies (e.g. days 24-28: 4.4 mL/L for ~1.5 mS/cm rise).
    static constexpr float EC_K_DEFAULT = 0.0025f;
    float ec_K_feed_{EC_K_DEFAULT};                 // Current EC K-factor (EMA-smoothed), mL/L per µS/cm
    static constexpr float EC_K_EMA_ALPHA = 0.20f;
    static constexpr float EC_K_MIN_CLAMP = 0.0005f;   // 0.5 mL/L per mS/cm
    static constexpr float EC_K_MAX_CLAMP = 0.0100f;   // 10 mL/L per mS/cm
    float ec_pre_feeding_{0.0f};                    // EC value before feeding cycle started (µS/cm)
    float ec_total_ml_per_L_{0.0f};                 // Total mL/L dosed in current EC cycle (accumulated)
    uint8_t ec_attempt_count_{0};                   // Number of EC correction attempts in current cycle
    static constexpr uint8_t MAX_EC_ATTEMPTS = 3;
    int64_t last_ec_feeding_timestamp_{0};           // Unix timestamp (s) of last completed EC feeding
    static constexpr int64_t EC_MIN_INTERVAL_S = 43200;  // 12 hours minimum between EC feedings
    float ec_dose_A_ml_{0.0f};                      // Calculated dose for NutrientPumpA (mL)
    float ec_dose_B_ml_{0.0f};                      // Calculated dose for NutrientPumpB (mL)
    float ec_dose_C_ml_{0.0f};                      // Calculated dose for NutrientPumpC (mL)
    bool ec_cycle_water_filled_{false};             // Guard: water fill happened during EC cycle
    bool auto_ec_check_pending_{false};             // Flag: trigger EC check after WATER_FILLING
    static constexpr const char* NVS_KEY_EC_K = "EcKv3";  // v3: dose = dEC * K (v2 values were never effective)


    // ========================================================================
    // pH Correction State
    // ========================================================================

    float ph_current_{0.0f};              // Current pH reading
    std::vector<float> ph_readings_;      // Buffer for robust averaging
    uint32_t ph_attempt_count_{0};        // Number of pH correction attempts
    float ph_dose_ml_{0.0f};              // Calculated acid dose in milliliters
    uint32_t ph_dose_duration_ms_{0};     // Calculated acid dose duration (converted from mL)
    uint32_t ph_mixing_duration_ms_{0};   // Calculated mixing duration based on tank volume
    uint32_t ph_measuring_duration_ms_{PH_MEASURING_DURATION};  // Stabilization duration chosen at PH_MEASURING entry (consumes stabilize flags)
    static constexpr uint8_t MAX_PH_ATTEMPTS = 5;

    // Adaptive pH K-factor (docs/CONTROL_LOGIC.md)
    float ph_K_{0.25f};                         // Current K-factor (EMA-smoothed)
    std::function<void(float)> ph_k_update_callback_;

    /// Running actuator tests (startActuatorTest); checked in loop()
    struct ActuatorTest {
        const char* id{nullptr};
        uint32_t start_ms{0};
        uint32_t run_ms{0};
    };
    ActuatorTest actuator_tests_[8];
    void updateActuatorTests();
    void cancelActuatorTests();
    static constexpr float PH_K_EMA_ALPHA = 0.20f;
    static constexpr float PH_K_OVERSHOOT_ALPHA = 0.50f;  // EMA weight when the dose overshot (pH below target)
    // One K range for everything: learning, slider (plantOS.yaml), YAML default, NVS check at boot.
    // Measured 2026-12-05 in the Mutter tank: K ~0.9-1.0 mL per (pH x L).
    static constexpr float PH_K_MIN = 0.05f;
    static constexpr float PH_K_MAX = 2.00f;
    static constexpr float PH_CORRECTION_TARGET = 5.85f;  // Biological target pH for injection
    static constexpr float PH_DOSE_FRACTION = 0.6f;       // Dose only 60 % of the computed amount per attempt (rest in later attempts)
    static constexpr float PH_MIN_DOSE_ML = 0.5f;
    static constexpr float PH_MAX_DOSE_ML_PER_L = 0.5f;   // Per-attempt cap by tank size (5.5 L -> 2.75 mL)
    static constexpr float PH_MAX_DOSE_ML = 10.0f;  // Absolute cap; keep AcidPump max duration >= PH_MAX_DOSE_ML / pump_ph_flow_rate_ml_s
    float ph_K_default_{0.25f};                 // YAML ph_k_factor (NVS fallback)
    uint8_t ph_live_ok_checks_{0};              // Consecutive 1-min IDLE checks with live pH in the safe range
    uint8_t ph_live_above_min_checks_{0};       // ... with live pH >= calendar target_min
    static constexpr uint8_t PH_LIVE_RESOLVE_CHECKS = 10;  // 10 min of good live pH resolves PH_CRITICAL / PH_TOO_LOW
    float ph_cycle_start_ph_{0.0f};             // pH before first injection in cycle
    float ph_cycle_total_ml_{0.0f};             // Total mL dosed in correction cycle
    bool ph_cycle_water_filled_{false};         // Guard: water fill happened during cycle
    bool ph_cycle_aborted_{false};              // Guard: cycle was aborted
    bool ph_cycle_unstable_{false};             // a post-dose measurement found no trustworthy end value
    // After a dose PH_MEASURING predicts the end value of the settling pH (ph_settle.h) with the
    // preset's learned tau1/tau2 instead of waiting for it; no trustworthy prediction after
    // PH_STABLE_MAX_MS -> the last PH_STABLE_WINDOW readings, ph_cycle_unstable_.
    static constexpr size_t PH_STABLE_WINDOW = 6;              // readings (5 s apart) = 30 s
    static constexpr uint32_t PH_STABLE_MAX_MS = 1800000;      // 30 min after the dose
    static constexpr uint32_t PH_PREDICT_AFTER_DOSE_MS = 480000;  // first prediction 8 min after the dose
    std::vector<float> ph_reading_t_;           // seconds since the dose, one per ph_readings_ entry
    uint32_t ph_dose_end_ms_{0};                // when the last acid dose of the cycle ended
    ph_settle::Predictor ph_predictor_;
    bool ph_prediction_valid_{false};
    float ph_prediction_{0.0f};
    uint32_t ph_prediction_logged_ms_{0};
    float ph_tau1_s_{ph_settle::DEFAULT_TAU1_S};  // learned per preset (NVS PhTa*/PhTb*)
    float ph_tau2_s_{ph_settle::DEFAULT_TAU2_S};

    // Background record of the pH for 60 min after the last dose (any state), then a grid fit of
    // tau1/tau2 and K learning from the fitted end value. Aborted when a pump or valve that changes
    // the tank runs, on a preset switch, calibration, PAUSE, SHUTDOWN, ERROR.
    struct PhSettleWatch {
        static constexpr size_t CAP = 241;  // 60 min every 15 s
        bool active{false};
        bool fitting{false};
        uint32_t start_ms{0};
        uint32_t last_sample_ms{0};
        uint32_t on_counts{0};
        uint8_t preset{0};
        float start_ph{0.0f};
        float total_ml{0.0f};
        size_t n{0};
        size_t i0{0};
        float t[CAP]{};
        float ph[CAP]{};
        ph_settle::TauFit fit;
    };
    PhSettleWatch settle_;

    // Acid pump pulse model: run time = mL / flow + dead time; the mL dosed are counted from the
    // measured run time (handlePhInjecting). Flow and dead time from the pulse calibration (NVS
    // AcidFlow / AcidDead / AcidCalPwm), else the YAML flow and 0 s.
    float acid_dead_s_{0.0f};
    float acid_cal_pwm_{-1.0f};          // PWM (0-1) of the calibration, -1 = not calibrated
    uint32_t acid_on_ms_{0};
    struct AcidPulseTest {
        int which{-1};                   // -1 = not running
        uint8_t left{0};
        bool on{false};
        uint32_t t_ms{0};
        uint32_t sum_on_ms{0};
        uint8_t done{0};
    };
    AcidPulseTest acid_pulse_test_;
    float acid_pulse_avg_s_[2]{0.0f, 0.0f};  // measured mean run time per pulse
    float acid_pulse_ml_[2]{0.0f, 0.0f};     // entered volume of all 10 pulses
    std::string acid_cal_result_;
    static constexpr uint8_t ACID_PULSES = 10;
    static constexpr uint32_t ACID_PULSE_MS[2] = {300, 1000};
    static constexpr uint32_t ACID_PULSE_PAUSE_MS = 3000;
    void updateAcidPulseTest();          // from updateActuatorTests()
    void loadAcidPumpCalibration();      // setup()
    float acidFlowMlS() const;
    float acidDoseRunS(float ml) const;
    static constexpr uint32_t PH_SETTLE_WATCH_MS = 3600000;
    static constexpr uint32_t PH_SETTLE_SAMPLE_MS = 15000;
    void startPhSettleWatch();
    void updatePhSettleWatch();       // from loop()
    void finishPhSettleWatch();
    void abortPhSettleWatch(const char *why);
    /// Sum of the ON counts of the actuators that change the tank (acid, nutrients, water in/out)
    uint32_t tankActuatorOnCounts() const;
    const char *phTauKey(int which) const;  // which 1 or 2
    bool ph_post_fill_stabilize_{false};        // Use POST_FILL_STABILIZE_MS in PH_MEASURING (after water fill)
    bool ph_post_feed_stabilize_{false};        // Use POST_FEED_STABILIZE_MS in PH_MEASURING (after EC feeding)
    /// NVS key of the active preset's pH K: Anzucht "PhK0", Mutter "PhK1", Haupt "PhK" (the key from before presets)
    const char *phKKey() const;
    /// Load the active preset's K (missing -> YAML default; out of range -> default + PH_K_OUT_OF_RANGE), show it
    void loadPhKForActivePreset();

    // ========================================================================
    // pH Calibration State - Enhanced with robust averaging
    // ========================================================================
    // Each calibration point requires stable readings before proceeding
    // Stability check: 5 batches × 20 readings (1/s), back to back (the 30 s batch wait never worked)
    // Then verify last 3 batches are within 0.1 pH difference

    enum class CalibrationStep {
        IDLE,              // Not calibrating

        // Mid-point calibration (pH 7.00)
        MID_PROMPT,        // Prompt user to insert probe in pH 7.00 buffer
        MID_STABILIZING,   // Taking readings and checking for stability
        MID_CALIBRATE,     // Stable - send calibration command
        MID_COMPLETE,      // Mid-point complete

        // Low-point calibration (pH 4.00)
        LOW_PROMPT,        // Prompt user to insert probe in pH 4.00 buffer
        LOW_STABILIZING,   // Taking readings and checking for stability
        LOW_CALIBRATE,     // Stable - send calibration command
        LOW_COMPLETE,      // Low-point complete

        // High-point calibration (pH 10.01)
        HIGH_PROMPT,       // Prompt user to insert probe in pH 10.01 buffer
        HIGH_STABILIZING,  // Taking readings and checking for stability
        HIGH_CALIBRATE,    // Stable - send calibration command
        HIGH_COMPLETE,     // High-point complete

        COMPLETE           // All calibration points complete
    };

    CalibrationStep calib_step_{CalibrationStep::IDLE};
    uint32_t calib_step_start_time_{0};          // Time when calibration step started
    bool calib_confirmed_{false};                // operator pressed "Next" for the current prompt
    ControllerState calib_return_state_{ControllerState::IDLE};  // IDLE, or PAUSE when started from PAUSE (probe cleaning)
    float calib_last_reading_{0.0f};             // latest calibration reading (progress text)
    float calib_stable_mean_{0.0f};              // mean of the last 3 batches once stable
    uint8_t calib_points_done_{0};               // calibration commands accepted in this run
    std::string calib_note_;                     // shown with the next prompt (e.g. wrong buffer)
    std::string calib_result_;                   // last run's outcome, shown when not calibrating
    static constexpr uint32_t CALIB_CONFIRM_TIMEOUT_MS = 1800000;  // 30 min without "Next" -> abort
    static constexpr float CALIB_MAX_DEVIATION = 1.0f;  // stable reading this far off the buffer: refuse

    // ========================================================================
    // EC Calibration State - Single-point with standard 1413 uS/cm solution
    // ========================================================================

    enum class ECCalibStep {
        IDLE,
        RINSE_PROMPT,    // 30s: instruct user to rinse probe
        DIP_PROMPT,      // 30s: instruct user to dip in calibration solution
        STABILIZING,     // Collect ≥30 readings at 1s; check CV < 5%
        CALCULATING,     // Compute factor, validate 0.5–2.0, save via HAL
        STORE_PROMPT,    // 30s: instruct user to return probe or store dry
        COMPLETE         // Transition to IDLE
    };

    ECCalibStep ec_calib_step_{ECCalibStep::IDLE};
    uint32_t ec_calib_step_start_time_{0};
    float ec_calib_target_{1413.0f};
    std::vector<float> ec_calib_readings_;
    uint32_t ec_calib_last_reading_time_{0};
    bool ec_calib_prompt_shown_{false};

    static constexpr uint32_t EC_CALIB_PROMPT_DURATION   = 30000;  // 30s
    static constexpr uint32_t EC_CALIB_READING_INTERVAL  = 1000;   // 1s
    static constexpr size_t   EC_CALIB_MIN_READINGS       = 30;
    static constexpr float    EC_CALIB_VARIANCE_THRESHOLD = 0.05f; // 5% CV
    static constexpr float    EC_CALIB_FACTOR_MIN         = 0.5f;
    static constexpr float    EC_CALIB_FACTOR_MAX         = 2.0f;

    // Robust averaging for calibration stability check
    static constexpr size_t CALIB_READINGS_PER_BATCH = 20;  // 20 readings per batch
    static constexpr size_t CALIB_TOTAL_BATCHES = 5;        // 5 batches total
    static constexpr uint32_t CALIB_READING_INTERVAL = 1000; // 1 second between readings
    static constexpr float CALIB_STABILITY_THRESHOLD = 0.1f; // ±0.1 pH difference

    float calib_batch_averages_[CALIB_TOTAL_BATCHES];       // Average of each batch
    size_t calib_current_batch_{0};                         // Current batch index
    size_t calib_readings_in_batch_{0};                     // Readings collected in current batch
    float calib_batch_sum_{0.0f};                           // Sum of readings in current batch
    uint32_t calib_last_reading_time_{0};                   // Time of last reading

    // ========================================================================
    // LED Behavior System
    // ========================================================================

    std::unique_ptr<LedBehaviorSystem> led_behaviors_;

    // ========================================================================
    // State Handlers (called from loop())
    // ========================================================================

    void handleInit();
    void recoverFromPsm();
    void resendRecoveryDrainOff();
    void handleIdle();
    // handleIdle / handleNight / loop parts (controller.cpp)
    bool checkPersistedHoldState(uint32_t &last_check_ms, uint32_t now);
    void syncCalendarDate();
    bool checkPeriodicPh(uint32_t now);
    bool checkAutoTriggers();
    void updateStatusReport();
    void printStatusReport();
    void controlGrowLight();
    void handleNight();
    void handleShutdown();
    void handlePause();
    void handleError();
    void handlePhProcessing();
    void handlePhMeasuring();
    void handlePhCalculating();
    void handlePhInjecting();
    void handlePhMixing();
    void handlePhCalibrating();
    void handleFeeding();
    void handleWaterFilling();
    void handleWaterEmptying();
    void handleFeedFilling();
    // water_ops.cpp helpers
    void stopWaterActuator(const char *id);
    void clearPsmEvent();
    /// Clear the PSM event only if it is `event_id`; true when it was cleared
    bool clearPsmEventIf(const char *event_id);
    void alertWaterSensorsMissing(const char *operation);
    void queuePostFillChecks();
    void finishDrain();
    FillStart beginGuardedFill(const char *tag);
    FillProgress updateGuardedFill(const char *tag);
    void startFillSegment(FillSegment segment, const char *tag);
    uint32_t fillSegmentLimitMs(FillSegment segment) const;
    void latchWaterLevelFault(const char *alert_type, const std::string &reason, const std::string &root_cause,
                              const std::string &user_action);
    void handleEcProcessing();
    void handleEcCalculating();
    void handleEcFeeding();
    void handleEcMixing();
    void handleEcMeasuring();
    void handleEcCalibrating();
    bool checkEcCalibrationStability();

    // Helper methods for calibration
    void resetCalibrationBatch();
    bool checkCalibrationStability();
    /// One STABILIZING tick for a calibration point; true when the point is stable.
    bool stepPhCalibrationBatch(const char *point_name, uint32_t now);
    /// Next CalibrationStep (enum order), restart its timer, log the prompt of a new point.
    void advancePhCalibrationStep(uint32_t now);
    void logPhCalibrationPrompt(int point);
    void finishPhCalibration();
    /// Leaving PH_CALIBRATING by any path (transitionTo): verbose off, note an unfinished run
    void onLeavePhCalibration(const char *reason);
    /// Forget pre-pause sensor history (plausibility jumps, pH trend): probes were out / cleaned
    void resetSensorHistory();

    /**
     * Send current water temperature compensation to pH sensor
     * Called before critical pH readings (measuring, calibration, feeding)
     */
    void sendTemperatureCompensation();

    // ========================================================================
    // Start guards (one entry point for every start*() call)
    // ========================================================================

    enum class Operation : uint8_t {
        PH_CORRECTION, PH_CALIBRATION, FEEDING, MOTHER_MIX, FILL, DRAIN, FEED,
        EC_CHECK, EC_CALIBRATION, RESERVOIR_CHANGE
    };

    /// May `op` start now? Needs IDLE (NIGHT and busy states refuse) plus the hardware the
    /// operation uses. On false, *reason says why (static string).
    bool canStart(Operation op, const char **reason) const;

    /// canStart() + a "Cannot start <name>: <reason>" warning on refusal.
    bool startAllowed(Operation op, const char *name);

    // ---- Presets (presets.cpp) ----
    /// Functions (preset_model::FN_*) an operation needs: the capability table
    static uint8_t operationFunctions(Operation op);
    /// The active preset has every function `op` needs (state not checked)
    bool operationAvailable(Operation op) const;
    /// "not available in preset Mutter (needs Drain)" in refusal_reason_
    const char *missingFunctionsReason(uint8_t missing) const;
    /// false + refusal if the active preset lacks the actuator's function
    bool actuatorAvailable(const char *actuator_id, const char *what);
    /// Preset switch / edit allowed in this state? Refuses (log + Last Refusal) if not.
    bool presetChangeAllowed(const char *what);
    /// WARN log + Last Refusal / Last Refusal only
    void refuse(const char *what, const char *reason);
    void recordRefusal(const char *what, const char *reason);
    void stopActuatorIfOn(const char *id);
    /// Turn off the actuators of the functions in `mask` (only those that are on)
    void stopFunctionActuators(uint8_t mask);
    void restoreAirPumpMode();
    /// Forget the per-tank cycle state of the previous preset (queued checks, EC/pH cycles, guards)
    void resetTankState();
    bool setPresetVolumes(float delta_l, float total_l, const char *what);
    /// Mixing time without the air pump: x no_air_settle_factor_, capped at NO_AIR_MAX_MIX_MS
    uint32_t applyNoAirSettle(uint32_t mix_ms) const;

    mutable char refusal_reason_[96]{};
    std::string last_refusal_;
    float no_air_settle_factor_{2.0f};
    static constexpr uint32_t NO_AIR_MAX_MIX_MS = 1200000;  // 20 min

    /// Reset the pH correction cycle state before a new correction run
    void resetPhCycle();

    // ========================================================================
    // State Transition
    // ========================================================================

    /**
     * Transition to new state
     * Updates state tracking and triggers LED behavior change
     */
    void transitionTo(ControllerState newState);

    /**
     * Get elapsed time in current state (milliseconds)
     */
    uint32_t getStateElapsed() const;

    /**
     * Calculate pH mixing duration based on tank volume
     * Linear formula: 1.7L→30s, 70L→600s, clamped to [30 s, 600 s]
     * Returns duration in milliseconds
     */
    uint32_t calculatePhMixingDuration() const;

    /**
     * Check if automatic feeding should trigger
     * Checks all conditions: water level, state, mode, daily limit
     * @return true if all conditions met for auto-feeding
     */
    bool shouldTriggerAutoFeeding();

    /// Last auto-feed day / auto reservoir change week, read from NVS on first use.
    int32_t lastAutoFeedDay();
    int32_t lastAutoResWeek();
    /// Remember the day / week of an automatic trigger in RAM and NVS (NVS only when it changes).
    void markAutoFeedDay(int32_t day);
    void markAutoResWeek(int32_t week);

    /**
     * Check if auto reservoir change should be triggered
     * Checks all conditions: enabled, day of week, weekly limit
     * @return true if all conditions met for auto reservoir change
     */
    bool shouldTriggerAutoReservoirChange();

    /// Local week index (schedule_math::weekNumber of the local date), 0 if no valid time
    int32_t getCurrentWeekNumber();

    /// Local day of week (0=Sunday ... 6=Saturday), 255 if no valid time
    uint8_t getCurrentDayOfWeek();

    // ========================================================================
    // Actuator Control Helpers (Controller → SafetyGate → HAL)
    // ========================================================================

    /**
     * Request pump operation via SafetyGate
     * @param pumpId Pump identifier (e.g., "AcidPump")
     * @param state true=ON, false=OFF
     * @param durationSec Maximum duration in seconds (0=no limit)
     * @param forceExecute If true, bypass debouncing (for health monitoring)
     * @return true if approved by SafetyGate
     */
    bool requestPump(const char *pumpId, bool state, uint32_t durationSec = 0, bool forceExecute = false);

    /**
     * Request valve operation via SafetyGate
     * @param valveId Valve identifier (e.g., "WaterValve")
     * @param state true=OPEN, false=CLOSED
     * @param durationSec Maximum duration in seconds (0=no limit)
     * @return true if approved by SafetyGate
     */
    bool requestValve(const char *valveId, bool state, uint32_t durationSec = 0);

    /**
     * Emergency stop - turn off all pumps
     * Used in error conditions and maintenance mode
     */
    void turnOffAllPumps();

    // ========================================================================
    // Sensor Helpers (Controller → HAL)
    // ========================================================================

    /**
     * Read current pH value from HAL
     * @return pH value (0.0 if not available)
     */
    float readPH();

    /**
     * Check if pH sensor has valid reading
     */
    bool hasPhValue();

    // ========================================================================
    // pH Correction Helpers
    // ========================================================================

    /**
     * Acid dose in mL to bring current_ph down to PH_CORRECTION_TARGET (5.85)
     */
    float calculateAcidDoseML(float current_ph);

    /**
     * Perform robust average of pH readings
     * Calculates average after rejecting outliers
     * @return Robust average pH value
     */
    float calculateRobustPhAverage();

    /**
     * Update adaptive pH K-factor after a completed correction cycle
     * Uses EMA smoothing and saves result to NVS
     * @param ph_before pH at start of cycle (before first injection)
     * @param ph_after pH after final measurement
     * @param ml_total Total mL of acid dosed in cycle
     */
    void updatePhKFactor(float ph_before, float ph_after, float ml_total, float alpha = PH_K_EMA_ALPHA);
    /// Live pH in IDLE: resolve PH_CRITICAL / PH_TOO_LOW / PH_OVERDOSE once it is good for 10 min (health_checks.cpp)
    void checkPhAlertsFromLiveValue(float ph);
    /// Once a minute from loop(): live pH trend in an untouched tank -> ACID_LEAK (health_checks.cpp)
    void updateAcidLeakCheck();
    acid_leak::Window acid_leak_window_;
    uint32_t acid_leak_last_tick_ms_{0};
    uint32_t acid_leak_on_counts_{0};      // sum of ON counts of the tank actuators at the last tick
    static constexpr uint32_t ACID_LEAK_TICK_MS = 60000;
    /// pH target range of the current calendar day (fallback PH_TARGET_MIN/MAX)
    void phTargetRange(float &target_min, float &target_max) const;

    /**
     * Update adaptive EC K-factor after a completed feeding cycle
     * @param ec_before EC at start of cycle (µS/cm)
     * @param ec_after EC after final measurement (µS/cm)
     * @param ml_per_L_total Total mL/L of nutrients dosed across all attempts
     */
    void updateEcKFactor(float ec_before, float ec_after, float ml_per_L_total);

    /**
     * Transition to PH_PROCESSING if auto_ph_correction_pending_, otherwise IDLE.
     * Used by EC_PROCESSING when it exits without feeding (EC OK, EC unconfigured, etc.)
     * Implements post-fill sequencing: water fill → EC check → pH correction
     */
    void transitionAfterEcSkipped();

    // ========================================================================
    // Constants
    // ========================================================================

    static constexpr const char* TAG = "plantos_controller";

    // State timeouts (milliseconds)
    static constexpr uint32_t INIT_DURATION = 3000;           // 3 seconds boot
    static constexpr uint32_t ERROR_DURATION = 5000;          // 5 seconds error display
    static constexpr uint32_t PH_MEASURING_DURATION = 30000;  // 30 seconds stabilization (normal)
    static constexpr uint32_t POST_FILL_STABILIZE_MS = 600000; // 10 min - pH stabilization after water fill
    static constexpr uint32_t POST_FEED_STABILIZE_MS = 300000; // 5 min - pH stabilization after EC feeding
    // NOTE: PH_MIXING_DURATION is now calculated dynamically based on tank volume
    // See calculatePhMixingDuration() for linear formula (1.7L→30s, 70L→600s)

    // pH correction parameters
    static constexpr float PH_TARGET_MIN = 5.5f;
    static constexpr float PH_TARGET_MAX = 6.5f;

    // ========================================================================
    // Sensor retry (pH measuring)
    // ========================================================================

    /**
     * SensorRetryState - Tracks consecutive sensor read failures
     *
     * Separate from operation retry to allow faster retry cycles for sensor failures.
     */
    struct SensorRetryState {
        uint8_t consecutive_failures;    // Consecutive sensor read failures
        uint32_t last_failure_time;      // millis() of last failure
        uint32_t backoff_delay_ms;       // Current backoff delay
        static constexpr uint8_t MAX_SENSOR_RETRIES = 5;

        SensorRetryState()
            : consecutive_failures(0), last_failure_time(0), backoff_delay_ms(5000) {}

        void recordFailure() {
            consecutive_failures++;
            last_failure_time = esphome::millis();
            // Exponential backoff: 5s, 10s, 15s
            backoff_delay_ms = std::min(static_cast<uint32_t>(5000 + (consecutive_failures * 5000)), static_cast<uint32_t>(15000));
        }

        void reset() {
            consecutive_failures = 0;
            last_failure_time = 0;
            backoff_delay_ms = 5000;
        }

        bool shouldRetry() const {
            return consecutive_failures < MAX_SENSOR_RETRIES;
        }

        bool isBackoffComplete(uint32_t current_time) const {
            if (consecutive_failures == 0) return true;
            return (current_time - last_failure_time) >= backoff_delay_ms;
        }
    };

    SensorRetryState sensor_retry_state_;

    // ========================================================================
    // SENSOR HEALTH (Phase 7)
    // ========================================================================

    bool temp_alert_active_{false};  // a temperature alert fired since the last in-range reading

    // Sensor plausibility tracking (Phase 7)
    float last_ph_plausibility_value_{0.0f};    // Previous pH for rate-of-change check
    int64_t last_ph_plausibility_time_{0};       // Unix timestamp of last pH plausibility reading
    float last_ec_plausibility_value_{-1.0f};    // Previous EC for jump detection (-1 = unset)

    // Periodic sensor health check timer
    uint32_t last_sensor_health_check_time_{0};
    static constexpr uint32_t SENSOR_HEALTH_CHECK_INTERVAL_MS = 60000;  // 1 min

    // ========================================================================
    // CALIBRATION REMINDERS (Phase 7)
    // ========================================================================

    int64_t last_ph_calibration_ts_{0};   // Unix timestamp of last pH calibration
    int64_t last_ec_calibration_ts_{0};   // Unix timestamp of last EC calibration
    // Local date ordinal of the last [CALIB_REMINDER] log line (NVS-backed, -1 = not loaded yet)
    int32_t ph_calib_reminder_logged_day_{-1};
    int32_t ec_calib_reminder_logged_day_{-1};
    static constexpr const char* NVS_KEY_PH_CALIB_LOGGED_DAY = "PhCalibLogDay";
    static constexpr const char* NVS_KEY_EC_CALIB_LOGGED_DAY = "EcCalibLogDay";
    static constexpr int64_t PH_CALIB_INTERVAL_S = 1209600;   // 14 days
    static constexpr int64_t EC_CALIB_INTERVAL_S = 2592000;   // 30 days
    static constexpr const char* NVS_KEY_PH_CALIB_TS = "PhCalibTs";
    static constexpr const char* NVS_KEY_EC_CALIB_TS = "EcCalibTs";

    // Helper methods for enhanced error handling
    bool requestPumpAdaptive(const char *pumpId, bool state, uint32_t requested_duration_sec, bool forceExecute);

    /**
     * Shelly reachability (cached by the HAL's worker) -> SHELLY_OFFLINE alert
     * Called periodically from IDLE state (every 30 seconds)
     */
    void checkShellyHealth();

    /**
     * Check water temperature against safe thresholds and fire/clear alerts
     * Thresholds: <15°C WARNING, >28°C WARNING, >32°C CRITICAL
     */
    void checkTemperatureAlerts();

    /**
     * Check pH and EC readings for out-of-range values and suspicious changes
     * pH: valid range 3.0–10.0, rate-of-change limit 1.0 pH/min
     * EC: valid range 0–5000 µS/cm, jump limit 1000 µS/cm between checks
     */
    void checkSensorPlausibility();

    /**
     * Check water level sensor states for logical contradictions
     * EMPTY is the lowest sensor — HIGH=ON + EMPTY=OFF is the impossible state (sensor fault)
     */
    void checkWaterLevelPlausibility();

    /**
     * Check if pH or EC calibration is overdue and fire reminder alerts
     * pH: 14-day interval, EC: 30-day interval
     * Only runs when NTP time is available
     */
    void checkCalibrationReminders();
    void logCalibReminderOncePerDay(const char *key, int32_t &logged_day, const char *msg);

    // Actuator IDs (must match SafetyGate configuration)
    static constexpr const char* ACID_PUMP = "AcidPump";
    static constexpr const char* NUTRIENT_PUMP_A = "NutrientPumpA";
    static constexpr const char* NUTRIENT_PUMP_B = "NutrientPumpB";
    static constexpr const char* NUTRIENT_PUMP_C = "NutrientPumpC";
    static constexpr const char* WATER_VALVE = "WaterValve";
    static constexpr const char* WASTEWATER_PUMP = "WastewaterPump";
    static constexpr const char* AIR_PUMP = "AirPump";
};

} // namespace plantos_controller
