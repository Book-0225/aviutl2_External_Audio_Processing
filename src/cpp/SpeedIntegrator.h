#pragma once
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <utility>

namespace visualizer {

class SpeedIntegrator {
  public:
    struct Key {
        int32_t syncMode = 0;
        int32_t tpqn = 0;
        int64_t frameStart = 0;
        double frameLen = 0;
        double timeTotal = 0;
        double speedFallback = 0;
        double bpmFallback = 0;
        double tempoSignature = 0;
        bool operator==(const Key&) const = default;
    };

    template <typename SampleFn>
    double Integrate(const Key& key, double target, double frameLen, SampleFn&& sample) {
        const double sign = (target < 0.0) ? -1.0 : 1.0;
        const double hi = std::fabs(target);
        const int64_t steps = static_cast<int64_t>(std::ceil(hi / frameLen));

        int64_t nFull = (frameLen > 0.0 && std::isfinite(hi / frameLen)) ? static_cast<int64_t>(std::floor(hi / frameLen)) : 0;
        nFull = std::clamp<int64_t>(nFull, 0, steps);
        while (nFull > 0 && !(hi - static_cast<double>(nFull - 1) * frameLen >= frameLen)) --nFull;
        while (nFull < steps && hi - static_cast<double>(nFull) * frameLen >= frameLen) ++nFull;

        const bool cacheable = sign > 0.0 && frameLen > 0.0 && steps < kMaxCachedSteps;
        int64_t i = 0;
        double accum = 0.0;
        if (cacheable && m_valid && m_key == key && target > m_lastTarget && nFull >= m_fullSteps && ProbesMatch(frameLen, sample)) {
            i = m_fullSteps;
            accum = m_accum;
        } else {
            m_valid = false;
        }

        for (; i < nFull; ++i) accum += Term(i, frameLen, hi - static_cast<double>(i) * frameLen, sign, sample);

        if (cacheable) {
            m_valid = true;
            m_key = key;
            m_fullSteps = nFull;
            m_accum = accum;
            m_lastTarget = target;
            SetProbes(frameLen, sample);
        }

        for (; i < steps; ++i) accum += Term(i, frameLen, hi - static_cast<double>(i) * frameLen, sign, sample);
        return sign * accum;
    }

    void Invalidate() noexcept { m_valid = false; }

  private:
    static constexpr int64_t kMaxCachedSteps = int64_t{ 1 } << 40;
    static constexpr int32_t kProbes = 3;

    template <typename SampleFn>
    static double Term(int64_t i, double frameLen, double remaining, double sign, SampleFn& sample) {
        const double t = static_cast<double>(i) * frameLen;
        const double dt = std::min(frameLen, remaining);
        const double mid = sign * (t + dt * 0.5);
        const std::pair<double, double> rs = sample(mid);
        return dt * rs.first * rs.second;
    }

    template <typename SampleFn>
    bool ProbesMatch(double frameLen, SampleFn& sample) const {
        for (int32_t k = 0; k < m_probeCount; ++k)
            if (ProbeTerm(m_probeIdx[k], frameLen, sample) != m_probeVal[k]) return false;
        return true;
    }

    template <typename SampleFn>
    void SetProbes(double frameLen, SampleFn& sample) {
        m_probeCount = 0;
        if (m_fullSteps <= 0) return;
        const int64_t idx[kProbes] = { 0, m_fullSteps / 2, m_fullSteps - 1 };
        for (int64_t v : idx) {
            bool dup = false;
            for (int32_t k = 0; k < m_probeCount; ++k) dup = dup || m_probeIdx[k] == v;
            if (dup) continue;
            m_probeIdx[m_probeCount] = v;
            m_probeVal[m_probeCount] = ProbeTerm(v, frameLen, sample);
            ++m_probeCount;
        }
    }

    template <typename SampleFn>
    static double ProbeTerm(int64_t i, double frameLen, SampleFn& sample) {
        const double mid = static_cast<double>(i) * frameLen + frameLen * 0.5;
        const std::pair<double, double> rs = sample(mid);
        return frameLen * rs.first * rs.second;
    }

    bool m_valid = false;
    Key m_key;
    int64_t m_fullSteps = 0;
    double m_accum = 0.0;
    double m_lastTarget = 0.0;
    int32_t m_probeCount = 0;
    int64_t m_probeIdx[kProbes] = {};
    double m_probeVal[kProbes] = {};
};

} // namespace visualizer
