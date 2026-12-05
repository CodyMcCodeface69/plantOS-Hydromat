// pH settle model: components/plantos_controller/ph_settle.{h,cpp}
#include "minitest.h"
#include "esphome/components/plantos_controller/ph_settle.h"

#include <cmath>
#include <vector>

namespace ps = plantos_controller::ph_settle;

namespace {
// 6.1 mL in 5.5 L at pH 7.09 (05.12.2026 14:56): Influx 30 s values, t = s since the dose
const float D2_T[] = {16, 46, 76, 106, 136, 166, 196, 226, 256, 286, 316, 346, 376, 406, 436, 466, 496, 526, 
    556, 586, 616, 646, 676, 706, 736, 766, 796, 826, 856, 886, 916, 946, 976, 1006, 1036, 1066, 1096, 1126, 
    1156, 1186, 1216, 1246, 1276, 1306, 1336, 1366, 1396, 1426, 1456, 1486, 1516, 1546, 1576, 1606, 1636, 1666, 
    1696, 1726, 1756, 1786, 1816, 1846, 1876, 1906, 1936, 1966, 1996, 2026, 2056, 2086, 2116, 2146, 2176, 2206, 
    2236, 2266, 2296, 2326, 2356, 2386, 2416, 2446, 2476, 2506, 2536, 2566, 2596, 2626, 2656, 2686, 2716, 2746, 
    2776, 2806, 2836, 2866, 2896, 2927, 2957, 2987, 3017, 3047, 3077, 3107, 3137, 3167, 3197, 3227, 3257, 3287, 
    3317, 3347, 3377, 3407, 3437, 3467, 3497, 3527, 3557, 3587, 3617, 3647, 3677, 3707, 3737, 3767, 3797, 3827, 
    3857, 3887, 3917, 3947, 3977, 4007, 4037, 4067, 4097, 4127, 4157, 4187, 4217, 4247, 4277, 4307, 4337, 4367, 
    4397, 4427, 4457, 4487, 4517, 4547, 4577, 4607, 4637, 4667, 4697, 4727, 4757, 4787, 4817, 4847, 4877, 4907, 
    4937, 4967, 4997, 5027};
const float D2_PH[] = {7.086f, 7.087f, 7.034f, 4.669f, 4.289f, 4.507f, 5.002f, 5.309f, 5.574f, 5.732f, 
    5.844f, 5.932f, 5.992f, 6.045f, 6.084f, 6.116f, 6.146f, 6.172f, 6.194f, 6.217f, 6.237f, 6.257f, 6.273f, 
    6.288f, 6.303f, 6.317f, 6.331f, 6.344f, 6.356f, 6.368f, 6.377f, 6.39f, 6.401f, 6.41f, 6.42f, 6.428f, 6.436f, 
    6.445f, 6.453f, 6.461f, 6.468f, 6.477f, 6.483f, 6.491f, 6.499f, 6.504f, 6.509f, 6.514f, 6.521f, 6.528f, 
    6.535f, 6.541f, 6.546f, 6.552f, 6.558f, 6.564f, 6.57f, 6.574f, 6.578f, 6.582f, 6.586f, 6.591f, 6.596f, 
    6.599f, 6.604f, 6.607f, 6.611f, 6.614f, 6.62f, 6.623f, 6.626f, 6.629f, 6.635f, 6.636f, 6.639f, 6.643f, 
    6.644f, 6.648f, 6.65f, 6.653f, 6.657f, 6.661f, 6.663f, 6.666f, 6.667f, 6.67f, 6.672f, 6.675f, 6.678f, 6.679f, 
    6.682f, 6.683f, 6.685f, 6.687f, 6.687f, 6.69f, 6.691f, 6.694f, 6.696f, 6.698f, 6.699f, 6.701f, 6.703f, 
    6.704f, 6.707f, 6.709f, 6.71f, 6.712f, 6.712f, 6.715f, 6.719f, 6.719f, 6.721f, 6.721f, 6.723f, 6.725f, 
    6.726f, 6.727f, 6.728f, 6.729f, 6.73f, 6.731f, 6.734f, 6.735f, 6.735f, 6.736f, 6.738f, 6.737f, 6.739f, 6.74f, 
    6.742f, 6.742f, 6.743f, 6.743f, 6.742f, 6.744f, 6.745f, 6.746f, 6.746f, 6.748f, 6.749f, 6.749f, 6.75f, 
    6.748f, 6.75f, 6.751f, 6.752f, 6.754f, 6.753f, 6.753f, 6.756f, 6.756f, 6.755f, 6.757f, 6.757f, 6.758f, 6.76f, 
    6.761f, 6.76f, 6.76f, 6.761f, 6.761f, 6.762f, 6.762f, 6.763f, 6.764f, 6.763f, 6.765f};
// 2.22 mL in 5.5 L at pH 6.60 (05.12.2026 18:50): Influx 30 s values, t = s since the dose
const float D3_T[] = {25, 55, 85, 115, 145, 175, 205, 235, 265, 295, 325, 355, 385, 415, 445, 475, 505, 535, 
    565, 595, 625, 655, 685, 715, 745, 775, 805, 835, 865, 895, 925, 955, 997, 1027, 1057, 1087, 1117, 1147, 
    1177, 1207, 1237, 1267, 1297, 1327, 1357, 1387, 1417, 1447, 1477, 1507, 1537, 1567, 1597, 1627, 1657, 1687, 
    1717, 1747, 1777, 1807, 1837, 1867, 1897, 1927, 1957, 1987};
const float D3_PH[] = {6.584f, 6.444f, 5.768f, 5.649f, 5.712f, 5.792f, 5.86f, 5.915f, 5.953f, 5.986f, 6.009f, 
    6.031f, 6.05f, 6.067f, 6.083f, 6.098f, 6.11f, 6.121f, 6.133f, 6.145f, 6.155f, 6.165f, 6.173f, 6.181f, 6.187f, 
    6.195f, 6.202f, 6.208f, 6.213f, 6.218f, 6.223f, 6.227f, 6.236f, 6.241f, 6.246f, 6.25f, 6.254f, 6.257f, 
    6.261f, 6.265f, 6.269f, 6.273f, 6.276f, 6.279f, 6.284f, 6.287f, 6.29f, 6.292f, 6.297f, 6.299f, 6.301f, 
    6.304f, 6.309f, 6.309f, 6.311f, 6.314f, 6.317f, 6.318f, 6.321f, 6.323f, 6.326f, 6.328f, 6.33f, 6.334f, 
    6.337f, 6.338f};
// 10 mL in 5.5 L at pH 6.74 (05.12.2026 12:42): Influx 30 s values, t = s since the dose
const float D1_T[] = {15, 45, 75, 105, 135, 165, 195, 225, 255, 285, 315, 345, 375, 405, 435, 465, 495, 525, 
    555, 585, 615, 645, 675, 705, 735, 765, 795, 825, 855, 885, 915, 945, 975, 1005, 1035, 1065, 1095, 1125, 
    1155, 1185, 1215, 1245, 1275, 1305, 1335, 1365, 1395, 1425, 1455, 1485, 1515, 1545, 1575, 1605, 1635, 1665, 
    1695, 1725, 1755, 1785, 1815, 1845, 1875, 1905, 1935, 1965, 1995, 2025, 2055, 2085, 2115, 2145, 2175, 2205, 
    2235, 2265, 2295, 2325, 2355, 2385};
const float D1_PH[] = {6.74f, 6.74f, 6.74f, 6.73f, 5.997f, 5.209f, 4.978f, 4.89f, 4.853f, 4.837f, 4.831f, 
    4.825f, 4.827f, 4.821f, 4.819f, 4.816f, 4.812f, 4.812f, 4.81f, 4.807f, 4.806f, 4.805f, 4.803f, 4.802f, 
    4.798f, 4.796f, 4.794f, 4.794f, 4.792f, 4.792f, 4.791f, 4.791f, 4.79f, 4.791f, 4.791f, 4.79f, 4.79f, 4.789f, 
    4.79f, 4.789f, 4.791f, 4.791f, 4.792f, 4.791f, 4.793f, 4.793f, 4.792f, 4.792f, 4.791f, 4.793f, 4.791f, 
    4.793f, 4.792f, 4.792f, 4.792f, 4.791f, 4.791f, 4.792f, 4.793f, 4.793f, 4.793f, 4.795f, 4.793f, 4.794f, 
    4.793f, 4.794f, 4.795f, 4.796f, 4.796f, 4.796f, 4.797f, 4.796f, 4.797f, 4.795f, 4.797f, 4.798f, 4.799f, 4.8f, 
    4.8f, 4.801f};


struct Curve {
  std::vector<float> t, ph;
};
// Readings from `from_s` (end of mixing) to `to_s`
template <size_t K>
Curve slice(const float (&t)[K], const float (&ph)[K], float from_s, float to_s) {
  Curve c;
  for (size_t i = 0; i < K; i++)
    if (t[i] >= from_s && t[i] <= to_s) {
      c.t.push_back(t[i]);
      c.ph.push_back(ph[i]);
    }
  return c;
}

// Run the predictor reading by reading from the end of mixing; returns the time it trusted a value.
template <size_t K>
float first_valid(const float (&t)[K], const float (&ph)[K], float &end, float min_t_s = 480.0f) {
  ps::Predictor p;
  Curve all = slice(t, ph, 62.0f, 1e9f);
  for (size_t n = 1; n <= all.t.size(); n++) {
    if (all.t[n - 1] < min_t_s) continue;
    auto r = p.update(all.t.data(), all.ph.data(), n, ps::DEFAULT_TAU1_S, ps::DEFAULT_TAU2_S);
    if (r.valid) {
      end = r.fit.end;
      return all.t[n - 1];
    }
  }
  return -1.0f;
}
}  // namespace

