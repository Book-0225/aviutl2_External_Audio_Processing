#pragma once
#include "Eap2Common.h"

#include <algorithm>
#include <cstdint>
#include <span>
#include <vector>

struct Time_Signature {
    int32_t numerator;
    int32_t denominator;

    [[nodiscard]] constexpr bool operator==(const Time_Signature&) const = default;
};

struct AviUtl_Tempo_Segment {
    double start_time;
    double start_tick;
    double ticks_per_sec;
};

namespace tempo_detail {
inline constexpr uint16_t kDefaultTpqn = 480;
inline constexpr double kDefaultTempo = 120.0;
inline constexpr int32_t kDefaultDenominator = 4;

[[nodiscard]] constexpr const AviUtl_Tempo_Segment& find_segment(std::span<const AviUtl_Tempo_Segment> segs, double key, double AviUtl_Tempo_Segment::* member) noexcept {
    if (key <= segs.front().*member) return segs.front();
    const auto it = std::ranges::upper_bound(segs, key, {}, member);
    return *(it - 1);
}
} // namespace tempo_detail

inline std::vector<BPM_INFO> get_all_bpm(EDIT_SECTION* edit) {
    if (!edit) return {};
    const int32_t num = edit->get_grid_bpm_list(nullptr, 0, sizeof(BPM_INFO));
    if (num <= 0) return {};
    std::vector<BPM_INFO> list(static_cast<size_t>(num));
    const int32_t got = edit->get_grid_bpm_list(list.data(), num, sizeof(BPM_INFO));
    list.resize(static_cast<size_t>(std::clamp(got, 0, num)));
    std::ranges::stable_sort(list, {}, &BPM_INFO::start);
    return list;
}

[[nodiscard]] constexpr const BPM_INFO* get_bpm_info(std::span<const BPM_INFO> list, double time) noexcept {
    const auto it = std::ranges::upper_bound(list, time, {}, &BPM_INFO::start);
    return it == list.begin() ? nullptr : &*(it - 1);
}

[[nodiscard]] constexpr Time_Signature get_time_signature(const BPM_INFO& info) noexcept {
    return Time_Signature{ info.beat, tempo_detail::kDefaultDenominator };
}

[[nodiscard]] constexpr std::vector<AviUtl_Tempo_Segment> build_aviutl_tempo_segments(std::span<const BPM_INFO> bpm_list, uint16_t tpqn) {
    std::vector<AviUtl_Tempo_Segment> segs;
    if (bpm_list.empty()) return segs;
    segs.reserve(bpm_list.size());

    const double safe_tpqn = (tpqn > 0) ? static_cast<double>(tpqn) : static_cast<double>(tempo_detail::kDefaultTpqn);
    double cum_tick = 0.0;
    for (const BPM_INFO& info : bpm_list) {
        const double start_time = info.start;
        const double tempo = (info.tempo > 0) ? static_cast<double>(info.tempo) : tempo_detail::kDefaultTempo;
        const double ticks_per_sec = tempo / 60.0 * safe_tpqn;
        if (!segs.empty()) {
            const AviUtl_Tempo_Segment& prev = segs.back();
            cum_tick = prev.start_tick + (start_time - prev.start_time) * prev.ticks_per_sec;
        }
        segs.push_back({ start_time, cum_tick, ticks_per_sec });
    }
    return segs;
}

[[nodiscard]] constexpr double aviutl_cumulative_tick(std::span<const AviUtl_Tempo_Segment> segs, double t) noexcept {
    if (segs.empty()) return 0.0;
    const AviUtl_Tempo_Segment& seg = tempo_detail::find_segment(segs, t, &AviUtl_Tempo_Segment::start_time);
    return seg.start_tick + (t - seg.start_time) * seg.ticks_per_sec;
}

[[nodiscard]] constexpr double aviutl_time_at_tick(std::span<const AviUtl_Tempo_Segment> segs, double tick) noexcept {
    if (segs.empty()) return 0.0;
    const AviUtl_Tempo_Segment& seg = tempo_detail::find_segment(segs, tick, &AviUtl_Tempo_Segment::start_tick);
    if (seg.ticks_per_sec <= 0) return seg.start_time;
    return seg.start_time + (tick - seg.start_tick) / seg.ticks_per_sec;
}
