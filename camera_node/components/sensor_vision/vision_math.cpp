#include "vision_math.h"
#include <cmath>
#include <cstdlib>
#include <cstring>

namespace sensor_vision {

bool roiValid(const Roi &r) {
  return r.x >= 0 && r.y >= 0 && r.w >= 4 && r.h >= 4 && r.x + r.w <= IMG_W && r.y + r.h <= IMG_H;
}

RoiMetrics measureRoi(const uint8_t *img, const Roi &r, uint8_t threshold, Workspace &ws) {
  RoiMetrics out{0.0f, r.x + r.w / 2.0f, r.y + r.h / 2.0f, 0, 0, 0.0f};
  if (!roiValid(r)) return out;
  const int n = r.w * r.h;
  uint32_t sum = 0;
  for (int y = 0; y < r.h; y++) {
    const uint8_t *row = img + (r.y + y) * IMG_W + r.x;
    for (int x = 0; x < r.w; x++) {
      sum += row[x];
      ws.mask[y * r.w + x] = row[x] >= threshold;
    }
  }
  out.mean = (float) sum / n;

  int best = 0;
  for (int start = 0; start < n; start++) {
    if (!ws.mask[start]) continue;
    // Flood fill; a pixel is cleared when pushed, so the stack never holds more than n entries
    size_t top = 0;
    ws.stack[top++] = start;
    ws.mask[start] = 0;
    int area = 0, x0 = r.w, x1 = -1, y0 = r.h, y1 = -1;
    uint32_t sx = 0, sy = 0;
    while (top > 0) {
      const int i = ws.stack[--top];
      const int x = i % r.w, y = i / r.w;
      area++;
      sx += x;
      sy += y;
      if (x < x0) x0 = x;
      if (x > x1) x1 = x;
      if (y < y0) y0 = y;
      if (y > y1) y1 = y;
      auto push = [&](int j) {
        if (ws.mask[j]) {
          ws.mask[j] = 0;
          ws.stack[top++] = j;
        }
      };
      if (x > 0) push(i - 1);
      if (x < r.w - 1) push(i + 1);
      if (y > 0) push(i - r.w);
      if (y < r.h - 1) push(i + r.w);
    }
    if (area > best) {
      best = area;
      out.cx = r.x + (float) sx / area;
      out.cy = r.y + (float) sy / area;
      out.bw = x1 - x0 + 1;
      out.bh = y1 - y0 + 1;
    }
  }
  out.fill = (float) best / n;
  return out;
}

uint8_t otsuThreshold(const uint8_t *img, const Roi &r) {
  if (!roiValid(r)) return 128;
  uint32_t hist[256] = {0};
  for (int y = r.y; y < r.y + r.h; y++)
    for (int x = r.x; x < r.x + r.w; x++) hist[img[y * IMG_W + x]]++;
  const float total = r.w * r.h;
  float sum_all = 0;
  for (int i = 0; i < 256; i++) sum_all += (float) i * hist[i];
  float w0 = 0, sum0 = 0, best = -1;
  int first = 0, last = 0;
  for (int t = 0; t < 255; t++) {
    w0 += hist[t];
    sum0 += (float) t * hist[t];
    const float w1 = total - w0;
    if (w0 == 0 || w1 == 0) continue;
    const float d = sum0 / w0 - (sum_all - sum0) / w1;
    const float score = w0 * w1 * d * d;
    if (score > best) {
      best = score;
      first = last = t;
    } else if (score == best) {
      last = t;  // empty gap between dark and bright: take its middle
    }
  }
  if (best < 0) return 128;  // one single brightness
  return (first + last) / 2 + 1;
}

float meanLuma(const uint8_t *img, const Roi &r) {
  if (!roiValid(r)) return 0;
  uint32_t sum = 0;
  for (int y = r.y; y < r.y + r.h; y++)
    for (int x = r.x; x < r.x + r.w; x++) sum += img[y * IMG_W + x];
  return (float) sum / (r.w * r.h);
}

float sharpness(const uint8_t *img) {
  uint32_t sum = 0;
  for (int y = 1; y < IMG_H - 1; y++) {
    const uint8_t *p = img + y * IMG_W;
    for (int x = 1; x < IMG_W - 1; x++)
      sum += std::abs(4 * p[x] - p[x - 1] - p[x + 1] - p[x - IMG_W] - p[x + IMG_W]);
  }
  return (float) sum / ((IMG_W - 2) * (IMG_H - 2));
}

void makeThumb(const uint8_t *img, uint8_t *thumb) {
  constexpr int S = IMG_W / THUMB_W;
  static_assert(S == IMG_H / THUMB_H, "same scale in both directions");
  for (int ty = 0; ty < THUMB_H; ty++)
    for (int tx = 0; tx < THUMB_W; tx++) {
      uint32_t sum = 0;
      for (int y = 0; y < S; y++)
        for (int x = 0; x < S; x++) sum += img[(ty * S + y) * IMG_W + tx * S + x];
      thumb[ty * THUMB_W + tx] = sum / (S * S);
    }
}

float sceneMatch(const uint8_t *a, const uint8_t *b, const Roi *ignore, size_t ignore_count) {
  constexpr int S = IMG_W / THUMB_W;
  auto ignored = [&](int tx, int ty) {
    for (size_t i = 0; i < ignore_count; i++) {
      const Roi &r = ignore[i];
      if (tx >= r.x / S - 1 && tx <= (r.x + r.w - 1) / S + 1 && ty >= r.y / S - 1 && ty <= (r.y + r.h - 1) / S + 1)
        return true;
    }
    return false;
  };
  uint32_t n = 0, sa = 0, sb = 0;
  uint64_t saa = 0, sbb = 0, sab = 0;
  for (int ty = 0; ty < THUMB_H; ty++)
    for (int tx = 0; tx < THUMB_W; tx++) {
      if (ignored(tx, ty)) continue;
      const uint32_t va = a[ty * THUMB_W + tx], vb = b[ty * THUMB_W + tx];
      n++;
      sa += va;
      sb += vb;
      saa += va * va;
      sbb += vb * vb;
      sab += va * vb;
    }
  if (n < THUMB_SIZE / 4) return 0;
  const double var_a = (double) saa / n - (double) sa / n * sa / n;
  const double var_b = (double) sbb / n - (double) sb / n * sb / n;
  const double cov = (double) sab / n - (double) sa / n * sb / n;
  if (var_a < 1.0 || var_b < 1.0) return 0;  // no contrast, nothing to compare
  const double c = cov / std::sqrt(var_a * var_b);
  return c < 0 ? 0 : c > 1 ? 1 : (float) c;
}

}  // namespace sensor_vision
