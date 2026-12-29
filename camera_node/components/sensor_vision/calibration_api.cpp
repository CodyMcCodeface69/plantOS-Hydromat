// HTTP API of the calibration page (camera_node/ui/calibrate.html). GET /api/state, POST /api/<action>.
// Every POST needs the header X-PlantOS, which a foreign web page cannot send without the camera's consent.
#include "sensor_vision.h"
#include "esphome/core/hal.h"
#include <cinttypes>
#include <cstdio>
#include <cstdlib>
#include <cstring>

namespace sensor_vision {

using esphome::millis;

namespace {
struct Lock {
  explicit Lock(SemaphoreHandle_t m) : m_(m) { xSemaphoreTake(m_, portMAX_DELAY); }
  ~Lock() { xSemaphoreGive(m_); }
  Lock(const Lock &) = delete;
  Lock &operator=(const Lock &) = delete;
  SemaphoreHandle_t m_;
};

const char *const CALIB[] = {"none", "calibrated", "confirmed"};
const char *const SENSOR_KEYS[SENSOR_COUNT] = {"high", "low", "empty"};

size_t fail(char *buf, size_t size, const char *reason) {
  return snprintf(buf, size, "{\"ok\":false,\"error\":\"%s\"}", reason);
}

void add_cam(std::string &out, const CamSettings &c) {
  char b[160];
  snprintf(b, sizeof(b),
           "{\"auto_exposure\":%u,\"auto_gain\":%u,\"exposure\":%u,\"gain\":%u,\"wb\":%u,\"vflip\":%u,\"hmirror\":%u}",
           c.auto_exposure, c.auto_gain, c.exposure, c.gain, c.wb_mode, c.vflip, c.hmirror);
  out += b;
}

void add_roi(std::string &out, const Roi &r) {
  char b[40];
  snprintf(b, sizeof(b), "[%d,%d,%d,%d]", r.x, r.y, r.w, r.h);
  out += b;
}

/// Unsigned number in range, or false. Missing argument: *out stays as it is.
bool number_arg(AsyncWebServerRequest *request, const char *name, unsigned max, unsigned *out) {
  const std::string v = request->arg(name);
  if (v.empty()) return true;
  unsigned n;
  char rest;
  if (v[0] == '-' || v.size() > 6 || sscanf(v.c_str(), "%u%c", &n, &rest) != 1 || n > max) return false;
  *out = n;
  return true;
}
}  // namespace

// ---- worker task ----

size_t SensorVision::work_calibration_(const Job &job, bool ok, char *buf, size_t size) {
  if (!ok) return fail(buf, size, "camera_error");
  Session session;
  Profile profile;
  {
    Lock lock(this->mutex_);
    session = this->session_;
    profile = this->store_.profiles[session.target];
  }
  if (!session.active) return fail(buf, size, "no_session");
  const uint8_t target = session.target;
  // ref_thumbs_ is written only by this task, so reading it needs no lock here
  const uint8_t *ref = this->ref_thumbs_[target].px;

  switch (job.kind) {
    case JobKind::FIND: {
      Candidate c[MAX_CANDIDATES];
      const size_t n = findSensors(this->img_, job.wanted, this->ws_, c);
      size_t len = snprintf(buf, size, "{\"ok\":true,\"candidates\":[");
      for (size_t i = 0; i < n; i++)
        len += snprintf(buf + len, size - len, "%s{\"roi\":[%d,%d,%d,%d],\"score\":%.2f,\"sensor\":%d}", i ? "," : "",
                        c[i].roi.x, c[i].roi.y, c[i].roi.w, c[i].roi.h, c[i].score, c[i].sensor);
      return len + snprintf(buf + len, size - len, "]}");
    }

    case JobKind::LIGHT: {
      const float v = meanLuma(this->img_, job.roi);
      Lock lock(this->mutex_);
      Session &s = this->session_;
      if (memcmp(&s.light_roi, &job.roi, sizeof(Roi)) != 0) s.light = LightSamples{};  // samples of another box
      s.light_roi = job.roi;
      (job.lamp_on ? s.light.on : s.light.off) = v;
      return snprintf(buf, size, "{\"ok\":true,\"value\":%.1f}", v);
    }

    case JobKind::SAVE: {
      LightSamples light = session.light;
      if (job.boxes.has_light && memcmp(&session.light_roi, &job.boxes.light, sizeof(Roi)) != 0) light = LightSamples{};
      const uint32_t now = this->clock_->now().is_valid() ? (uint32_t) this->clock_->timestamp_now() : 0;
      Profile built;
      const char *error = buildProfile(this->img_, job.boxes, light, session.cam, now, this->ws_, &built);
      if (error != nullptr) return fail(buf, size, error);
      {
        Lock lock(this->mutex_);
        makeThumb(this->img_, this->ref_thumbs_[target].px);
        this->store_.profiles[target] = built;
      }
      this->save_thumbs_ |= 1u << target;
      this->save_pending_ = true;
      return snprintf(buf, size, "{\"ok\":true,\"light_off_measured\":%s}", light.off >= 0 ? "true" : "false");
    }

    case JobKind::TRY:
    case JobKind::ACTIVATE: {
      if (profile.calib == Calib::NONE) return fail(buf, size, "not_calibrated");
      CheckResult r;
      const int frames = job.kind == JobKind::ACTIVATE ? ACTIVATE_FRAMES : 1;
      bool good = true;
      for (int i = 0; i < frames && good; i++) {
        uint32_t age;
        if (i > 0 && !this->take_picture_(&age)) return fail(buf, size, "camera_error");
        makeThumb(this->img_, this->thumb_);
        r = tryProfile(profile, target, this->img_, this->thumb_, ref, this->ws_);
        good = allGood(profile, r);
      }
      bool activated = false;
      if (good && job.kind == JobKind::ACTIVATE) {
        const uint32_t now = this->clock_->now().is_valid() ? (uint32_t) this->clock_->timestamp_now() : 0;
        Lock lock(this->mutex_);
        // The session may have ended meanwhile (cancel is impossible, but the idle timeout is not)
        if (!this->session_.active || this->session_.target != target) return fail(buf, size, "no_session");
        Profile &p = this->store_.profiles[target];
        p.calib = Calib::CONFIRMED;
        p.moved = 0;
        p.confirmed_at = now;
        this->store_.active = target;
        this->end_session_();
        this->save_pending_ = true;
        activated = true;
      }
      static const char *const STATES[] = {"none", "ok", "missing", "slipped", "unclear"};
      size_t len = snprintf(buf, size,
                            "{\"ok\":true,\"good\":%s,\"activated\":%s,\"error\":\"%s\",\"scene\":%.2f,\"luma\":%.0f,"
                            "\"light\":%s,\"sensors\":{",
                            good ? "true" : "false", activated ? "true" : "false", errorName(r.error), r.scene, r.luma,
                            !r.light_known ? "null" : r.light_on ? "true" : "false");
      bool first = true;
      for (uint8_t i = 0; i < SENSOR_COUNT; i++) {
        if (!(profile.sensor_mask & (1u << i))) continue;
        const SensorRef &s = profile.sensors[i];
        const RoiMetrics m = measureRoi(this->img_, s.roi, s.threshold, this->ws_);
        len += snprintf(buf + len, size - len, "%s\"%s\":{\"state\":\"%s\",\"area\":%.2f,\"dx\":%.1f,\"dy\":%.1f}",
                        first ? "" : ",", SENSOR_KEYS[i], STATES[(int) judgeSensor(s, m)], m.fill / s.fill,
                        m.cx - s.cx, m.cy - s.cy);
        first = false;
      }
      return len + snprintf(buf + len, size - len, "}}");
    }

    default:
      return fail(buf, size, "bad_request");
  }
}

// ---- HTTP task ----

void SensorVision::handle_page_(AsyncWebServerRequest *request) {
  AsyncWebServerResponse *response = request->beginResponse_P(200, "text/html", this->page_, this->page_size_);
  response->addHeader("Content-Encoding", "gzip");
  response->addHeader("Cache-Control", "no-cache");
  request->send(response);
}

void SensorVision::handle_api_state_(AsyncWebServerRequest *request) {
  Store store;
  Session s;
  {
    Lock lock(this->mutex_);
    store = this->store_;
    s = this->session_;
  }
  std::string out;
  out.reserve(1800);
  char b[200];
  const uint8_t expect = this->last_expect_;
  snprintf(b, sizeof(b), "{\"active\":\"%s\",\"expect\":", profileName(store.active));
  out += b;
  out += expect < PROFILE_COUNT ? std::string("\"") + profileName(expect) + "\"" : "null";
  out += ",\"session\":";
  if (s.active) {
    snprintf(b, sizeof(b),
             "{\"target\":\"%s\",\"live_exposure\":%d,\"live_gain\":%d,\"light_on\":%.1f,\"light_off\":%.1f,\"cam\":",
             profileName(s.target), this->live_exposure_.load(), this->live_gain_.load(), s.light.on, s.light.off);
    out += b;
    add_cam(out, s.cam);
    out += "}";
  } else {
    out += "null";
  }
  out += ",\"profiles\":{";
  for (uint8_t i = 0; i < PROFILE_COUNT; i++) {
    const Profile &p = store.profiles[i];
    snprintf(b, sizeof(b),
             "%s\"%s\":{\"calib\":\"%s\",\"moved\":%s,\"calibrated_at\":%" PRIu32 ",\"confirmed_at\":%" PRIu32
             ",\"mask\":%u,\"boxes\":{",
             i ? "," : "", profileName(i), CALIB[(int) p.calib], p.moved ? "true" : "false", p.calibrated_at,
             p.confirmed_at, p.sensor_mask);
    out += b;
    bool first = true;
    if (p.calib != Calib::NONE) {
      for (uint8_t k = 0; k < SENSOR_COUNT; k++) {
        if (!(p.sensor_mask & (1u << k))) continue;
        out += std::string(first ? "\"" : ",\"") + SENSOR_KEYS[k] + "\":";
        add_roi(out, p.sensors[k].roi);
        first = false;
      }
      if (p.has_light) {
        out += first ? "\"light\":" : ",\"light\":";
        add_roi(out, p.light);
      }
    }
    out += "}}";
  }
  out += "}}";
  send_json(request, 200, out.c_str());
}

void SensorVision::handle_api_post_(AsyncWebServerRequest *request, const std::string &action) {
  static const char *const BAD = "{\"ok\":false,\"error\":\"bad_request\"}";
  if (!request->hasHeader("X-PlantOS")) {
    send_json(request, 403, "{\"ok\":false,\"error\":\"header_missing\"}");
    return;
  }

  if (action == "begin") {
    const uint8_t target = profileIndex(request->arg("profile").c_str());
    if (target >= PROFILE_COUNT) {
      send_json(request, 400, BAD);
      return;
    }
    Lock lock(this->mutex_);
    this->session_ = Session{};
    this->session_.active = true;
    this->session_.target = target;
    this->session_.cam = this->store_.profiles[target].cam;
    this->session_.last_use_ms = millis();
    this->request_cam_();
    send_json(request, 200, "{\"ok\":true}");
    return;
  }

  Session session;
  {
    Lock lock(this->mutex_);
    session = this->session_;
    // The page tries the profile on its own; that alone must not keep a forgotten tab alive
    if (session.active && action != "try") this->session_.last_use_ms = millis();
  }
  if (!session.active) {
    send_json(request, 409, "{\"ok\":false,\"error\":\"no_session\"}");
    return;
  }

  if (action == "cancel") {
    Lock lock(this->mutex_);
    this->end_session_();
    send_json(request, 200, "{\"ok\":true}");
    return;
  }

  if (action == "settings") {
    const CamSettings &o = session.cam;
    unsigned ae = o.auto_exposure, ag = o.auto_gain, ex = o.exposure, ga = o.gain, wb = o.wb_mode, vf = o.vflip,
             hm = o.hmirror;
    if (!number_arg(request, "auto_exposure", 1, &ae) || !number_arg(request, "auto_gain", 1, &ag) ||
        !number_arg(request, "exposure", EXPOSURE_MAX, &ex) || !number_arg(request, "gain", GAIN_MAX, &ga) ||
        !number_arg(request, "wb", 4, &wb) || !number_arg(request, "vflip", 1, &vf) ||
        !number_arg(request, "hmirror", 1, &hm)) {
      send_json(request, 400, BAD);
      return;
    }
    Lock lock(this->mutex_);
    this->session_.cam = CamSettings{(uint8_t) ae, (uint8_t) ag, (uint16_t) ex, (uint8_t) ga, (uint8_t) wb, (uint8_t) vf, (uint8_t) hm};
    this->session_.light = LightSamples{};  // measured with other settings
    this->request_cam_();
    send_json(request, 200, "{\"ok\":true}");
    return;
  }

  Job job{};
  bool valid = true;
  if (action == "find") {
    job.kind = JobKind::FIND;
    unsigned wanted = 3;
    valid = number_arg(request, "count", SENSOR_COUNT, &wanted);
    job.wanted = wanted;
  } else if (action == "light") {
    job.kind = JobKind::LIGHT;
    const std::string lamp = request->arg("lamp");
    job.lamp_on = lamp == "on";
    valid = (lamp == "on" || lamp == "off") && parse_roi(request->arg("roi"), &job.roi);
  } else if (action == "save") {
    job.kind = JobKind::SAVE;
    for (uint8_t i = 0; i < SENSOR_COUNT; i++) {
      const std::string roi = request->arg(SENSOR_KEYS[i]);
      if (roi.empty()) continue;
      job.boxes.sensor_mask |= 1u << i;
      valid = valid && parse_roi(roi, &job.boxes.sensors[i]);
    }
    const std::string light = request->arg("light");
    if (!light.empty()) {
      job.boxes.has_light = true;
      valid = valid && parse_roi(light, &job.boxes.light);
    }
  } else if (action == "try") {
    job.kind = JobKind::TRY;
  } else if (action == "activate") {
    job.kind = JobKind::ACTIVATE;
  } else {
    valid = false;
  }
  if (!valid) {
    send_json(request, 400, BAD);
    return;
  }
  std::string answer;
  if (this->run_job_(job, &answer)) {
    send_json(request, 200, answer.c_str());
  } else {
    send_json(request, 503, "{\"ok\":false,\"error\":\"camera_error\"}");
  }
}

}  // namespace sensor_vision
