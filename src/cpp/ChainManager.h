#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <mutex>

struct ChainData {
    static constexpr int32_t MAX_PER_ID = 64;

    std::array<int64_t, MAX_PER_ID> effect_id = [] {
        std::array<int64_t, MAX_PER_ID> arr{};
        arr.fill(-1);
        return arr;
    }();
    std::array<float, MAX_PER_ID> level = {};
    std::array<uint32_t, MAX_PER_ID> update_count = {};
};

struct ChainReceiverState {
    std::array<uint32_t, ChainData::MAX_PER_ID> last_update_count = {};
    std::array<int32_t, ChainData::MAX_PER_ID> missed_count = {};
};

class ChainManager {
  public:
    static constexpr int32_t MAX_ID = 64;
    static constexpr int32_t MAX_PER_ID = ChainData::MAX_PER_ID;
    static inline constinit std::array<ChainData, MAX_ID> chains{};
#if !defined(__clang__) && defined(__GNUC__)
    static inline std::array<std::mutex, MAX_ID> chains_mutexes{};
#else
    static inline constinit std::array<std::mutex, MAX_ID> chains_mutexes{};
#endif

    static constexpr int32_t kMissLimit = 10;

    static void PublishLevel(int32_t id_idx, int64_t effect_id, float level) {
        const std::lock_guard lock(chains_mutexes[id_idx]);
        ChainData& chain = chains[id_idx];

        auto slot = std::ranges::find(chain.effect_id, effect_id);
        if (slot == chain.effect_id.end()) slot = std::ranges::find(chain.effect_id, int64_t{ -1 });
        if (slot == chain.effect_id.end()) return;

        const auto i = static_cast<size_t>(slot - chain.effect_id.begin());
        chain.effect_id[i] = effect_id;
        chain.level[i] = level;
        ++chain.update_count[i];
    }

    [[nodiscard]] static double ReadSidechainLevel(int32_t id_idx, ChainReceiverState& rx) {
        const std::lock_guard lock(chains_mutexes[id_idx]);
        ChainData& chain = chains[id_idx];

        double max_level = 0.0;
        for (size_t i = 0; i < static_cast<size_t>(MAX_PER_ID); ++i) {
            double level = 0.0;
            if (chain.effect_id[i] == -1) {
                rx.missed_count[i] = 0;
            } else if (chain.update_count[i] != rx.last_update_count[i]) {
                level = chain.level[i];
                rx.last_update_count[i] = chain.update_count[i];
                rx.missed_count[i] = 0;
            } else {
                if (rx.missed_count[i] < INT32_MAX) ++rx.missed_count[i];
                if (rx.missed_count[i] >= kMissLimit) chain.effect_id[i] = -1;
                if (rx.missed_count[i] <= 1) level = chain.level[i];
            }
            max_level = std::max(max_level, level);
        }
        return max_level;
    }
};
