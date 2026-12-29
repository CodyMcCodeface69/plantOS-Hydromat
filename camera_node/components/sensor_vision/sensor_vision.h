#pragma once
// Device part of the camera check. Three contexts work together:
//   HTTP task    takes a request, starts the worker and waits for the answer
//   main loop    asks esp32_camera for pictures and hands them over; NVS and logging happen only here
//   worker task  decodes the JPEG and runs the check (too slow for loop(), too much stack for the HTTP task)
#include "check_logic.h"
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

  void setup() override;
  void loop() override;
  void dump_config() override;
  // After the camera and WiFi, like the other web_server_base handlers
  float get_setup_priority() const override { return esphome::setup_priority::WIFI - 1.0f; }

  bool canHandle(AsyncWebServerRequest *request) override;
  void handleRequest(AsyncWebServerRequest *request) override;

 protected:
  // NVS records. A changed layout needs a new STORE_VERSION (old data is then ignored = not calibrated).
  static constexpr uint32_t STORE_VERSION = 1;
  struct Store {
    uint32_t version;
    uint8_t active;
    Profile profiles[PROFILE_COUNT];
  };
  struct Thumb {
    uint8_t px[THUMB_SIZE];
  };
  struct Job {
    uint32_t seq;
    bool measure;     // true = /measure, false = /check
    uint8_t expect;
    Roi roi;
    int threshold;    // < 0 = automatic
  };

  void load_();
  void save_();
  void on_image_(const std::shared_ptr<esphome::esp32_camera::CameraImage> &image);
  static void worker_task_(void *arg);
  void work_(const Job &job);
  bool take_picture_(uint32_t *age_ms);
  bool decode_(const uint8_t *jpg, size_t len);

  bool run_job_(Job job, std::string *answer);
  void handle_check_(AsyncWebServerRequest *request);
  void handle_measure_(AsyncWebServerRequest *request);
  void handle_status_(AsyncWebServerRequest *request);

  esphome::web_server_base::WebServerBase *base_;
  esphome::esp32_camera::ESP32Camera *camera_;
  esphome::time::RealTimeClock *clock_;

  // Guards store_, job_, answer_, frame_ and log_line_
  SemaphoreHandle_t mutex_{nullptr};
  Store store_{};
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
  std::atomic<uint32_t> checks_{0};
  std::atomic<uint32_t> camera_errors_{0};

  // Worker task only; big buffers in PSRAM
  uint8_t *img_{nullptr};
  uint8_t *thumb_{nullptr};
  Thumb *ref_thumbs_{nullptr};  // PROFILE_COUNT entries
  Workspace ws_{nullptr, nullptr};
  RuntimeState runtime_;

  esphome::ESPPreferenceObject pref_store_;
  esphome::ESPPreferenceObject pref_thumbs_[PROFILE_COUNT];
};

}  // namespace sensor_vision
