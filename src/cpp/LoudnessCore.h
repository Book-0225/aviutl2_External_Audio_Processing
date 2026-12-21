#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <numbers>
#include <span>
#include <vector>

namespace loudness {

inline constexpr double kAbsoluteGateLufs = -70.0;
inline constexpr double kSilentLufs = -100.0;

[[nodiscard]] inline double ms_to_lufs(double ms) noexcept {
    return ms > 0.0 ? -0.691 + 10.0 * std::log10(ms) : kSilentLufs;
}

struct BqCoeff {
    double b0, b1, b2, a1, a2;
};

struct BqState {
    double z1 = 0.0;
    double z2 = 0.0;
};

[[nodiscard]] inline double bq(const BqCoeff& c, BqState& s, double x) noexcept {
    const double y = c.b0 * x + s.z1;
    s.z1 = c.b1 * x - c.a1 * y + s.z2;
    s.z2 = c.b2 * x - c.a2 * y;
    return y;
}

[[nodiscard]] inline BqCoeff make_k_prefilter(double fs) {
    constexpr double f0 = 1681.974450955533;
    constexpr double gain_db = 3.999843853973347;
    constexpr double Q = 0.7071752369554196;
    const double K = std::tan(std::numbers::pi * f0 / fs);
    const double Vh = std::pow(10.0, gain_db / 20.0);
    const double Vb = std::pow(Vh, 0.4996667741545416);
    const double a0 = 1.0 + K / Q + K * K;
    return { (Vh + Vb * K / Q + K * K) / a0,
             2.0 * (K * K - Vh) / a0,
             (Vh - Vb * K / Q + K * K) / a0,
             2.0 * (K * K - 1.0) / a0,
             (1.0 - K / Q + K * K) / a0 };
}

[[nodiscard]] inline BqCoeff make_k_highpass(double fs) {
    constexpr double f0 = 38.13547087602444;
    constexpr double Q = 0.5003270373238773;
    const double K = std::tan(std::numbers::pi * f0 / fs);
    const double a0 = 1.0 + K / Q + K * K;
    return { 1.0, -2.0, 1.0, 2.0 * (K * K - 1.0) / a0, (1.0 - K / Q + K * K) / a0 };
}

struct KWeight {
    BqCoeff pre{};
    BqCoeff rlb{};
    BqState pre_l, pre_r;
    BqState rlb_l, rlb_r;

    void init(double fs) {
        pre = make_k_prefilter(fs);
        rlb = make_k_highpass(fs);
        pre_l = pre_r = rlb_l = rlb_r = {};
    }

    [[nodiscard]] double power(double l, double r) noexcept {
        const double kl = bq(rlb, rlb_l, bq(pre, pre_l, l));
        const double kr = bq(rlb, rlb_r, bq(pre, pre_r, r));
        return kl * kl + kr * kr;
    }
};

[[nodiscard]] constexpr double bessel_i0(double x) noexcept {
    const double q = x * x * 0.25;
    double term = 1.0;
    double sum = 1.0;
    for (int32_t k = 1; k < 64 && term > sum * 1e-17; k++) {
        term *= q / (static_cast<double>(k) * k);
        sum += term;
    }
    return sum;
}

static_assert(bessel_i0(0.0) == 1.0);
static_assert(bessel_i0(1.0) > 1.2660658 && bessel_i0(1.0) < 1.2660659);

struct TruePeakCoeffs {
    static constexpr int32_t TAPS = 12;
    int32_t factor = 1;
    std::array<std::array<double, TAPS>, 4> phase{};

