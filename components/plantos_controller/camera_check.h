#pragma once
// Camera check, pure part: reads the camera node's /check answer and decides which alerts follow.
// No ESPHome includes, host-tested (tests/test_camera_check.cpp). Contract: docs/camera-protocol.md
// The camera never releases or starts anything here; it can only raise alerts and latch the water level fault.
#include <cstdint>
#include <string>

namespace plantos_controller {

constexpr int CAMERA_PROTO = 1;

enum class Tri : uint8_t { UNKNOWN, NO, YES };

struct CameraAnswer {
    enum class Kind : uint8_t {
        NONE,       // no HTTP 200 (off, crashed, no WiFi)
        BAD,        // not the JSON of the contract
        PROTO,      // another protocol version
        VALID,
    };
    Kind kind{Kind::NONE};
    std::string error;  // "" = the sensor and light fields are a statement
    std::string profile, expect, calib;
    Tri high{Tri::UNKNOWN}, low{Tri::UNKNOWN}, empty{Tri::UNKNOWN}, light{Tri::UNKNOWN};
    float scene{-1};  // < 0 = not measured
    int luma{-1};     // < 0 = no picture
};

/// Every field of the contract that is used here must be there with the right type, otherwise BAD
CameraAnswer parseCameraAnswer(int http_status, const std::string &body);

class CameraWatch {
public:
    enum class Lamp : uint8_t { UNKNOWN, OFF, ON };  // what the Shelly says; UNKNOWN = not our lamp
    enum class Act : uint8_t { KEEP, RAISE, RESOLVE };

    struct Decision {
        Act offline{Act::KEEP};    // CAMERA_OFFLINE
        Act protocol{Act::KEEP};   // CAMERA_PROTOCOL
        Act profile{Act::KEEP};    // CAMERA_PROFILE_MISMATCH
        Act moved{Act::KEEP};      // CAMERA_MOVED
        Act light{Act::KEEP};      // GROW_LIGHT_MISMATCH
        std::string missing;       // not empty: latch the water level fault, names the sensors
    };

    /// New preset, integration switched on, or the operator asked: check as soon as possible
    void restart(uint32_t now);
    /// Is it time for a request? Call regularly, it also tracks how long the lamp has been on.
    bool due(uint32_t now, Lamp lamp);
    void requested(uint32_t now);
    /// `watch_sensors`: the active preset has the water level sensors
    Decision onAnswer(const CameraAnswer &a, bool watch_sensors, uint32_t now);

    const CameraAnswer &last() const { return last_; }
    bool has_answer() const { return has_answer_; }

    static constexpr uint32_t INTERVAL_OK_MS = 30 * 60 * 1000;
    static constexpr uint32_t INTERVAL_PROBLEM_MS = 5 * 60 * 1000;
    static constexpr uint32_t INTERVAL_CONFIRM_MS = 60 * 1000;   // look again before an alert
    static constexpr uint32_t LAMP_WARMUP_MS = 5 * 60 * 1000;
    static constexpr uint8_t CONFIRM = 2;                        // same finding this often in a row = alert
    static constexpr uint8_t OFFLINE_AFTER = 3;
    static constexpr int LUMA_DARK = 12;                         // LUMA_DARK of the camera node

private:
    bool force_{true};
    bool scheduled_{false};
    uint32_t base_ms_{0};      // last request or answer
    uint32_t wait_ms_{0};      // from base_ms_
    Lamp lamp_{Lamp::UNKNOWN};
    uint32_t lamp_since_{0};
    bool lamp_warm_{false};
    uint8_t no_answer_{0}, moved_{0}, missing_{0}, dark_{0};
    bool has_answer_{false};
    CameraAnswer last_;
};

}  // namespace plantos_controller
