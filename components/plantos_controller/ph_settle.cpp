#include "ph_settle.h"

namespace plantos_controller {
namespace ph_settle {

size_t plumeMinIndex(const float *ph, size_t n) {
    if (n == 0) return 0;
    float mn = ph[0];
    for (size_t i = 1; i < n; i++)
        if (ph[i] < mn) mn = ph[i];
    for (size_t i = 0; i < n; i++)
        if (ph[i] <= mn + PLUME_MIN_TOLERANCE) return i;
    return 0;
}

Fit fitFixed(const float *t_s, const float *ph, size_t n, float tau1_s, float tau2_s) {
    Fit f;
    if (n < 4 || tau1_s <= 0.0f || tau2_s <= 0.0f) return f;
    // Normal equations for y = c0 + c1*e1 + c2*e2 (double: the exponentials are close to each
    // other when tau2 is long against the window). Centering y keeps the sums small.
    const double y0 = ph[0];
    // The exponentials in float (expf: no FPU on the ESP32-C6), the sums in double.
    double s11 = 0, s12 = 0, s22 = 0, s1 = 0, s2 = 0, sy = 0, syy = 0, s1y = 0, s2y = 0;
    const float t0 = t_s[0];
    for (size_t i = 0; i < n; i++) {
        const float x = t_s[i] - t0;
        const double e1 = std::exp(-x / tau1_s);
        const double e2 = std::exp(-x / tau2_s);
        const double y = ph[i] - y0;
        s1 += e1; s2 += e2; s11 += e1 * e1; s12 += e1 * e2; s22 += e2 * e2;
        sy += y; syy += y * y; s1y += e1 * y; s2y += e2 * y;
    }
    const double N = static_cast<double>(n);
    // | N   s1  s2  | c0     sy
    // | s1  s11 s12 | c1  =  s1y
    // | s2  s12 s22 | c2     s2y
    const double det = N * (s11 * s22 - s12 * s12) - s1 * (s1 * s22 - s12 * s2) + s2 * (s1 * s12 - s11 * s2);
    if (!(std::fabs(det) > 1e-12)) return f;
    const double c0 = (sy * (s11 * s22 - s12 * s12) - s1 * (s1y * s22 - s12 * s2y) + s2 * (s1y * s12 - s11 * s2y)) / det;
    const double c1 = (N * (s1y * s22 - s12 * s2y) - sy * (s1 * s22 - s12 * s2) + s2 * (s1 * s2y - s1y * s2)) / det;
    const double c2 = (N * (s11 * s2y - s1y * s12) - s1 * (s1 * s2y - s1y * s2) + sy * (s1 * s12 - s11 * s2)) / det;
    // Residual sum of squares of a least-squares solution: y.y - c.(X^T y)
    double sse = syy - (c0 * sy + c1 * s1y + c2 * s2y);
    if (sse < 0.0) sse = 0.0;
    f.ok = true;
    f.end = static_cast<float>(c0 + y0);
    f.a = static_cast<float>(-c1);
    f.b = static_cast<float>(-c2);
    f.rms = static_cast<float>(std::sqrt(sse / N));
    return f;
}

Predictor::Result Predictor::update(const float *t_s, const float *ph, size_t n, float tau1_s, float tau2_s) {
    Result r;
    if (n == 0) return r;
    const size_t i0 = plumeMinIndex(ph, n);
    const size_t m = n - i0;
    r.span_s = t_s[n - 1] - t_s[i0];
    r.last = n >= 2 ? 0.5f * (ph[n - 1] + ph[n - 2]) : ph[n - 1];
    if (r.span_s < MIN_SPAN_S || m < 6) return r;
    r.fit = fitFixed(t_s + i0, ph + i0, m, tau1_s, tau2_s);
    const float now = t_s[n - 1];
    const bool usable = r.fit.ok && r.fit.rms <= MAX_RMS && r.fit.end >= r.last - BELOW_LAST_MARGIN &&
                        r.fit.end <= r.last + MAX_RISE;

    // The fit of about one minute ago (55-65 s)
    float before = NAN;
    for (size_t k = 0; k < hist_n_; k++) {
        const float age = now - hist_t_[k];
        if (age >= 55.0f && age <= 65.0f) before = hist_end_[k];
    }
    if (hist_n_ == HIST) {
        for (size_t k = 1; k < HIST; k++) {
            hist_t_[k - 1] = hist_t_[k];
            hist_end_[k - 1] = hist_end_[k];
        }
        hist_n_--;
    }
    hist_t_[hist_n_] = now;
    hist_end_[hist_n_] = usable ? r.fit.end : NAN;
    hist_n_++;

    r.valid = usable && !std::isnan(before) && std::fabs(r.fit.end - before) <= STABLE_DELTA;
    return r;
}

float TauFit::gridTau1(int i) {
    return TAU1_MIN_S * std::pow(TAU1_MAX_S / TAU1_MIN_S, static_cast<float>(i) / (N1 - 1));
}
float TauFit::gridTau2(int j) {
    return TAU2_MIN_S * std::pow(TAU2_MAX_S / TAU2_MIN_S, static_cast<float>(j) / (N2 - 1));
}

void TauFit::start(const float *t_s, const float *ph, size_t n) {
    t_ = t_s;
    ph_ = ph;
    n_ = n;
    idx_ = 0;
    best_ = Fit{};
    best_t1_ = DEFAULT_TAU1_S;
    best_t2_ = DEFAULT_TAU2_S;
}

bool TauFit::step(int points) {
    for (int k = 0; k < points && idx_ < N1 * N2; k++, idx_++) {
        const float t1 = gridTau1(idx_ / N2);
        const float t2 = gridTau2(idx_ % N2);
        if (t2 < 2.0f * t1) continue;  // two distinct phases only
        Fit f = fitFixed(t_, ph_, n_, t1, t2);
        if (f.ok && (!best_.ok || f.rms < best_.rms)) {
            best_ = f;
            best_t1_ = t1;
            best_t2_ = t2;
        }
    }
    return done();
}

float tauUpdate(float old_s, float seen_s, float alpha, float lo, float hi) {
    float v = (1.0f - alpha) * old_s + alpha * seen_s;
    if (v < lo) v = lo;
    if (v > hi) v = hi;
    return v;
}

}  // namespace ph_settle
}  // namespace plantos_controller
