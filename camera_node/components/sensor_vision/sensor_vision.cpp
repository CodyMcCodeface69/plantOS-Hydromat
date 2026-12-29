#include "sensor_vision.h"
#include "esphome/core/hal.h"
#include "esphome/core/helpers.h"
#include "esphome/core/log.h"
#include <algorithm>
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <esp_heap_caps.h>
#include <esp_jpg_decode.h>
#include <esp_timer.h>

namespace sensor_vision {

using esphome::millis;
using esphome::esp32_camera::CameraImage;

static const char *const TAG = "sensor_vision";

static constexpr uint32_t FRAME_TIMEOUT_MS = 2500;
static constexpr int FRAME_TRIES = 2;             // a broken JPEG gets one more chance
static constexpr uint32_t ANSWER_TIMEOUT_MS = 9000;  // above FRAME_TRIES * FRAME_TIMEOUT_MS + settling + decoding
static constexpr uint32_t SESSION_TIMEOUT_MS = 15 * 60 * 1000;
// Until the sensor shows new settings; automatic exposure needs longer to find its value
static constexpr uint32_t SETTLE_FIXED_MS = 500;
static constexpr uint32_t SETTLE_AUTO_MS = 1500;

namespace {
struct Lock {
  explicit Lock(SemaphoreHandle_t m) : m_(m) { xSemaphoreTake(m_, portMAX_DELAY); }
  ~Lock() { xSemaphoreGive(m_); }
  Lock(const Lock &) = delete;
  Lock &operator=(const Lock &) = delete;
  SemaphoreHandle_t m_;
};

template<typename T> T *psram_alloc(size_t count) {
  return static_cast<T *>(heap_caps_calloc(count, sizeof(T), MALLOC_CAP_SPIRAM | MALLOC_CAP_8BIT));
}

uint32_t frame_ms(const camera_fb_t *fb) {
  return (uint32_t) ((uint64_t) fb->timestamp.tv_sec * 1000 + fb->timestamp.tv_usec / 1000);
}

struct DecodeJob {
  const uint8_t *jpg;
  size_t len;
  uint8_t *out;
  bool size_ok;
};

size_t jpg_read(void *arg, size_t index, uint8_t *buf, size_t len) {
  auto *d = static_cast<DecodeJob *>(arg);
  if (index >= d->len) return 0;
  if (len > d->len - index) len = d->len - index;
  if (buf != nullptr) memcpy(buf, d->jpg + index, len);
  return len;
}

// Called with data == nullptr at the start (w, h = picture size) and at the end
bool jpg_write(void *arg, uint16_t x, uint16_t y, uint16_t w, uint16_t h, uint8_t *data) {
  auto *d = static_cast<DecodeJob *>(arg);
  if (data == nullptr) {
    if (x == 0 && y == 0) d->size_ok = w == IMG_W && h == IMG_H;
    return d->size_ok;
  }
  if (!d->size_ok || x + w > IMG_W || y + h > IMG_H) return false;
  for (int j = 0; j < h; j++) {
    uint8_t *out = d->out + (y + j) * IMG_W + x;
    for (int i = 0; i < w; i++, data += 3) out[i] = (77 * data[0] + 150 * data[1] + 29 * data[2]) >> 8;
  }
  return true;
}
}  // namespace

void SensorVision::setup() {
  this->mutex_ = xSemaphoreCreateMutex();
  this->frame_ready_ = xSemaphoreCreateBinary();
  this->answer_ready_ = xSemaphoreCreateBinary();
  this->img_ = psram_alloc<uint8_t>(IMG_SIZE);
  this->thumb_ = psram_alloc<uint8_t>(THUMB_SIZE);
  this->ref_thumbs_ = psram_alloc<Thumb>(PROFILE_COUNT);
  this->ws_.mask = psram_alloc<uint8_t>(IMG_SIZE);
  this->ws_.stack = psram_alloc<uint32_t>(IMG_SIZE);
  if (!this->mutex_ || !this->frame_ready_ || !this->answer_ready_ || !this->img_ || !this->thumb_ ||
      !this->ref_thumbs_ || !this->ws_.mask || !this->ws_.stack) {
    ESP_LOGE(TAG, "Not enough memory");
    this->mark_failed();
    return;
  }
  this->load_();

  // The decoder reports broken pictures from the worker task; they are counted in camera_errors instead
  esp_log_level_set("esp_jpg_decode", ESP_LOG_NONE);
  this->camera_->add_image_callback([this](std::shared_ptr<CameraImage> image) { this->on_image_(image); });
  if (xTaskCreate(worker_task_, "vision", 8192, this, 2, &this->worker_) != pdPASS) {
    ESP_LOGE(TAG, "Worker task not started");
    this->mark_failed();
    return;
  }
  this->base_->init();
  this->base_->add_handler(this);
}

void SensorVision::load_() {
  for (uint8_t i = 0; i < PROFILE_COUNT; i++) {
    char key[24];
    snprintf(key, sizeof(key), "vision_thumb_%u", i);
    this->pref_thumbs_[i] = esphome::global_preferences->make_preference<Thumb>(esphome::fnv1_hash(key));
  }
  this->pref_store_ = esphome::global_preferences->make_preference<Store>(esphome::fnv1_hash("vision_store"));

  Store s{};
  if (!this->pref_store_.load(&s) || s.version != STORE_VERSION || s.active >= PROFILE_COUNT) {
    ESP_LOGW(TAG, "No stored profiles, starting uncalibrated");
    s = Store{};
    s.version = STORE_VERSION;
    s.active = HAUPT;
    for (uint8_t i = 0; i < PROFILE_COUNT; i++) s.profiles[i] = emptyProfile(i);
    this->save_pending_ = true;
  }
  for (uint8_t i = 0; i < PROFILE_COUNT; i++) {
    Profile &p = s.profiles[i];
    const bool thumb_ok = p.calib == Calib::NONE || this->pref_thumbs_[i].load(&this->ref_thumbs_[i]);
    if (!profileValid(p) || !thumb_ok) {
      ESP_LOGE(TAG, "Stored profile %s is damaged, it needs a new calibration", profileName(i));
      p = emptyProfile(i);
      this->save_pending_ = true;
    }
  }
  this->store_ = s;
  this->cam_pending_ = true;
}

void SensorVision::save_() {
  bool ok = true;
  {
    Lock lock(this->mutex_);  // save() only copies to RAM, sync() below writes the flash
    const uint8_t thumbs = this->save_thumbs_.exchange(0);
    for (uint8_t i = 0; i < PROFILE_COUNT; i++)
      if (thumbs & (1u << i)) ok &= this->pref_thumbs_[i].save(&this->ref_thumbs_[i]);
    ok &= this->pref_store_.save(&this->store_);
  }
  ok &= esphome::global_preferences->sync();
  if (!ok) ESP_LOGE(TAG, "Saving the profiles failed");
}

// The sensor is only talked to from loop(), so there is never more than one user of its bus
void SensorVision::apply_cam_(const CamSettings &c) {
  sensor_t *s = esp_camera_sensor_get();
  if (s == nullptr) return;
  int err = 0;
  err |= s->set_vflip(s, c.vflip);
  err |= s->set_hmirror(s, c.hmirror);
  err |= s->set_wb_mode(s, c.wb_mode);
  err |= s->set_exposure_ctrl(s, c.auto_exposure);
  err |= s->set_gain_ctrl(s, c.auto_gain);
  if (!c.auto_exposure) err |= s->set_aec_value(s, c.exposure);
  if (!c.auto_gain) err |= s->set_agc_gain(s, c.gain);
  if (err) {
    ESP_LOGE(TAG, "The camera did not take all settings");
  } else {
    ESP_LOGI(TAG, "Camera settings: exposure %s %u, gain %s %u, white balance %u", c.auto_exposure ? "auto" : "fixed",
             c.exposure, c.auto_gain ? "auto" : "fixed", c.gain, c.wb_mode);
  }
}

void SensorVision::request_cam_() {
  const CamSettings &c = this->session_.active ? this->session_.cam : this->store_.profiles[this->store_.active].cam;
  // Set here already: a picture requested right after this must wait for the new settings
  this->settled_ms_ = (uint32_t) (esp_timer_get_time() / 1000) + (c.auto_exposure || c.auto_gain ? SETTLE_AUTO_MS : SETTLE_FIXED_MS);
  this->cam_pending_ = true;
}

void SensorVision::end_session_() {
  this->session_ = Session{};
  this->runtime_reset_ = true;
  this->request_cam_();
}

void SensorVision::loop() {
  // Asked again on every pass: esp32_camera drops single requests with each picture it delivers
  if (this->want_frame_) this->camera_->request_image(esphome::esp32_camera::IDLE);

  if (this->save_pending_.exchange(false)) this->save_();

  bool session;
  {
    Lock lock(this->mutex_);
    if (this->session_.active && millis() - this->session_.last_use_ms > SESSION_TIMEOUT_MS) {
      ESP_LOGW(TAG, "Calibration page idle for 15 min, back to profile %s", profileName(this->store_.active));
      this->end_session_();
    }
    session = this->session_.active;
  }
  if (this->cam_pending_.exchange(false)) {
    CamSettings c;
    {
      Lock lock(this->mutex_);
      c = session ? this->session_.cam : this->store_.profiles[this->store_.active].cam;
    }
    this->apply_cam_(c);
  }
  if (session && millis() - this->last_live_ms_ > 1000) {
    this->last_live_ms_ = millis();
    sensor_t *s = esp_camera_sensor_get();
    if (s != nullptr) {
      const int a = s->get_reg(s, 0x3500, 0xFF), b = s->get_reg(s, 0x3501, 0xFF), c = s->get_reg(s, 0x3502, 0xFF);
      const int d = s->get_reg(s, 0x350A, 0xFF), e = s->get_reg(s, 0x350B, 0xFF);
      if (a >= 0 && b >= 0 && c >= 0) this->live_exposure_ = (a & 0x0F) << 12 | b << 4 | c >> 4;
      if (d >= 0 && e >= 0) this->live_gain_ = (((d & 0x03) << 8 | e) + 8) / 16;  // same steps as set_agc_gain
    }
  }

  if (this->log_pending_.exchange(false)) {
    char line[sizeof(this->log_line_)];
    {
      Lock lock(this->mutex_);
      memcpy(line, this->log_line_, sizeof(line));
    }
    ESP_LOGI(TAG, "%s", line);
  }
}

void SensorVision::dump_config() {
  ESP_LOGCONFIG(TAG, "Sensor vision (protocol %d):", PROTO);
  static const char *const CALIB[] = {"none", "calibrated", "confirmed"};
  Lock lock(this->mutex_);
  for (uint8_t i = 0; i < PROFILE_COUNT; i++)
    ESP_LOGCONFIG(TAG, "  Profile %s: %s%s", profileName(i), CALIB[(int) this->store_.profiles[i].calib],
                  i == this->store_.active ? " (active)" : "");
}

// ---- main loop: picture handover ----

void SensorVision::on_image_(const std::shared_ptr<CameraImage> &image) {
  if (!this->want_frame_) return;
  // esp32_camera may deliver a picture that waited in its queue for seconds
  if ((int32_t) (frame_ms(image->get_raw_buffer()) - this->want_since_ms_) < 0) return;
  {
    // Under the lock: a picture stored after the worker gave up would block the camera
    Lock lock(this->mutex_);
    if (!this->want_frame_) return;
    this->frame_ = image;
    this->want_frame_ = false;
  }
  xSemaphoreGive(this->frame_ready_);
}

// ---- worker task (no logging, no NVS here) ----

void SensorVision::worker_task_(void *arg) {
  auto *self = static_cast<SensorVision *>(arg);
  while (true) {
    ulTaskNotifyTake(pdTRUE, portMAX_DELAY);
    Job job;
    {
      Lock lock(self->mutex_);
      job = self->job_;
    }
    self->work_(job);
  }
}

bool SensorVision::decode_(const uint8_t *jpg, size_t len) {
  DecodeJob d{jpg, len, this->img_, false};
  // Half size: 640x480 -> 320x240
  return esp_jpg_decode(len, JPG_SCALE_2X, jpg_read, jpg_write, &d) == ESP_OK && d.size_ok;
}

bool SensorVision::take_picture_(uint32_t *age_ms) {
  for (int i = 0; i < FRAME_TRIES; i++) {
    xSemaphoreTake(this->frame_ready_, 0);  // drop a leftover signal
    const uint32_t now = (uint32_t) (esp_timer_get_time() / 1000);
    const int32_t settling = std::max<int32_t>(0, (int32_t) (this->settled_ms_ - now));
    this->want_since_ms_ = now + settling;
    this->want_frame_ = true;
    const bool got = xSemaphoreTake(this->frame_ready_, pdMS_TO_TICKS(settling + FRAME_TIMEOUT_MS)) == pdTRUE;
    std::shared_ptr<CameraImage> image;
    {
      Lock lock(this->mutex_);
      this->want_frame_ = false;
      image.swap(this->frame_);
    }
    if (got && image && this->decode_(image->get_data_buffer(), image->get_data_length())) {
      *age_ms = (uint32_t) (esp_timer_get_time() / 1000) - frame_ms(image->get_raw_buffer());
      return true;
    }
  }
  this->camera_errors_++;
  return false;
}

size_t SensorVision::work_check_(const Job &job, bool ok, uint32_t age_ms, char *buf, size_t size, char *line,
                                 size_t line_size) {
  if (ok) makeThumb(this->img_, this->thumb_);
  if (this->runtime_reset_.exchange(false)) this->runtime_ = RuntimeState{};
  const uint32_t now = this->clock_->now().is_valid() ? (uint32_t) this->clock_->timestamp_now() : 0;
  CheckResult r;
  {
    Lock lock(this->mutex_);
    const uint8_t active = this->store_.active;
    r = runCheck(this->store_.profiles[active],
                 {active, job.expect, this->session_.active, ok ? this->img_ : nullptr, this->thumb_,
                  this->ref_thumbs_[active].px},
                 this->runtime_, this->ws_);
  }
  if (r.profile_changed) this->save_pending_ = true;
  this->checks_++;
  snprintf(line, line_size, "check expect=%s: %s, scene %.2f, luma %.0f", profileName(r.expect),
           r.error == Error::NONE ? "ok" : errorName(r.error), r.scene, r.luma);
  return formatCheck(r, now, age_ms, buf, size);
}

void SensorVision::work_(const Job &job) {
  uint32_t age_ms = 0;
  const bool ok = this->take_picture_(&age_ms);
  char buf[1024];
  char line[sizeof(this->log_line_)]{};
  size_t len = 0;

  if (job.kind == JobKind::CHECK) {
    len = this->work_check_(job, ok, age_ms, buf, sizeof(buf), line, sizeof(line));
  } else if (job.kind != JobKind::MEASURE) {
    len = this->work_calibration_(job, ok, buf, sizeof(buf));
    // TRY runs every few seconds while the page is open
    if (job.kind != JobKind::TRY) snprintf(line, sizeof(line), "calibration: %.120s", buf);
  } else if (ok) {
    const uint8_t thr = job.threshold < 0 ? otsuThreshold(this->img_, job.roi) : (uint8_t) job.threshold;
    const RoiMetrics m = measureRoi(this->img_, job.roi, thr, this->ws_);
    len = snprintf(buf, sizeof(buf),
                   "{\"proto\":%d,\"error\":null,\"age_ms\":%" PRIu32 ",\"threshold\":%u,\"fill\":%.3f,\"cx\":%.1f,"
                   "\"cy\":%.1f,\"bw\":%d,\"bh\":%d,\"mean\":%.1f,\"luma\":%.1f,\"sharpness\":%.2f}",
                   PROTO, age_ms, thr, m.fill, m.cx, m.cy, m.bw, m.bh, m.mean,
                   meanLuma(this->img_, Roi{0, 0, IMG_W, IMG_H}), sharpness(this->img_));
  } else {
    len = snprintf(buf, sizeof(buf), "{\"proto\":%d,\"error\":\"camera_error\"}", PROTO);
  }

  {
    Lock lock(this->mutex_);
    this->answer_.assign(buf, len);
    this->answer_seq_ = job.seq;
    if (line[0] != 0) {
      memcpy(this->log_line_, line, sizeof(line));
      this->log_pending_ = true;
    }
  }
  xSemaphoreGive(this->answer_ready_);
}

// ---- HTTP task ----

bool SensorVision::canHandle(AsyncWebServerRequest *request) {
  const std::string url = request->url();
  if (request->method() == HTTP_POST) return url.rfind("/api/", 0) == 0;
  if (request->method() != HTTP_GET) return false;
  return url == "/" || url == "/check" || url == "/measure" || url == "/status" || url == "/api/state";
}

void SensorVision::handleRequest(AsyncWebServerRequest *request) {
  const std::string url = request->url();
  if (request->method() == HTTP_POST) {
    this->handle_api_post_(request, url.substr(5));
  } else if (url == "/") {
    this->handle_page_(request);
  } else if (url == "/api/state") {
    this->handle_api_state_(request);
  } else if (url == "/check") {
    this->handle_check_(request);
  } else if (url == "/measure") {
    this->handle_measure_(request);
  } else {
    this->handle_status_(request);
  }
}

// The HTTP server is one task, so there is never more than one request at a time
bool SensorVision::run_job_(Job job, std::string *answer) {
  job.seq = ++this->next_seq_;
  {
    Lock lock(this->mutex_);
    this->job_ = job;
  }
  xTaskNotifyGive(this->worker_);
  const uint32_t start = millis();
  while (true) {
    const uint32_t waited = millis() - start;
    if (waited >= ANSWER_TIMEOUT_MS) return false;
    if (xSemaphoreTake(this->answer_ready_, pdMS_TO_TICKS(ANSWER_TIMEOUT_MS - waited)) != pdTRUE) return false;
    Lock lock(this->mutex_);
    if (this->answer_seq_ == job.seq) {  // otherwise a late answer to an older request
      *answer = this->answer_;
      return !answer->empty();
    }
  }
}

void send_json(AsyncWebServerRequest *request, int code, const char *json) {
  AsyncWebServerResponse *response = request->beginResponse(code, "application/json", json);
  // ESPHome 2025.4 passes a dangling string as the status of codes like 400, so set it again
  httpd_resp_set_status(*request, code == 200   ? "200 OK"
                                   : code == 400 ? "400 Bad Request"
                                   : code == 403 ? "403 Forbidden"
                                   : code == 409 ? "409 Conflict"
                                                 : "503 Service Unavailable");
  response->addHeader("Cache-Control", "no-store");
  request->send(response);
}

static void send_bad_request(AsyncWebServerRequest *request) {
  send_json(request, 400, "{\"proto\":1,\"error\":\"bad_request\"}");
}
static_assert(PROTO == 1, "update send_bad_request and docs/camera-protocol.md");

bool parse_roi(const std::string &text, Roi *out) {
  int x, y, w, h;
  char rest;
  if (sscanf(text.c_str(), "%d,%d,%d,%d%c", &x, &y, &w, &h, &rest) != 4) return false;
  // Range first: the values are narrowed to 16 bits
  if (x < 0 || y < 0 || w <= 0 || h <= 0 || x >= IMG_W || y >= IMG_H || w > IMG_W || h > IMG_H) return false;
  *out = Roi{(int16_t) x, (int16_t) y, (int16_t) w, (int16_t) h};
  return roiValid(*out);
}

void SensorVision::handle_check_(AsyncWebServerRequest *request) {
  Job job{};
  job.kind = JobKind::CHECK;
  job.expect = profileIndex(request->arg("expect").c_str());
  if (job.expect >= PROFILE_COUNT) {
    send_bad_request(request);
    return;
  }
  if (job.kind == JobKind::CHECK) this->last_expect_ = job.expect;
  std::string answer;
  if (this->run_job_(job, &answer)) {
    send_json(request, 200, answer.c_str());
  } else {
    send_json(request, 503, "{\"proto\":1,\"error\":\"camera_error\"}");
  }
}

void SensorVision::handle_measure_(AsyncWebServerRequest *request) {
  Job job{};
  job.kind = JobKind::MEASURE;
  job.threshold = -1;
  bool ok = parse_roi(request->arg("roi"), &job.roi);
  const std::string thr = request->arg("thr");
  char rest;
  if (ok && !thr.empty()) ok = sscanf(thr.c_str(), "%d%c", &job.threshold, &rest) == 1 && job.threshold >= 0 && job.threshold <= 255;
  if (!ok) {
    send_bad_request(request);
    return;
  }
  std::string answer;
  if (this->run_job_(job, &answer)) {
    send_json(request, 200, answer.c_str());
  } else {
    send_json(request, 503, "{\"proto\":1,\"error\":\"camera_error\"}");
  }
}

void SensorVision::handle_status_(AsyncWebServerRequest *request) {
  static const char *const CALIB[] = {"none", "calibrated", "confirmed"};
  char buf[640];
  int n;
  {
    Lock lock(this->mutex_);
    n = snprintf(buf, sizeof(buf),
                 "{\"proto\":%d,\"active\":\"%s\",\"uptime_s\":%" PRIu32 ",\"checks\":%" PRIu32
                 ",\"camera_errors\":%" PRIu32 ",\"heap\":%u,\"worker_stack_free\":%u,\"profiles\":{",
                 PROTO, profileName(this->store_.active), (uint32_t) (esp_timer_get_time() / 1000000),
                 this->checks_.load(), this->camera_errors_.load(),
                 (unsigned) heap_caps_get_free_size(MALLOC_CAP_INTERNAL),
                 (unsigned) uxTaskGetStackHighWaterMark(this->worker_));
    for (uint8_t i = 0; i < PROFILE_COUNT; i++) {
      const Profile &p = this->store_.profiles[i];
      n += snprintf(buf + n, sizeof(buf) - n,
                    "%s\"%s\":{\"calib\":\"%s\",\"moved\":%s,\"calibrated_at\":%" PRIu32 ",\"confirmed_at\":%" PRIu32 "}",
                    i ? "," : "", profileName(i), CALIB[(int) p.calib], p.moved ? "true" : "false", p.calibrated_at,
                    p.confirmed_at);
    }
    snprintf(buf + n, sizeof(buf) - n, "}}");
  }
  send_json(request, 200, buf);
}

}  // namespace sensor_vision
