#pragma once
// Acid leak detection: a slow, steady pH fall in a tank nobody touched.
//
// Normally pH only drifts UP between corrections (refills, nitrate uptake; docs/CONTROL_LOGIC.md).
// If it falls by about 0.01-0.1 pH per hour for hours with no pump or valve running, acid is
// seeping from the acid hose into the tank. Pure logic, no ESPHome includes (host-tested).
//
// Input: one live pH reading per minute. Readings are averaged into 15-minute buckets (EZO noise
// ~0.01 pH drops to ~0.003), the last 6 h of buckets are kept, and a least-squares line through
// them gives the trend. The caller resets the window whenever the tank was changed (any pump or
// valve ON, calibration, preset switch) or readings stopped for an hour.
#include <cmath>
#include <cstdint>

namespace plantos_controller {
namespace acid_leak {

constexpr uint32_t BUCKET_S = 15 * 60;   // one bucket = 15 min of readings
constexpr uint8_t MIN_BUCKET_READINGS = 8;  // a bucket with fewer readings is dropped
constexpr uint8_t MAX_BUCKETS = 24;      // 6 h window
constexpr uint32_t MAX_GAP_S = 60 * 60;  // no reading for 1 h -> start over
constexpr float MIN_SPAN_H = 4.0f;       // judge only after 4 h of trend

// Leak: falling at least 0.015 pH/h, at least 0.08 pH in total along the fit line, and the points
// lie on a line (R^2), not a single jump or noise.
// Replayed on the production pH of 14.11.-05.12.2026: catches the two multi-day falls without any
// dosing (25.-28.11. 5.73 -> 4.83, 02.-04.12. 5.55 -> 5.03) 13-14 h into them. 0.01 pH/h / 0.05 pH
// also fired on three short dips around pH 7.0 (20.-22.11.) that rose again.
constexpr float LEAK_SLOPE_PH_H = -0.015f;
constexpr float LEAK_MIN_DROP = 0.08f;
constexpr float LEAK_MIN_R2 = 0.6f;
// "Steady": each half of the window must fall on its own at least half that rate, so a single
// step (probe hiccup, temperature jump) in an otherwise flat trend is no leak.
constexpr float LEAK_HALF_SLOPE_PH_H = LEAK_SLOPE_PH_H * 0.5f;
// Clear: the last >= 4 h no longer fall (allowing noise).
constexpr float CLEAR_SLOPE_PH_H = -0.003f;

struct Trend {
    bool valid{false};      ///< enough data (>= MIN_SPAN_H)
    uint8_t buckets{0};
    float span_h{0.0f};     ///< first to last bucket centre
    float slope_ph_h{0.0f}; ///< least-squares slope
    float r2{0.0f};
    float start_ph{0.0f};   ///< fit line at the first bucket
    float end_ph{0.0f};     ///< fit line at the last bucket
    float slope_first_half{0.0f};
    float slope_second_half{0.0f};
    float drop() const { return start_ph - end_ph; }
    bool leak() const {
        return valid && slope_ph_h <= LEAK_SLOPE_PH_H && drop() >= LEAK_MIN_DROP && r2 >= LEAK_MIN_R2 &&
               slope_first_half <= LEAK_HALF_SLOPE_PH_H && slope_second_half <= LEAK_HALF_SLOPE_PH_H;
    }
    bool clear() const { return valid && slope_ph_h >= CLEAR_SLOPE_PH_H; }
};

class Window {
public:
    void reset() {
        count_ = 0;
        head_ = 0;
        cur_n_ = 0;
        cur_sum_ = 0.0f;
        has_last_ = false;
    }

    /// One live reading; t_s is a monotonic time in seconds (e.g. millis()/1000).
    void add(uint32_t t_s, float ph) {
        if (has_last_ && t_s - last_t_ > MAX_GAP_S) reset();
        if (!has_last_ || cur_n_ == 0) cur_start_ = t_s;
        has_last_ = true;
        last_t_ = t_s;
        if (t_s - cur_start_ >= BUCKET_S) {
            closeBucket();
            cur_start_ = t_s;
        }
        cur_sum_ += ph;
        cur_n_++;
    }

    Trend trend() const {
        Trend t;
        t.buckets = count_;
        if (count_ < 3) return t;
        const float t0 = bucketT(0);
        const uint8_t half = count_ / 2;
        t.slope_first_half = slope(0, half + 1);  // halves share the middle bucket
        t.slope_second_half = slope(half, count_);
        float sx = 0, sy = 0, sxx = 0, sxy = 0, syy = 0;
        for (uint8_t i = 0; i < count_; i++) {
            float x = (bucketT(i) - t0) / 3600.0f;
            float y = bucketPh(i);
            sx += x; sy += y; sxx += x * x; sxy += x * y; syy += y * y;
        }
        const float n = count_;
        const float vx = sxx - sx * sx / n;
        const float vy = syy - sy * sy / n;
        const float cxy = sxy - sx * sy / n;
        t.span_h = (bucketT(count_ - 1) - t0) / 3600.0f;
        if (vx <= 0.0f) return t;
        t.slope_ph_h = cxy / vx;
        const float intercept = (sy - t.slope_ph_h * sx) / n;
        t.start_ph = intercept;
        t.end_ph = intercept + t.slope_ph_h * t.span_h;
        t.r2 = vy > 1e-9f ? (cxy * cxy) / (vx * vy) : 0.0f;
        if (t.r2 > 1.0f) t.r2 = 1.0f;  // float rounding
        t.valid = t.span_h >= MIN_SPAN_H;
        return t;
    }

private:
    struct Bucket {
        uint32_t t_s;  // centre
        float ph;
    };

    /// Least-squares slope (pH/h) of buckets [from, to)
    float slope(uint8_t from, uint8_t to) const {
        if (to - from < 2) return 0.0f;
        const float t0 = bucketT(from);
        float sx = 0, sy = 0, sxx = 0, sxy = 0;
        const float n = to - from;
        for (uint8_t i = from; i < to; i++) {
            float x = (bucketT(i) - t0) / 3600.0f;
            float y = bucketPh(i);
            sx += x; sy += y; sxx += x * x; sxy += x * y;
        }
        const float vx = sxx - sx * sx / n;
        return vx > 0.0f ? (sxy - sx * sy / n) / vx : 0.0f;
    }

    void closeBucket() {
        if (cur_n_ >= MIN_BUCKET_READINGS) {
            Bucket b{cur_start_ + BUCKET_S / 2, cur_sum_ / cur_n_};
            buckets_[(head_ + count_) % MAX_BUCKETS] = b;
            if (count_ < MAX_BUCKETS) count_++;
            else head_ = (head_ + 1) % MAX_BUCKETS;
        }
        cur_n_ = 0;
        cur_sum_ = 0.0f;
    }
    float bucketT(uint8_t i) const { return static_cast<float>(buckets_[(head_ + i) % MAX_BUCKETS].t_s); }
    float bucketPh(uint8_t i) const { return buckets_[(head_ + i) % MAX_BUCKETS].ph; }

    Bucket buckets_[MAX_BUCKETS]{};
    uint8_t count_{0};
    uint8_t head_{0};
    uint32_t cur_start_{0};
    uint16_t cur_n_{0};
    float cur_sum_{0.0f};
    uint32_t last_t_{0};
    bool has_last_{false};
};

}  // namespace acid_leak
}  // namespace plantos_controller
