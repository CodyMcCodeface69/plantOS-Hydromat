#pragma once
// Device part of the camera check. Three contexts work together:
//   HTTP task    takes a request, starts the worker and waits for the answer
//   main loop    asks esp32_camera for pictures and hands them over; NVS and logging happen only here
//   worker task  decodes the JPEG and runs the check (too slow for loop(), too much stack for the HTTP task)
#include "calibration.h"
#include "esphome/components/esp32_camera/esp32_camera.h"
#include "esphome/components/time/real_time_clock.h"
#include "esphome/components/web_server_base/web_server_base.h"
#include "esphome/core/component.h"
#include "esphome/core/preferences.h"
#include <atomic>
#include <freertos/FreeRTOS.h>
#include <freertos/semphr.h>
#include <freertos/task.h>
#include <memory>
#include <string>

namespace sensor_vision {

class SensorVision : public esphome::Component, public AsyncWebHandler {
 public:
  SensorVision(esphome::web_server_base::WebServerBase *base, esphome::esp32_camera::ESP32Camera *camera,
               esphome::time::RealTimeClock *clock)
      : base_(base), camera_(camera), clock_(clock) {}

  void set_page(const uint8_t *data, size_t size) {
    page_ = data;
    page_size_ = size;
  }

  void setup() override;
  void loop() override;
  void dump_config() override;
  // After the camera and WiFi, but before ESPHome's own web_server (WIFI - 1, comes along with
  // web_server_idf): the first handler that takes a URL wins, and / is the calibration page.
  float get_setup_priority() const override { return esphome::setup_priority::WIFI - 0.5f; }

  bool canHandle(AsyncWebServerRequest *request) override;
  void handleRequest(AsyncWebServerRequest *request) override;

 protected:
  // NVS records. A changed layout needs a new STORE_VERSION (old data is then ignored = not calibrated).
  static constexpr uint32_t STORE_VERSION = 2;
  struct Store {
    uint32_t version;
    uint8_t active;
    Profile profiles[PROFILE_COUNT];
  };
  struct Thumb {
    uint8_t px[THUMB_SIZE];
  };
  enum class JobKind : uint8_t { CHECK, MEASURE, FIND, LIGHT, SAVE, TRY, ACTIVATE };
  struct Job {
    uint32_t seq;
    JobKind kind;
    uint8_t expect;   // CHECK
    Roi roi;          // MEASURE, LIGHT
    int threshold;    // MEASURE, < 0 = automatic
    bool lamp_on;     // LIGHT
    uint8_t wanted;   // FIND
    Boxes boxes;      // SAVE
  };
  // A calibration or profile change in progress. Not stored: after a reboot the old profile is active.
  struct Session {
    bool active;
    uint8_t target;
    CamSettings cam;
    LightSamples light;
    Roi light_roi;
    uint32_t last_use_ms;
  };

  void load_();
  void apply_cam_(const CamSettings &c);
  void request_cam_();  // with mutex_ held
  void end_session_();  // with mutex_ held
  void save_();
  void on_image_(const std::shared_ptr<esphome::esp32_camera::CameraImage> &image);
  static void worker_task_(void *arg);
  void work_(const Job &job);
  size_t work_check_(const Job &job, bool ok, uint32_t age_ms, char *buf, size_t size, char *line, size_t line_size);
  size_t work_calibration_(const Job &job, bool ok, char *buf, size_t size);
  bool take_picture_(uint32_t *age_ms);
  bool decode_(const uint8_t *jpg, size_t len);

  bool run_job_(Job job, std::string *answer);
  void handle_check_(AsyncWebServerRequest *request);
  void handle_measure_(AsyncWebServerRequest *request);
  void handle_status_(AsyncWebServerRequest *request);
  // calibration_api.cpp
  void handle_page_(AsyncWebServerRequest *request);
  void handle_api_state_(AsyncWebServerRequest *request);
  void handle_api_post_(AsyncWebServerRequest *request, const std::string &action);

  esphome::web_server_base::WebServerBase *base_;
  esphome::esp32_camera::ESP32Camera *camera_;
  esphome::time::RealTimeClock *clock_;

  // Guards store_, session_, job_, answer_, frame_, ref_thumbs_ and log_line_
  SemaphoreHandle_t mutex_{nullptr};
  Store store_{};
  Session session_{};
  Job job_{};
  std::string answer_;
  uint32_t answer_seq_{0};
  uint32_t next_seq_{0};  // HTTP task only
  std::shared_ptr<esphome::esp32_camera::CameraImage> frame_;
  char log_line_[160]{};

  SemaphoreHandle_t frame_ready_{nullptr};
  SemaphoreHandle_t answer_ready_{nullptr};
  TaskHandle_t worker_{nullptr};
  std::atomic<bool> want_frame_{false};
  std::atomic<uint32_t> want_since_ms_{0};  // only pictures taken after this count
  std::atomic<bool> log_pending_{false};
  std::atomic<bool> save_pending_{false};
  std::atomic<uint8_t> save_thumbs_{0};      // bit per profile
  std::atomic<bool> runtime_reset_{false};   // the worker has to forget runtime_
  std::atomic<bool> cam_pending_{false};     // loop() has to send the settings to the sensor
  std::atomic<uint32_t> settled_ms_{0};      // pictures before this still show the old settings
  std::atomic<uint8_t> last_expect_{PROFILE_COUNT};
  std::atomic<int> live_exposure_{-1};       // what the sensor uses now (read while a session is open)
  std::atomic<int> live_gain_{-1};
  uint32_t last_live_ms_{0};
  std::atomic<uint32_t> checks_{0};
  std::atomic<uint32_t> camera_errors_{0};

  const uint8_t *page_{nullptr};
  size_t page_size_{0};

  // Worker task only (ref_thumbs_: see mutex_); big buffers in PSRAM
  uint8_t *img_{nullptr};
  uint8_t *thumb_{nullptr};
  Thumb *ref_thumbs_{nullptr};  // PROFILE_COUNT entries
  Workspace ws_{nullptr, nullptr};
  RuntimeState runtime_;

  esphome::ESPPreferenceObject pref_store_;
  esphome::ESPPreferenceObject pref_thumbs_[PROFILE_COUNT];
};

void send_json(AsyncWebServerRequest *request, int code, const char *json);
bool parse_roi(const std::string &text, Roi *out);

}  // namespace sensor_vision
