#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <mutex>

struct NotesData {
    static constexpr int32_t MAX_PER_ID = 64;

    std::array<int64_t, MAX_PER_ID> effect_id = [] {
        std::array<int64_t, MAX_PER_ID> arr{};
        arr.fill(-1);
        return arr;
    }();

    std::array<uint8_t, MAX_PER_ID> number = {};
    std::array<uint32_t, MAX_PER_ID> update_count = {};
};

class NotesManager {
  public:
    static constexpr int32_t MAX_ID = 64;
    static constexpr int32_t MAX_PER_ID = NotesData::MAX_PER_ID;
    static inline std::array<NotesData, MAX_ID> notes;
    static inline std::array<std::mutex, MAX_ID> notes_mutexes;

    static void PublishNote(int32_t id_idx, int64_t effect_id, uint8_t note) {
        const std::lock_guard lock(notes_mutexes[id_idx]);
        NotesData& data = notes[id_idx];

        auto slot = std::ranges::find(data.effect_id, effect_id);
        if (slot == data.effect_id.end()) slot = std::ranges::find(data.effect_id, int64_t{ -1 });
        if (slot == data.effect_id.end()) return;

        const auto i = static_cast<size_t>(slot - data.effect_id.begin());
        data.effect_id[i] = effect_id;
        data.number[i] = note;
        ++data.update_count[i];
    }
};
