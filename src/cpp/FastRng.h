#pragma once
#include <cstdint>

struct FastRNG {
    uint32_t state = 123456789;

    constexpr uint32_t next() noexcept {
        uint32_t x = state;
        x ^= x << 13;
        x ^= x >> 17;
        x ^= x << 5;
        return state = x;
    }

    constexpr float nextFloat() noexcept {
        return (static_cast<float>(next()) * (2.0f / 4294967296.0f)) - 1.0f;
    }
};
