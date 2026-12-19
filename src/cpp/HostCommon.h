#pragma once
#include <bitset>
#include <cmath>
#include <cstdint>
#include <vector>

namespace host {

template <typename Id, typename Value>
class LatestParamQueue {
  public:
    struct Entry {
        Id id;
        Value value;
    };

    static constexpr size_t kMaxEntries = 8192;

    LatestParamQueue() { m_entries.reserve(256); }

    bool Push(Id id, Value value) {
        for (auto& e : m_entries) {
            if (e.id == id) {
                e.value = value;
                return true;
            }
        }
        if (m_entries.size() >= kMaxEntries) return false;
        m_entries.push_back({ id, value });
        return true;
    }

    [[nodiscard]] bool Empty() const noexcept { return m_entries.empty(); }

    [[nodiscard]] size_t Size() const noexcept { return m_entries.size(); }

    [[nodiscard]] const std::vector<Entry>& Entries() const noexcept { return m_entries; }

    void Clear() noexcept { m_entries.clear(); }

  private:
    std::vector<Entry> m_entries;
};

class ActiveNoteSet {
  public:
    static constexpr int32_t kChannels = 16;
    static constexpr int32_t kPitches = 128;

    bool Add(int32_t channel, int32_t pitch) noexcept {
        if (!InRange(channel, pitch)) return false;
        m_bits.set(Index(channel, pitch));
        return true;
    }

    bool Remove(int32_t channel, int32_t pitch) noexcept {
        if (!InRange(channel, pitch)) return false;
        m_bits.reset(Index(channel, pitch));
        return true;
    }

    [[nodiscard]] bool Contains(int32_t channel, int32_t pitch) const noexcept {
        return InRange(channel, pitch) && m_bits.test(Index(channel, pitch));
    }

    [[nodiscard]] bool Empty() const noexcept { return m_bits.none(); }

    [[nodiscard]] size_t Size() const noexcept { return m_bits.count(); }

    void Clear() noexcept { m_bits.reset(); }

    template <typename F>
    void ForEach(F&& f) const {
        if (m_bits.none()) return;
        for (int32_t ch = 0; ch < kChannels; ++ch)
            for (int32_t p = 0; p < kPitches; ++p)
                if (m_bits.test(Index(ch, p))) f(ch, p);
    }

  private:
    static constexpr bool InRange(int32_t channel, int32_t pitch) noexcept {
        return channel >= 0 && channel < kChannels && pitch >= 0 && pitch < kPitches;
    }

    static constexpr size_t Index(int32_t channel, int32_t pitch) noexcept {
        return static_cast<size_t>(channel) * kPitches + static_cast<size_t>(pitch);
    }

    std::bitset<kChannels * kPitches> m_bits;
};

struct Transport {
    bool tempoValid = false;
    bool timeSigValid = false;
    bool barValid = false;
    double tempo = 0.0;
    double projectTimeMusic = 0.0;
    double barPositionMusic = 0.0;
    double cycleStartMusic = 0.0;
    double cycleEndMusic = 0.0;
    int32_t timeSigNumerator = 0;
    int32_t timeSigDenominator = 0;
};

[[nodiscard]] inline Transport MakeTransport(double sampleRate, int64_t sampleIndex, double bpm, int32_t tsNum, int32_t tsDenom) noexcept {
    Transport t;
    t.timeSigValid = tsNum > 0 && tsDenom > 0;
    if (t.timeSigValid) {
        t.timeSigNumerator = tsNum;
        t.timeSigDenominator = tsDenom;
    }
    const bool bpmOk = std::isfinite(bpm) && bpm > 0.0 && std::isfinite(sampleRate) && sampleRate > 0.0;
    if (!bpmOk) return t;

    t.tempoValid = true;
    t.tempo = bpm;
    const double samplesPerBeat = (sampleRate * 60.0) / bpm;
    const double ppq = static_cast<double>(sampleIndex) / samplesPerBeat;
    t.projectTimeMusic = ppq;
    if (t.timeSigValid) {
        const double quarterNotesPerBar = static_cast<double>(tsNum) * 4.0 / static_cast<double>(tsDenom);
        const double barIndex = std::floor(ppq / quarterNotesPerBar);
        t.barValid = true;
        t.barPositionMusic = barIndex * quarterNotesPerBar;
        t.cycleStartMusic = t.barPositionMusic;
        t.cycleEndMusic = t.barPositionMusic + quarterNotesPerBar;
    }
    return t;
}

[[nodiscard]] constexpr int32_t ClampSampleOffset(int32_t offset, int32_t numSamples) noexcept {
    if (numSamples <= 0) return 0;
    if (offset < 0) return 0;
    if (offset >= numSamples) return numSamples - 1;
    return offset;
}

[[nodiscard]] inline double NormalizedToPlain(double normalized, double minValue, double maxValue, bool stepped) noexcept {
    if (!(minValue <= maxValue)) return minValue;
    const double n = std::isfinite(normalized) ? (normalized < 0.0 ? 0.0 : (normalized > 1.0 ? 1.0 : normalized)) : 0.0;
    double v = minValue + n * (maxValue - minValue);
    if (stepped) v = std::round(v);
    return v < minValue ? minValue : (v > maxValue ? maxValue : v);
}

} // namespace host