TEST(ph_settle, fit_fixed_recovers_an_exact_curve) {
  std::vector<float> t, ph;
  for (int i = 0; i < 120; i++) {
    t.push_back(100.0f + i * 5.0f);
    float x = i * 5.0f;
    ph.push_back(6.4f - 0.35f * std::exp(-x / 120.0f) - 0.4f * std::exp(-x / 1080.0f));
  }
  ps::Fit f = ps::fitFixed(t.data(), ph.data(), t.size(), 120.0f, 1080.0f);
  CHECK(f.ok);
  CHECK_NEAR(f.end, 6.4f, 0.002);
  CHECK_NEAR(f.a, 0.35f, 0.005);
  CHECK_NEAR(f.b, 0.4f, 0.005);
  CHECK(f.rms < 0.001f);
}

TEST(ph_settle, plume_min_is_the_first_reading_near_the_lowest) {
  const float ph[] = {6.5f, 5.9f, 5.70f, 5.695f, 5.69f, 5.75f, 5.9f};
  CHECK_EQ(ps::plumeMinIndex(ph, 7), 2u);  // 5.70 is within 0.01 of 5.69
}

TEST(ph_settle, live_prediction_on_the_18_50_dose) {
  // The tank ended near 6.39 (fit over 33 min); the readings at 10 min were 6.13.
  float end = 0;
  float at = first_valid(D3_T, D3_PH, end);
  CHECK(at > 0 && at <= 11 * 60);
  CHECK_NEAR(end, 6.39f, 0.06);
}