    void init(double sample_rate) {
        factor = sample_rate < 96000.0 ? 4 : (sample_rate < 192000.0 ? 2 : 1);
        if (factor == 1) return;

        constexpr double beta = 8.0;
        const int32_t n_total = TAPS * factor;
        const double center = n_total / 2.0;
        const double i0_beta = bessel_i0(beta);

        std::vector<double> h(static_cast<size_t>(n_total));
        for (int32_t n = 0; n < n_total; n++) {
            const double x = (n - center) / factor;
            const double sinc = (x == 0.0) ? 1.0 : std::sin(std::numbers::pi * x) / (std::numbers::pi * x);
            const double r = (n - center) / center;
            h[n] = sinc * bessel_i0(beta * std::sqrt(std::max(0.0, 1.0 - r * r))) / i0_beta;
        }
        for (int32_t p = 1; p < factor; p++) {
            double sum = 0.0;
            for (int32_t k = 0; k < TAPS; k++) sum += h[static_cast<size_t>(p) + static_cast<size_t>(k) * static_cast<size_t>(factor)];
            for (int32_t k = 0; k < TAPS; k++) phase[p][k] = h[static_cast<size_t>(p) + static_cast<size_t>(k) * static_cast<size_t>(factor)] / sum;
        }
    }
};

struct TruePeakDetector {
    static constexpr int32_t TAPS = TruePeakCoeffs::TAPS;

    std::array<double, 2 * TAPS> hist{};
    int32_t pos = 0;
    int32_t filled = 0;

    [[nodiscard]] double push(const TruePeakCoeffs& coef, double x) noexcept {
        pos = (pos == 0) ? TAPS - 1 : pos - 1;
        hist[pos] = hist[pos + TAPS] = x;
        if (filled < TAPS) {
            ++filled;
            return 0.0;
        }
        const double* h = &hist[pos];

        double pk = 0.0;
        for (int32_t p = 1; p < coef.factor; p++) {
            double acc = 0.0;
            for (int32_t k = 0; k < TAPS; k++) acc += coef.phase[p][k] * h[k];
            pk = std::max(pk, std::abs(acc));
        }
        return pk;
    }
};

struct WindowSweep {
    std::vector<double> energy;
    std::vector<double> lufs;
    double max_lufs = kSilentLufs;
    int64_t max_index = -1;
};

[[nodiscard]] inline WindowSweep sweep_windows(std::span<const double> block_sums, int32_t step, int32_t window_blocks) {
    WindowSweep out;
    const auto nb = static_cast<int64_t>(block_sums.size());
    if (window_blocks <= 0 || nb < window_blocks) return out;

    std::vector<double> prefix(block_sums.size() + 1, 0.0);
    for (size_t k = 0; k < block_sums.size(); ++k) prefix[k + 1] = prefix[k] + block_sums[k];

    const auto n = static_cast<size_t>(nb - window_blocks + 1);
    out.energy.reserve(n);
    out.lufs.reserve(n);
    const double window_samples = static_cast<double>(window_blocks) * step;
    for (int64_t k = 0; k < static_cast<int64_t>(n); ++k) {
        const double ms = (prefix[static_cast<size_t>(k + window_blocks)] - prefix[static_cast<size_t>(k)]) / window_samples;
        const double l = ms_to_lufs(ms);
        out.energy.push_back(ms);
        out.lufs.push_back(l);
        if (l > out.max_lufs) {
            out.max_lufs = l;
            out.max_index = k;
        }
    }
    return out;
}

[[nodiscard]] inline double integrated_lufs(const WindowSweep& mom) {
    double sum = 0.0;
    size_t cnt = 0;
    for (size_t i = 0; i < mom.energy.size(); i++)
        if (mom.lufs[i] >= kAbsoluteGateLufs) {
            sum += mom.energy[i];
            cnt++;
        }
    if (cnt == 0) return kSilentLufs;

    const double rel = ms_to_lufs(sum / cnt) - 10.0;
    double sum2 = 0.0;
    size_t cnt2 = 0;
    for (size_t i = 0; i < mom.energy.size(); i++)
        if (mom.lufs[i] >= kAbsoluteGateLufs && mom.lufs[i] >= rel) {
            sum2 += mom.energy[i];
            cnt2++;
        }
    return cnt2 > 0 ? ms_to_lufs(sum2 / cnt2) : ms_to_lufs(sum / cnt);
}

[[nodiscard]] inline double percentile_sorted(const std::vector<double>& v, double p) {
    const double pos = p * static_cast<double>(v.size() - 1);
    const auto i = static_cast<size_t>(pos);
    const double frac = pos - static_cast<double>(i);
    return i + 1 < v.size() ? v[i] + (v[i + 1] - v[i]) * frac : v[i];
}

[[nodiscard]] inline double loudness_range(const WindowSweep& st) {
    double sum = 0.0;
    size_t cnt = 0;
    for (size_t i = 0; i < st.lufs.size(); i++)
        if (st.lufs[i] >= kAbsoluteGateLufs) {
            sum += st.energy[i];
            cnt++;
        }
    if (cnt < 2) return 0.0;

    const double rel = ms_to_lufs(sum / static_cast<double>(cnt)) - 20.0;
    std::vector<double> v;
    v.reserve(cnt);
    for (const double l : st.lufs)
        if (l >= kAbsoluteGateLufs && l >= rel) v.push_back(l);
    if (v.size() < 2) return 0.0;

    std::ranges::sort(v);
    return percentile_sorted(v, 0.95) - percentile_sorted(v, 0.10);
}

class Accumulator {
  public:
    Accumulator() = default;
    Accumulator(const Accumulator&) = delete;
    Accumulator& operator=(const Accumulator&) = delete;

