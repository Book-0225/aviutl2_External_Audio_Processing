#pragma once
#include <array>
#include <mutex>

struct ChainData {
    static constexpr int32_t MAX_PER_ID = 64;

  private:
    static constexpr std::array<int64_t, MAX_PER_ID> make_invalid_ids() {
        std::array<int64_t, MAX_PER_ID> arr{};
        arr.fill(-1);
        return arr;
    }

  public:
    std::array<int64_t, MAX_PER_ID> effect_id = make_invalid_ids();
    std::array<float, MAX_PER_ID> level = {};
    std::array<uint32_t, MAX_PER_ID> update_count = {};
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
};
