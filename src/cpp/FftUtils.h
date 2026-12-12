#pragma once

#include <array>
#include <atomic>
#include <bit>
#include <cassert>
#include <cmath>
#include <complex>
#include <cstdint>
#include <mutex>
#include <numbers>
#include <span>
#include <utility>
#include <vector>

namespace FftUtils {

[[nodiscard]] constexpr bool IsPow2(int32_t n) noexcept {
    return n > 0 && std::has_single_bit(static_cast<uint32_t>(n));
}

[[nodiscard]] constexpr int32_t NextPow2(int32_t n) noexcept {
    assert(n <= (1 << 30));
    return n <= 1 ? 1 : static_cast<int32_t>(std::bit_ceil(static_cast<uint32_t>(n)));
}

namespace detail {

inline void FillTwiddles(std::span<std::complex<float>> out, int32_t n) noexcept {
    for (size_t k = 0; k < out.size(); ++k) {
        const double ang = -2.0 * std::numbers::pi * static_cast<double>(k) / static_cast<double>(n);
        out[k] = std::complex<float>(static_cast<float>(std::cos(ang)), static_cast<float>(std::sin(ang)));
    }
}

template <int32_t N>
[[nodiscard]] constexpr std::array<std::complex<float>, static_cast<size_t>(N / 2)> MakeTwiddles() noexcept {
    std::array<std::complex<float>, static_cast<size_t>(N / 2)> t{};
    FillTwiddles(t, N);
    return t;
}

constexpr void FftCore(std::span<std::complex<float>> data, std::span<const std::complex<float>> tw, bool inverse) noexcept {
    const auto n = static_cast<int32_t>(data.size());

    for (int32_t i = 1, j = 0; i < n; ++i) {
        int32_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(data[static_cast<size_t>(i)], data[static_cast<size_t>(j)]);
    }

    for (int32_t len = 2; len <= n; len <<= 1) {
        const int32_t half = len >> 1;
        const int32_t stride = n / len;
        for (int32_t i = 0; i < n; i += len) {
            for (int32_t j = 0, t = 0; j < half; ++j, t += stride) {
                const float wr = tw[static_cast<size_t>(t)].real();
                const float wi = inverse ? -tw[static_cast<size_t>(t)].imag() : tw[static_cast<size_t>(t)].imag();
                std::complex<float>& a = data[static_cast<size_t>(i + j)];
                std::complex<float>& b = data[static_cast<size_t>(i + j + half)];
                const float vr = b.real() * wr - b.imag() * wi;
                const float vi = b.real() * wi + b.imag() * wr;
                const float ur = a.real();
                const float ui = a.imag();
                a = std::complex<float>(ur + vr, ui + vi);
                b = std::complex<float>(ur - vr, ui - vi);
            }
        }
    }

    if (inverse) {
        const float inv_n = 1.0f / static_cast<float>(n);
        for (std::complex<float>& c : data) c = std::complex<float>(c.real() * inv_n, c.imag() * inv_n);
    }
}

[[nodiscard]] inline std::span<const std::complex<float>> TwiddlesFor(int32_t n) {
    static std::array<std::atomic<const std::vector<std::complex<float>>*>, 32> cache{};
    auto& slot = cache[static_cast<size_t>(std::countr_zero(static_cast<uint32_t>(n)))];

    if (const auto* ready = slot.load(std::memory_order_acquire)) return *ready;

    static std::mutex create_mutex;
    const std::lock_guard lock(create_mutex);
    if (const auto* ready = slot.load(std::memory_order_relaxed)) return *ready;

    auto* table = new std::vector<std::complex<float>>(static_cast<size_t>(n / 2));
    FillTwiddles(*table, n);
    slot.store(table, std::memory_order_release);
    return *table;
}

} // namespace detail

inline void Prepare(int32_t n) {
    if (n >= 2 && IsPow2(n)) (void)detail::TwiddlesFor(n);
}

inline void FftInplace(std::span<std::complex<float>> data, bool inverse) {
    const auto n = static_cast<int32_t>(data.size());
    if (!IsPow2(n)) {
        assert(false && "FftInplace: size must be a power of two");
        return;
    }
    if (n == 1) return;
    detail::FftCore(data, detail::TwiddlesFor(n), inverse);
}

inline void FftInplace(std::complex<float>* data, int32_t n, bool inverse) {
    if (!data || n <= 0) return;
    FftInplace(std::span<std::complex<float>>(data, static_cast<size_t>(n)), inverse);
}

template <int32_t N>
    requires(N >= 1 && (N & (N - 1)) == 0)
constexpr void Fft(std::array<std::complex<float>, static_cast<size_t>(N)>& data, bool inverse = false) noexcept {
    if constexpr (N >= 2) {
        static constexpr auto tw = detail::MakeTwiddles<N>();
        detail::FftCore(data, tw, inverse);
    }
}

} // namespace FftUtils