    void init(double sample_rate, int32_t block_samples) {
        kw_.init(sample_rate);
        tp_coef_.init(sample_rate);
        tp_l_ = tp_r_ = {};
        step_ = block_samples;
        block_sums_.clear();
        cur_sum_ = 0.0;
        cur_count_ = 0;
        total_samples_ = 0;
        tp_peak_ = 0.0;
    }

    double push(double l, double r) {
        cur_sum_ += kw_.power(l, r);
        if (++cur_count_ == step_) {
            block_sums_.push_back(cur_sum_);
            cur_sum_ = 0.0;
            cur_count_ = 0;
        }
        ++total_samples_;
        const double sample_peak = std::max(std::abs(l), std::abs(r));
        interp_peak_ = std::max({ interp_peak_, tp_l_.push(tp_coef_, l), tp_r_.push(tp_coef_, r) });
        return sample_peak;
    }

    void commit_peak(double sample_peak) {
        tp_peak_ = std::max({ tp_peak_, sample_peak, interp_peak_ });
        interp_peak_ = 0.0;
    }

    [[nodiscard]] std::span<const double> block_sums() const noexcept { return block_sums_; }

    [[nodiscard]] int32_t step() const noexcept { return step_; }

    [[nodiscard]] int64_t total_samples() const noexcept { return total_samples_; }

    [[nodiscard]] double true_peak_linear() const noexcept { return tp_peak_; }

    [[nodiscard]] bool empty() const noexcept { return total_samples_ == 0; }

  private:
    KWeight kw_;
    TruePeakCoeffs tp_coef_;
    TruePeakDetector tp_l_, tp_r_;
    int32_t step_ = 1;
    std::vector<double> block_sums_;
    double cur_sum_ = 0.0;
    int32_t cur_count_ = 0;
    int64_t total_samples_ = 0;
    double interp_peak_ = 0.0;
    double tp_peak_ = 0.0;
};

struct SampleRange {
    int64_t begin;
    int64_t end;
};

[[nodiscard]] inline std::vector<SampleRange> find_silences(std::span<const double> block_sums, int32_t step, double sil_pow, int64_t min_samples, int64_t total_samples, double channel_count = 2.0) {
    std::vector<SampleRange> out;
    bool in_sil = false;
    int64_t start = 0;
    for (size_t k = 0; k < block_sums.size(); k++) {
        const int64_t i = static_cast<int64_t>(k) * step;
        if (block_sums[k] / step / channel_count < sil_pow) {
            if (!in_sil) {
                in_sil = true;
                start = i;
            }
        } else if (in_sil) {
            if (i - start >= min_samples) out.push_back({ start, i });
            in_sil = false;
        }
    }
    if (in_sil && total_samples - start >= min_samples) out.push_back({ start, total_samples });
    return out;
}

} // namespace loudness
