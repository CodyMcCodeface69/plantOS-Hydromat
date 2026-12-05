#pragma once
// How the pH settles after an acid dose, and its end value before it got there.
// Pure logic, no ESPHome includes (host-tested in tests/test_ph_settle.cpp).
//
// From the lowest reading on (the acid plume passing the probe) the pH rises in two phases:
//
//     pH(t) = end - a * exp(-t / tau1) - b * exp(-t / tau2)
//
// tau1 (~2 min) is the acid spreading through the tank, tau2 (~15-20 min, with the air pump
// running) most likely CO2 leaving the water. Fitted on 05.12.2026 (Mutter, 5.5 L):
//   2.22 mL: 6.386 - 0.348 e^(-t/2.0 min) - 0.401 e^(-t/15 min), rms 0.004
//   6.1 mL:  6.781 - 1.857 e^(-t/1.7 min) - 0.736 e^(-t/21 min), rms 0.017
//
// Live (PH_MEASURING): tau1/tau2 are known (learned per preset), so the end value is a linear
// least-squares fit of three unknowns: predictEnd(). Afterwards (60 min of readings in the
// background): TauFit searches tau1/tau2 on a grid, a few grid points per loop() call.
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace plantos_controller {
namespace ph_settle {

constexpr float DEFAULT_TAU1_S = 120.0f;   // 2 min
constexpr float DEFAULT_TAU2_S = 1080.0f;  // 18 min
constexpr float TAU1_MIN_S = 30.0f, TAU1_MAX_S = 600.0f;
constexpr float TAU2_MIN_S = 300.0f, TAU2_MAX_S = 2700.0f;  // 60 min of data cannot tell more than 45 min
constexpr float TAU_EMA_ALPHA = 0.3f;

// The plume minimum: first reading within this of the lowest one (a slow, flat bottom would
// otherwise move the start of the fit on and on).
constexpr float PLUME_MIN_TOLERANCE = 0.01f;

struct Fit {
    bool ok{false};   ///< the 3x3 system was solvable
    float end{0.0f};  ///< pH the curve settles at
    float a{0.0f};    ///< fast amplitude (pH)
    float b{0.0f};    ///< slow amplitude (pH)
    float rms{0.0f};  ///< residual of the fit (pH)
};

/// Index of the plume minimum in ph[0..n): first reading within PLUME_MIN_TOLERANCE of the lowest.
size_t plumeMinIndex(const float *ph, size_t n);

/// Least-squares fit of end, a, b for fixed tau1/tau2 over the points (t_s[i] - t_s[0], ph[i]).
Fit fitFixed(const float *t_s, const float *ph, size_t n, float tau1_s, float tau2_s);

/// Live end-value prediction in PH_MEASURING after a dose. Call after each new reading; it says
/// when to trust the value: the fit covers >= MIN_SPAN_S after the plume minimum, is not below the
/// current reading (the pH only rises after the plume), fits (rms) and has moved by at most
/// STABLE_DELTA over the last minute.
class Predictor {
public:
    static constexpr float MIN_SPAN_S = 240.0f;
    static constexpr float MAX_RMS = 0.05f;
    static constexpr float STABLE_DELTA = 0.03f;      // pH per minute
    static constexpr float BELOW_LAST_MARGIN = 0.02f;
    // Never more than this above the current reading: a too long learned tau2 would predict far too
    // high (tau2 50 min on the 18:50 curve: 7.03 at a reading of 6.12) and dose acid for nothing.
    // The real rise after the predictions on 05.12.2026: 0.29 and 0.36.
    static constexpr float MAX_RISE = 0.6f;

    struct Result {
        bool valid{false};     ///< a trustworthy prediction this time
        Fit fit;
        float last{0.0f};      ///< mean of the last two readings
        float span_s{0.0f};    ///< time covered after the plume minimum
    };

    void reset() { hist_n_ = 0; }
    /// t_s/ph: all readings since the dose (seconds since the dose ended).
    Result update(const float *t_s, const float *ph, size_t n, float tau1_s, float tau2_s);

private:
    // Earlier fits (time, end; NAN = not usable), enough for one minute of 5 s readings
    static constexpr size_t HIST = 16;
    float hist_t_[HIST]{};
    float hist_end_[HIST]{};
    size_t hist_n_{0};
};

/// Grid search for tau1/tau2 over a full settle curve, a few grid points per step() call.
class TauFit {
public:
    static constexpr int N1 = 12;  // tau1 grid: 30 s .. 600 s, log spaced
    static constexpr int N2 = 14;  // tau2 grid: 300 s .. 2700 s, log spaced

    void start(const float *t_s, const float *ph, size_t n);
    /// Evaluates up to `points` grid points; true when the search is done.
    bool step(int points);
    bool done() const { return idx_ >= N1 * N2; }

    float tau1() const { return best_t1_; }
    float tau2() const { return best_t2_; }
    const Fit &best() const { return best_; }

    static float gridTau1(int i);
    static float gridTau2(int j);

private:
    const float *t_{nullptr};
    const float *ph_{nullptr};
    size_t n_{0};
    int idx_{N1 * N2};
    Fit best_;
    float best_t1_{DEFAULT_TAU1_S};
    float best_t2_{DEFAULT_TAU2_S};
};

/// Moves a learned tau toward a new observation (EMA), clamped to [lo, hi].
float tauUpdate(float old_s, float seen_s, float alpha, float lo, float hi);

}  // namespace ph_settle
}  // namespace plantos_controller
