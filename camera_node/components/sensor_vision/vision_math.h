#pragma once
// Pure image math for the camera node: no ESPHome includes, host-tested (tests/test_camera_vision.cpp).
// All coordinates are pixels of the analysis picture (IMG_W x IMG_H, 8-bit gray).
#include <cstddef>
#include <cstdint>

namespace sensor_vision {

constexpr int IMG_W = 320;
constexpr int IMG_H = 240;
constexpr int THUMB_W = 80;
constexpr int THUMB_H = 60;
constexpr size_t IMG_SIZE = IMG_W * IMG_H;
constexpr size_t THUMB_SIZE = THUMB_W * THUMB_H;

struct Roi {
  int16_t x, y, w, h;
};

/// At least 4x4 pixels and completely inside the analysis picture
bool roiValid(const Roi &r);

// Scratch memory for measureRoi, one entry per pixel (lives in PSRAM on the device)
struct Workspace {
  uint8_t *mask;    // IMG_SIZE
  uint32_t *stack;  // IMG_SIZE
};

struct RoiMetrics {
  float fill;    // area of the largest bright blob / area of the ROI (0..1)
  float cx, cy;  // centroid of that blob (picture coordinates), ROI center if there is none
  int16_t bw, bh;  // bounding box of that blob
  float mean;    // mean brightness of the ROI (0..255)
};

/// Largest connected area of pixels >= threshold. Glints and thin cables beside it do not count.
RoiMetrics measureRoi(const uint8_t *img, const Roi &r, uint8_t threshold, Workspace &ws);

/// Brightness that separates the dark and the bright part of the ROI best (Otsu)
uint8_t otsuThreshold(const uint8_t *img, const Roi &r);

float meanLuma(const uint8_t *img, const Roi &r);

/// Mean absolute Laplacian of the whole picture. Compare only with the same scene and exposure.
float sharpness(const uint8_t *img);

/// 4x4 averaged picture, THUMB_SIZE bytes
void makeThumb(const uint8_t *img, uint8_t *thumb);

/// Similarity of two thumbnails, 0..1 (normalized cross correlation, so brightness does not matter).
/// The ignored ROIs plus a border are left out: a fallen sensor must not look like a moved camera.
/// 0 if a picture has no contrast or less than a quarter of it is left to compare.
float sceneMatch(const uint8_t *a, const uint8_t *b, const Roi *ignore, size_t ignore_count);

}  // namespace sensor_vision
