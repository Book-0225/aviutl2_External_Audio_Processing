#pragma once
#include "Avx2Utils.h"
#include "MidiParser.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <optional>
#include <span>
#include <utility>
#include <vector>

namespace visualizer {

[[nodiscard]] constexpr PIXEL_RGBA HsvToRgb(double h, double s, double v, uint8_t a = 255) noexcept {
    double r = 0, g = 0, b = 0;
    if (s == 0) {
        r = g = b = v;
    } else {
        const int32_t i = static_cast<int32_t>(h / 60.0);
        const double f = (h / 60.0) - i;
        const double p = v * (1.0 - s);
        const double q = v * (1.0 - s * f);
        const double t = v * (1.0 - s * (1.0 - f));
        switch (i % 6) {
            case 0:
                r = v;
                g = t;
                b = p;
                break;
            case 1:
                r = q;
                g = v;
                b = p;
                break;
            case 2:
                r = p;
                g = v;
                b = t;
                break;
            case 3:
                r = p;
                g = q;
                b = v;
                break;
            case 4:
                r = t;
                g = p;
                b = v;
                break;
            case 5:
                r = v;
                g = p;
                b = q;
                break;
        }
    }
    constexpr auto toByte = [](double x) { return static_cast<uint8_t>(x <= 0.0 ? 0.0 : (x >= 1.0 ? 255.0 : x * 255)); };
    return { toByte(r), toByte(g), toByte(b), a };
}

inline void BlendPixel(PIXEL_RGBA* buf, int32_t w, int32_t h, int32_t x, int32_t y, PIXEL_RGBA c) {
    if (x < 0 || y < 0 || x >= w || y >= h) return;
    if (c.a == 0) return;
    PIXEL_RGBA& px = buf[static_cast<size_t>(y) * static_cast<size_t>(w) + static_cast<size_t>(x)];
    if (c.a == 255) {
        px = c;
        return;
    }
    const float alpha = c.a / 255.0f;
    Avx2Utils::detail::BlendOne(px, c, alpha, 1.0f - alpha);
}

inline void DrawBox(PIXEL_RGBA* buf, int32_t w, int32_t h, int32_t x, int32_t y, int32_t rw, int32_t rh, PIXEL_RGBA fillColor, PIXEL_RGBA borderColor, int32_t borderThick, int32_t radius, bool gradient) {
    if (rw <= 0 || rh <= 0) return;
    const int32_t sx = std::max(0, x);
    const int32_t sy = std::max(0, y);
    const int32_t ex = std::min(w, x + rw);
    const int32_t ey = std::min(h, y + rh);
    if (sx >= ex || sy >= ey) return;

    const int32_t r = std::min(radius, std::min(rw / 2, rh / 2));

    if (r <= 0 && borderThick <= 0 && !gradient) {
        for (int32_t iy = sy; iy < ey; ++iy) Avx2Utils::BlendLineRGBAx8(buf, sx, iy, ex - sx, w, h, fillColor);
        return;
    }

    const int32_t r2 = r * r;
    for (int32_t iy = sy; iy < ey; ++iy) {
        for (int32_t ix = sx; ix < ex; ++ix) {
            const int32_t lx = ix - x;
            const int32_t ly = iy - y;

            if (r > 0) {
                int32_t dx = 0, dy = 0;
                if (lx < r) dx = r - lx;
                else if (lx >= rw - r) dx = lx - (rw - r - 1);
                if (ly < r) dy = r - ly;
                else if (ly >= rh - r) dy = ly - (rh - r - 1);
                if (dx > 0 && dy > 0 && dx * dx + dy * dy > r2) continue;
            }

            const bool isBorder = borderThick > 0 && (lx < borderThick || lx >= rw - borderThick || ly < borderThick || ly >= rh - borderThick);
            if (isBorder) {
                BlendPixel(buf, w, h, ix, iy, borderColor);
            } else {
                PIXEL_RGBA fc = fillColor;
                if (gradient) {
                    const float ratio = static_cast<float>(lx) / rw + static_cast<float>(ly) / rh;
                    const float factor = 1.2f - (ratio * 0.4f);
                    fc.r = static_cast<uint8_t>(std::min(255, static_cast<int32_t>(fc.r * factor)));
                    fc.g = static_cast<uint8_t>(std::min(255, static_cast<int32_t>(fc.g * factor)));
                    fc.b = static_cast<uint8_t>(std::min(255, static_cast<int32_t>(fc.b * factor)));
                }
                BlendPixel(buf, w, h, ix, iy, fc);
            }
        }
    }
}

struct MidiTempoSegment {
    double start_tick;
    double start_time_sec;
    double sec_per_tick;
};

[[nodiscard]] constexpr std::vector<MidiTempoSegment> BuildMidiTempoSegments(std::span<const TempoEvent> tempos, uint16_t tpqn) {
    std::vector<MidiTempoSegment> segs;
    const double safeTpqn = (tpqn > 0) ? static_cast<double>(tpqn) : 1.0;
    const double defaultSecPerTick = 500000.0 / (1e6 * safeTpqn);

    const bool hasZero = !tempos.empty() && tempos.front().absoluteTick == 0;
    if (!hasZero) segs.push_back({ 0.0, 0.0, defaultSecPerTick });

    for (const auto& t : tempos) {
        const double tick = static_cast<double>(t.absoluteTick);
        const double secPerTick = static_cast<double>(t.mpqn) / (1e6 * safeTpqn);
        double startTime = 0.0;
        if (!segs.empty()) {
            const double dt = tick - segs.back().start_tick;
            startTime = segs.back().start_time_sec + dt * segs.back().sec_per_tick;
        }
        segs.push_back({ tick, startTime, secPerTick });
    }
    return segs;
}

[[nodiscard]] constexpr const MidiTempoSegment& SegmentAtTick(std::span<const MidiTempoSegment> segs, double tick) noexcept {
    const auto it = std::ranges::upper_bound(segs, tick, {}, &MidiTempoSegment::start_tick);
    return it == segs.begin() ? segs.front() : *(it - 1);
}

[[nodiscard]] constexpr double MidiTickToTime(std::span<const MidiTempoSegment> segs, double tick) noexcept {
    if (segs.empty()) return 0.0;
    const MidiTempoSegment& seg = SegmentAtTick(segs, tick);
    return seg.start_time_sec + (tick - seg.start_tick) * seg.sec_per_tick;
}

struct ProcessedNote {
    uint32_t startTick;
    uint32_t endTick;
    uint8_t pitch;
    uint8_t velocity;
    uint8_t channel;
};

[[nodiscard]] inline std::vector<ProcessedNote> BuildNotes(std::span<const RawMidiEvent> events) {
    struct ActiveInfo {
        uint32_t startTick = 0;
        uint8_t velocity = 0;
        bool active = false;
    };

    std::vector<ProcessedNote> notes;
    std::array<ActiveInfo, 16 * 128> activeNotes{};
    uint32_t lastTick = 0;

    for (const auto& ev : events) {
        const uint8_t statusType = ev.status & 0xF0;
        const uint8_t ch = ev.status & 0x0F;
        const uint8_t note = ev.data1;
        const uint8_t vel = ev.data2;
        lastTick = std::max(lastTick, ev.absoluteTick);
        if (note >= 128) continue;
        ActiveInfo& info = activeNotes[static_cast<size_t>(ch) * 128 + note];

        if (statusType == 0x90 && vel > 0) {
            if (info.active) notes.push_back({ info.startTick, ev.absoluteTick, note, info.velocity, ch });
            info = { ev.absoluteTick, vel, true };
        } else if (statusType == 0x80 || (statusType == 0x90 && vel == 0)) {
            if (info.active) {
                notes.push_back({ info.startTick, ev.absoluteTick, note, info.velocity, ch });
                info.active = false;
            }
        }
    }

    for (size_t i = 0; i < activeNotes.size(); ++i) {
        const ActiveInfo& info = activeNotes[i];
        if (info.active && lastTick > info.startTick)
            notes.push_back({ info.startTick, lastTick, static_cast<uint8_t>(i % 128), info.velocity, static_cast<uint8_t>(i / 128) });
    }
    return notes;
}

class NoteWindowIndex {
  public:
    void Build(const std::vector<ProcessedNote>& notes) {
        const size_t n = notes.size();
        m_prefixMaxEnd.assign(n, 0);
        m_suffixMinStart.assign(n, 0);
        uint32_t maxEnd = 0;
        for (size_t i = 0; i < n; ++i) {
            maxEnd = std::max(maxEnd, notes[i].endTick);
            m_prefixMaxEnd[i] = maxEnd;
        }
        uint32_t minStart = UINT32_MAX;
        for (size_t i = n; i-- > 0;) {
            minStart = std::min(minStart, notes[i].startTick);
            m_suffixMinStart[i] = minStart;
        }
    }

