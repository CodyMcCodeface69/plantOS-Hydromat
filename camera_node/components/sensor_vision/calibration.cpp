#include "calibration.h"
#include <algorithm>
#include <cmath>

namespace sensor_vision {

namespace {

struct Blob {
  int x0, y0, w, h;
  float score;
};

float overlap(const Blob &a, const Blob &b) {
  const int w = std::min(a.x0 + a.w, b.x0 + b.w) - std::max(a.x0, b.x0);
  const int h = std::min(a.y0 + a.h, b.y0 + b.h) - std::max(a.y0, b.y0);
  if (w <= 0 || h <= 0) return 0;
  return (float) (w * h) / std::min(a.w * a.h, b.w * b.h);
}

// Mean of the frame around the blob, as wide as a quarter of the blob
float ringMean(const uint8_t *img, const Blob &b) {
  const int mx = std::max(3, b.w / 4), my = std::max(3, b.h / 4);
  uint32_t sum = 0, n = 0;
  for (int y = std::max(0, b.y0 - my); y < std::min(IMG_H, b.y0 + b.h + my); y++)
    for (int x = std::max(0, b.x0 - mx); x < std::min(IMG_W, b.x0 + b.w + mx); x++) {
      // One pixel distance: the edge itself is neither bright nor dark
      if (x >= b.x0 - 1 && x <= b.x0 + b.w && y >= b.y0 - 1 && y <= b.y0 + b.h) continue;
      sum += img[y * IMG_W + x];
      n++;
    }
  return n ? (float) sum / n : 255.0f;
}

// Keeps the best MAX_CANDIDATES, one per place
void keep(Blob *best, size_t *count, const Blob &b) {
  for (size_t i = 0; i < *count; i++)
    if (overlap(best[i], b) > 0.5f) {
      if (b.score > best[i].score) best[i] = b;
      return;
    }
  if (*count < MAX_CANDIDATES) {
    best[(*count)++] = b;
    return;
  }
  size_t worst = 0;
  for (size_t i = 1; i < *count; i++)
    if (best[i].score < best[worst].score) worst = i;
  if (b.score > best[worst].score) best[worst] = b;
}

void collectBlobs(const uint8_t *img, uint8_t threshold, Workspace &ws, Blob *best, size_t *count) {
  for (size_t i = 0; i < IMG_SIZE; i++) ws.mask[i] = img[i] >= threshold;
  for (size_t start = 0; start < IMG_SIZE; start++) {
    if (!ws.mask[start]) continue;
    size_t top = 0;
    ws.stack[top++] = start;
    ws.mask[start] = 0;
    uint32_t area = 0, sum = 0;
    int x0 = IMG_W, x1 = -1, y0 = IMG_H, y1 = -1;
    while (top > 0) {
      const uint32_t i = ws.stack[--top];
      const int x = i % IMG_W, y = i / IMG_W;
      area++;
      sum += img[i];
      x0 = std::min(x0, x);
      x1 = std::max(x1, x);
      y0 = std::min(y0, y);
      y1 = std::max(y1, y);
      auto push = [&](uint32_t j) {
        if (ws.mask[j]) {
          ws.mask[j] = 0;
          ws.stack[top++] = j;
        }
      };
      if (x > 0) push(i - 1);
      if (x < IMG_W - 1) push(i + 1);
      if (y > 0) push(i - IMG_W);
      if (y < IMG_H - 1) push(i + IMG_W);
    }
    Blob b{x0, y0, x1 - x0 + 1, y1 - y0 + 1, 0};
    if (b.w < 6 || b.h < 6 || b.w > IMG_W / 4 || b.h > IMG_H / 4) continue;
    if (x0 == 0 || y0 == 0 || x1 == IMG_W - 1 || y1 == IMG_H - 1) continue;  // cut off by the picture
    const float aspect = (float) b.w / b.h;
    if (aspect < 0.33f || aspect > 3.0f) continue;
    const float rect = (float) area / (b.w * b.h);
    const float contrast = (float) sum / area - ringMean(img, b);
    if (rect < 0.6f || contrast < 40.0f) continue;
    b.score = rect * std::min(1.0f, contrast / 150.0f);
    keep(best, count, b);
  }
}

Roi boxAround(const Blob &b) {
  const int mx = std::max(4, b.w / 2), my = std::max(4, b.h / 2);
  const int x0 = std::max(0, b.x0 - mx), y0 = std::max(0, b.y0 - my);
  const int x1 = std::min(IMG_W, b.x0 + b.w + mx), y1 = std::min(IMG_H, b.y0 + b.h + my);
  return Roi{(int16_t) x0, (int16_t) y0, (int16_t) (x1 - x0), (int16_t) (y1 - y0)};
}

}  // namespace

size_t findSensors(const uint8_t *img, uint8_t wanted, Workspace &ws, Candidate *out) {
  Blob blobs[MAX_CANDIDATES];
  size_t n = 0;
  const uint8_t otsu = otsuThreshold(img, Roi{0, 0, IMG_W, IMG_H});
  // Several levels: a sensor next to something brighter only separates from it at the right one
  for (int t : {(int) otsu, 70, 100, 130, 160, 190, 220}) collectBlobs(img, t, ws, blobs, &n);
  std::sort(blobs, blobs + n, [](const Blob &a, const Blob &b) { return a.score > b.score; });

  // The sensors are the same part: prefer a group of equal size
  uint32_t best_set = 0;
  float best = -1;
  if (wanted > 0 && n >= wanted) {
    for (uint32_t set = 1; set < (1u << n); set++) {
      if (__builtin_popcount(set) != wanted) continue;
      float score = 0;
      int amin = IMG_SIZE, amax = 0;
      for (size_t i = 0; i < n; i++) {
        if (!(set & (1u << i))) continue;
        score += blobs[i].score;
        amin = std::min(amin, blobs[i].w * blobs[i].h);
        amax = std::max(amax, blobs[i].w * blobs[i].h);
      }
      score *= (float) amin / amax;
      if (score > best) {
        best = score;
        best_set = set;
      }
    }
  }
  int8_t names[MAX_CANDIDATES];
  std::fill(names, names + MAX_CANDIDATES, -1);
  for (int8_t name = 0; name < wanted && best_set; name++) {
    int topmost = -1;
    for (size_t i = 0; i < n; i++)
      if ((best_set & (1u << i)) && names[i] < 0 && (topmost < 0 || blobs[i].y0 < blobs[topmost].y0)) topmost = i;
    names[topmost] = name;
  }
  for (size_t i = 0; i < n; i++) out[i] = Candidate{boxAround(blobs[i]), blobs[i].score, names[i]};
  return n;
}

bool lightLimits(const LightSamples &s, float *on_limit, float *off_limit) {
  if (s.on < 0) return false;
  if (s.off >= 0) {
    const float d = s.on - s.off;
    if (d < LIGHT_MIN_CONTRAST) return false;
    *on_limit = s.off + 0.6f * d;
    *off_limit = s.off + 0.4f * d;
    return true;
  }
  if (s.on < 2 * LIGHT_MIN_CONTRAST) return false;
  *on_limit = 0.8f * s.on;
  *off_limit = 0.6f * s.on;
  return true;
}

const char *buildProfile(const uint8_t *img, const Boxes &boxes, const LightSamples &light, const CamSettings &cam,
                         uint32_t unix_time, Workspace &ws, Profile *out) {
  static const char *const BOX_ERRORS[SENSOR_COUNT] = {"box_high", "box_low", "box_empty"};
  if (!camValid(cam)) return "settings";
  // With automatic exposure the brightness limits would drift with the scene
  if (cam.auto_exposure || cam.auto_gain) return "auto_exposure";
  const float luma = meanLuma(img, Roi{0, 0, IMG_W, IMG_H});
  if (luma < LUMA_DARK || luma > LUMA_BLOWN) return "picture";

  Profile p{};
  p.cam = cam;
  p.sensor_mask = boxes.sensor_mask & 0x07;
  Roi ignore[SENSOR_COUNT + 1];
  size_t n = 0;
  float last_cy = -1;
  for (uint8_t i = 0; i < SENSOR_COUNT; i++) {
    if (!(p.sensor_mask & (1u << i))) continue;
    if (!calibrateSensor(img, boxes.sensors[i], ws, p.sensors[i])) return BOX_ERRORS[i];
    if (p.sensors[i].cy <= last_cy) return "order";  // HIGH above LOW above EMPTY
    last_cy = p.sensors[i].cy;
    ignore[n++] = boxes.sensors[i];
  }
  if (boxes.has_light) {
    if (!roiValid(boxes.light)) return "light_box";
    if (!lightLimits(light, &p.light_on, &p.light_off)) return light.on < 0 ? "light_not_measured" : "light_contrast";
    p.has_light = 1;
    p.light = boxes.light;
    ignore[n++] = boxes.light;
  }
  p.sharp = sharpness(img);
  if (!(p.sharp > 0)) return "picture";
  // Is there enough left beside the boxes to notice a moved camera? The mask buffer is free here.
  makeThumb(img, ws.mask);
  if (sceneMatch(ws.mask, ws.mask, ignore, n) < 0.99f) return "scene";
  p.calib = Calib::CALIBRATED;
  p.calibrated_at = unix_time;
  if (!profileValid(p)) return "settings";
  *out = p;
  return nullptr;
}

CheckResult tryProfile(const Profile &p, uint8_t index, const uint8_t *img, const uint8_t *thumb,
                       const uint8_t *ref_thumb, Workspace &ws) {
  Profile copy = p;
  if (copy.calib != Calib::NONE) copy.calib = Calib::CONFIRMED;
  copy.moved = 0;
  RuntimeState rt;
  CheckResult r = runCheck(copy, {index, index, false, img, thumb, ref_thumb}, rt, ws);
  r.calib = p.calib;
  return r;
}

bool allGood(const Profile &p, const CheckResult &r) {
  if (r.error != Error::NONE) return false;
  for (uint8_t i = 0; i < SENSOR_COUNT; i++)
    if ((p.sensor_mask & (1u << i)) && r.sensors[i] != SensorState::OK) return false;
  return true;
}

}  // namespace sensor_vision