TEST(ph_settle, live_prediction_on_the_14_56_dose_errs_low) {
  // Big plume (4.29): the fixed-tau fit trusts itself only after ~18 min and errs low (safe:
  // no extra dose, no K too high); the tank ended near 6.78.
  float end = 0;
  float at = first_valid(D2_T, D2_PH, end);
  CHECK(at > 0 && at <= 20 * 60);
  CHECK(end > 6.45f && end < 6.80f);
}

TEST(ph_settle, live_prediction_on_the_12_42_dose_at_a_flat_bottom) {
  float end = 0;
  float at = first_valid(D1_T, D1_PH, end);
  CHECK(at > 0 && at <= 20 * 60);
  CHECK_NEAR(end, 4.79f, 0.02);
}

TEST(ph_settle, too_early_or_below_the_reading_is_not_trusted) {
  ps::Predictor p;
  Curve c = slice(D2_T, D2_PH, 62.0f, 10 * 60.0f);
  bool any = false;
  for (size_t n = 1; n <= c.t.size(); n++)
    any |= p.update(c.t.data(), c.ph.data(), n, ps::DEFAULT_TAU1_S, ps::DEFAULT_TAU2_S).valid;
  CHECK(!any);  // at 10 min the fit is still below the reading
}

TEST(ph_settle, tau_grid_finds_both_phases_of_the_14_56_dose) {
  Curve c = slice(D2_T, D2_PH, 62.0f, 62.0f + 3600.0f);
  size_t i0 = ps::plumeMinIndex(c.ph.data(), c.ph.size());
  ps::TauFit fit;
  fit.start(c.t.data() + i0, c.ph.data() + i0, c.t.size() - i0);
  int calls = 0;
  while (!fit.step(1)) calls++;
  CHECK(calls < ps::TauFit::N1 * ps::TauFit::N2);
  CHECK(fit.best().ok);
  CHECK(fit.tau1() >= 60.0f && fit.tau1() <= 200.0f);   // 1.7 min free fit
  CHECK(fit.tau2() >= 900.0f && fit.tau2() <= 2000.0f);  // 21 min free fit
  CHECK_NEAR(fit.best().end, 6.78f, 0.08);
  CHECK(fit.best().rms < 0.03f);
}

TEST(ph_settle, tau_update_is_an_ema_with_limits) {
  CHECK_NEAR(ps::tauUpdate(1080.0f, 900.0f, 0.3f, 300.0f, 5400.0f), 1026.0f, 0.01);
  CHECK_EQ(ps::tauUpdate(400.0f, 10.0f, 1.0f, 300.0f, 5400.0f), 300.0f);
}

TEST(ph_settle, far_above_the_reading_is_not_trusted) {
  // A wrong (too long) tau2 predicts far too high: 7.03 at a reading of 6.12 on the 18:50 curve
  ps::Predictor p;
  Curve c = slice(D3_T, D3_PH, 62.0f, 15 * 60.0f);
  bool any = false;
  for (size_t n = 1; n <= c.t.size(); n++) any |= p.update(c.t.data(), c.ph.data(), n, 120.0f, 3000.0f).valid;
  CHECK(!any);
}
