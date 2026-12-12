#pragma once

#include <numbers>

class OnePoleLPF {
  public:
    float store = 0.0f;
    float a0 = 1.0f;
    float b1 = 0.0f;

    constexpr void set_cutoff(float cutoff, float sample_rate) noexcept {
        if (cutoff >= sample_rate * 0.49f) {
            a0 = 1.0f;
            b1 = 0.0f;
            return;
        }
        const double w = 2.0 * std::numbers::pi * static_cast<double>(cutoff) / static_cast<double>(sample_rate);
        const double costh = 2.0 - std::cos(w);
        b1 = static_cast<float>(costh - std::sqrt(costh * costh - 1.0));
        a0 = 1.0f - b1;
    }

    constexpr void set_damping(float damping) noexcept {
        b1 = damping;
        a0 = 1.0f - b1;
    }

    constexpr float process(float in) noexcept {
        store = in * a0 + store * b1;
        return store;
    }

    constexpr void clear() noexcept {
        store = 0.0f;
    }
};
