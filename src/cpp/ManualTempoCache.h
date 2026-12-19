#pragma once
#include "TempoUtils.h"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <span>
#include <vector>

class ManualTempoCache {
  public:
    struct Key {
        double framesPerSec = 0;
        double timeTotal = 0;
        double bpmFallback = 0;
        int32_t tpqn = 0;
        int64_t frameStart = 0;
        int32_t kind = 0;
        bool operator==(const Key&) const = default;
    };

    template <typename BpmFn>
    [[nodiscard]] std::span<const AviUtl_Tempo_Segment> Build(const Key& key, double maxTimeSec, BpmFn&& bpmAt) {
        const double frameLen = 1.0 / key.framesPerSec;
        int32_t segmentCount = static_cast<int32_t>(std::ceil(maxTimeSec * key.framesPerSec)) + 1;
        segmentCount = std::max(1, segmentCount);

        m_segments.resize(std::min(m_segments.size(), m_prefixCount));

        int32_t nFull = 0;
        if (frameLen > 0.0 && std::isfinite(maxTimeSec / frameLen)) {
            const double q = std::floor(maxTimeSec / frameLen);
            nFull = q < 0.0 ? 0 : (q > 2.0e9 ? 2'000'000'000 : static_cast<int32_t>(q));
            while (nFull > 0 && !(static_cast<double>(nFull) * frameLen <= maxTimeSec)) --nFull;
            while (nFull < 2'000'000'000 && static_cast<double>(nFull + 1) * frameLen <= maxTimeSec) ++nFull;
        }
        nFull = std::min(nFull, segmentCount - 1);

        const bool reusable = m_valid && m_key == key && maxTimeSec > m_lastMax && !m_segments.empty() && ProbesMatch(bpmAt, key);
        if (!reusable) {
            m_segments.clear();
            m_prefixCount = 0;
        }
        m_valid = false;

        if (m_segments.empty()) m_segments.push_back({ 0.0, 0.0, Rate(bpmAt(0.0), key.tpqn) });
        for (int32_t i = static_cast<int32_t>(m_segments.size()); i <= nFull; ++i) AppendAt(static_cast<double>(i) * frameLen, bpmAt, key.tpqn);
        m_prefixCount = m_segments.size();
        for (int32_t i = nFull + 1; i < segmentCount; ++i) AppendAt(std::min(static_cast<double>(i) * frameLen, maxTimeSec), bpmAt, key.tpqn);

        m_key = key;
        m_lastMax = maxTimeSec;
        SetProbes(bpmAt, key);
        m_valid = true;
        return m_segments;
    }

    void Invalidate() noexcept { m_valid = false; }

  private:
    static double Clamp(double bpm) noexcept { return bpm < 0.1 ? 0.1 : bpm; }

    static double Rate(double bpm, int32_t tpqn) noexcept { return Clamp(bpm) * tpqn / 60.0; }

    template <typename BpmFn>
    void AppendAt(double t, BpmFn& bpmAt, int32_t tpqn) {
        const AviUtl_Tempo_Segment& last = m_segments.back();
        const double cum = last.start_tick + (t - last.start_time) * last.ticks_per_sec;
        m_segments.push_back({ t, cum, Rate(bpmAt(t), tpqn) });
    }

    template <typename BpmFn>
    bool ProbesMatch(BpmFn& bpmAt, const Key& key) const {
        const double frameLen = 1.0 / key.framesPerSec;
        for (int32_t k = 0; k < m_probeCount; ++k)
            if (Rate(bpmAt(m_probeIdx[k] == 0 ? 0.0 : static_cast<double>(m_probeIdx[k]) * frameLen), key.tpqn) != m_probeRate[k]) return false;
        return true;
    }

    template <typename BpmFn>
    void SetProbes(BpmFn& bpmAt, const Key& key) {
        const double frameLen = 1.0 / key.framesPerSec;
        m_probeCount = 0;
        const size_t last = m_prefixCount > 0 ? m_prefixCount - 1 : 0;
        const size_t idx[3] = { 0, last / 2, last };
        for (size_t v : idx) {
            bool dup = false;
            for (int32_t k = 0; k < m_probeCount; ++k) dup = dup || m_probeIdx[k] == v;
            if (dup) continue;
            m_probeIdx[m_probeCount] = v;
            m_probeRate[m_probeCount] = Rate(bpmAt(v == 0 ? 0.0 : static_cast<double>(v) * frameLen), key.tpqn);
            ++m_probeCount;
        }
    }

    std::vector<AviUtl_Tempo_Segment> m_segments;
    size_t m_prefixCount = 0;
    bool m_valid = false;
    Key m_key;
    double m_lastMax = 0.0;
    int32_t m_probeCount = 0;
    size_t m_probeIdx[3] = {};
    double m_probeRate[3] = {};
};