    [[nodiscard]] std::pair<size_t, size_t> Range(int64_t winStart, int64_t winEnd) const noexcept {
        const auto first = std::partition_point(m_prefixMaxEnd.begin(), m_prefixMaxEnd.end(), [&](uint32_t v) { return static_cast<int64_t>(v) <= winStart; });
        const auto last = std::partition_point(m_suffixMinStart.begin(), m_suffixMinStart.end(), [&](uint32_t v) { return static_cast<int64_t>(v) < winEnd; });
        const size_t f = static_cast<size_t>(first - m_prefixMaxEnd.begin());
        const size_t l = static_cast<size_t>(last - m_suffixMinStart.begin());
        return { f, std::max(f, l) };
    }

  private:
    std::vector<uint32_t> m_prefixMaxEnd;
    std::vector<uint32_t> m_suffixMinStart;
};

struct TickWindow {
    int64_t start;
    int64_t end;
};

[[nodiscard]] inline std::optional<TickWindow> VisibleTickWindow(int64_t currentTick, double scrollPos, double zoomT, double axisLen, int32_t pad) noexcept {
    if (!(zoomT > 0.0) || !std::isfinite(zoomT) || !std::isfinite(scrollPos) || !std::isfinite(axisLen)) return std::nullopt;
    const double margin = std::fabs(static_cast<double>(pad)) + 3.0;
    const double tLo = static_cast<double>(currentTick) + (-margin - scrollPos) / zoomT;
    const double tHi = static_cast<double>(currentTick) + (axisLen + margin - scrollPos) / zoomT;
    if (!(std::fabs(tLo) < 1e18) || !(std::fabs(tHi) < 1e18)) return std::nullopt;
    return TickWindow{ static_cast<int64_t>(std::floor(tLo)) - 2, static_cast<int64_t>(std::ceil(tHi)) + 2 };
}

} // namespace visualizer
