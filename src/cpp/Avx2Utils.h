#pragma once

// clang-format off
#include <windows.h>
#include <cstddef>
#include <cstdint>
// clang-format on
#include "filter2.h"

#include <algorithm>
#include <cassert>
#include <cmath>
#include <complex>
#include <cstring>
#include <immintrin.h>
#include <vector>

#if !defined(__AVX2__)
#error "Avx2Utils.h には AVX2/FMA が必要です (-mavx2 -mfma / /arch:AVX2)"
#endif

namespace Avx2Utils {

namespace detail {

[[nodiscard]] constexpr float MaxPs(float a, float b) noexcept {
    return a > b ? a : b;
}

[[nodiscard]] constexpr float MinPs(float a, float b) noexcept {
    return a < b ? a : b;
}

template <class VecFn, class ScalarFn>
inline void Run(size_t count, VecFn&& vec, ScalarFn&& scalar) {
    size_t i = 0;
    for (; i + 32 <= count; i += 32) {
        vec(i);
        vec(i + 8);
        vec(i + 16);
        vec(i + 24);
    }
    for (; i + 8 <= count; i += 8) vec(i);
    for (; i < count; ++i) scalar(i);
    _mm256_zeroupper();
}

} // namespace detail

inline void CopyBufferAVX2(float* dst, const float* src, size_t count) {
    if (count == 0) return;
    std::memmove(dst, src, count * sizeof(float));
}

inline void FillBufferAVX2(float* out, size_t count, float value) {
    std::fill_n(out, count, value);
}

inline void ScaleBufferAVX2(float* out, const float* in, size_t count, float scale) {
    const __m256 v_scale = _mm256_set1_ps(scale);
    detail::Run(count, [&](size_t i) { _mm256_storeu_ps(out + i, _mm256_mul_ps(_mm256_loadu_ps(in + i), v_scale)); }, [&](size_t i) { out[i] = in[i] * scale; });
}

inline void AccumulateAVX2(float* dst, const float* src, size_t count) {
    detail::Run(count, [&](size_t i) { _mm256_storeu_ps(dst + i, _mm256_add_ps(_mm256_loadu_ps(dst + i), _mm256_loadu_ps(src + i))); }, [&](size_t i) { dst[i] += src[i]; });
}

inline void AccumulateScaledAVX2(float* dst, const float* src, size_t count, float scale) {
    const __m256 v_scale = _mm256_set1_ps(scale);
    detail::Run(count, [&](size_t i) { _mm256_storeu_ps(dst + i, _mm256_fmadd_ps(_mm256_loadu_ps(src + i), v_scale, _mm256_loadu_ps(dst + i))); }, [&](size_t i) { dst[i] = std::fma(src[i], scale, dst[i]); });
}

inline void MultiplyBufferAVX2(float* dst, const float* src, size_t count) {
    detail::Run(count, [&](size_t i) { _mm256_storeu_ps(dst + i, _mm256_mul_ps(_mm256_loadu_ps(dst + i), _mm256_loadu_ps(src + i))); }, [&](size_t i) { dst[i] *= src[i]; });
}

inline void MultiplyBufferAVX2(float* out, const float* src1, const float* src2, size_t count) {
    detail::Run(count, [&](size_t i) { _mm256_storeu_ps(out + i, _mm256_mul_ps(_mm256_loadu_ps(src1 + i), _mm256_loadu_ps(src2 + i))); }, [&](size_t i) { out[i] = src1[i] * src2[i]; });
}

inline void MixAudioAVX2(float* out, const float* in, size_t count, float wet, float dry, float vol) {
    const __m256 v_wet = _mm256_set1_ps(wet);
    const __m256 v_dry = _mm256_set1_ps(dry);
    const __m256 v_vol = _mm256_set1_ps(vol);
    detail::Run(count, [&](size_t i) {
            const __m256 mix = _mm256_fmadd_ps(_mm256_loadu_ps(out + i), v_wet, _mm256_mul_ps(_mm256_loadu_ps(in + i), v_dry));
            _mm256_storeu_ps(out + i, _mm256_mul_ps(mix, v_vol)); }, [&](size_t i) { out[i] = std::fma(out[i], wet, in[i] * dry) * vol; });
}

inline void HardClipAVX2(float* buf, size_t count, float min_val, float max_val) {
    const __m256 v_min = _mm256_set1_ps(min_val);
    const __m256 v_max = _mm256_set1_ps(max_val);
    detail::Run(count, [&](size_t i) { _mm256_storeu_ps(buf + i, _mm256_min_ps(_mm256_max_ps(_mm256_loadu_ps(buf + i), v_min), v_max)); }, [&](size_t i) { buf[i] = detail::MinPs(detail::MaxPs(buf[i], min_val), max_val); });
}

inline void SwapChannelsAVX2(float* bufL, float* bufR, size_t count) {
    detail::Run(count, [&](size_t i) {
            const __m256 l = _mm256_loadu_ps(bufL + i);
            const __m256 r = _mm256_loadu_ps(bufR + i);
            _mm256_storeu_ps(bufL + i, r);
            _mm256_storeu_ps(bufR + i, l); }, [&](size_t i) { std::swap(bufL[i], bufR[i]); });
}

inline void InvertBufferAVX2(float* buf, size_t count) {
    const __m256 v_neg = _mm256_set1_ps(-1.0f);
    detail::Run(count, [&](size_t i) { _mm256_storeu_ps(buf + i, _mm256_mul_ps(_mm256_loadu_ps(buf + i), v_neg)); }, [&](size_t i) { buf[i] = -buf[i]; });
}

inline void MatrixMixStereoAVX2(float* outL, float* outR, const float* inL, const float* inR, size_t count, float cLL, float cRL, float cLR, float cRR) {
    const __m256 v_cLL = _mm256_set1_ps(cLL);
    const __m256 v_cRL = _mm256_set1_ps(cRL);
    const __m256 v_cLR = _mm256_set1_ps(cLR);
    const __m256 v_cRR = _mm256_set1_ps(cRR);
    detail::Run(count, [&](size_t i) {
            const __m256 l = _mm256_loadu_ps(inL + i);
            const __m256 r = _mm256_loadu_ps(inR + i);
            _mm256_storeu_ps(outL + i, _mm256_fmadd_ps(l, v_cLL, _mm256_mul_ps(r, v_cRL)));
            _mm256_storeu_ps(outR + i, _mm256_fmadd_ps(l, v_cLR, _mm256_mul_ps(r, v_cRR))); }, [&](size_t i) {
            const float l = inL[i], r = inR[i];
            outL[i] = std::fma(l, cLL, r * cRL);
            outR[i] = std::fma(l, cLR, r * cRR); });
}

inline void ReadRingBufferAVX2(float* dst, const std::vector<float>& buf, int32_t buf_size, int32_t read_pos, int32_t count) {
    if (read_pos < 0) read_pos += buf_size;
    assert(count >= 0 && count <= buf_size && read_pos >= 0 && read_pos < buf_size);

    int32_t first_chunk = count;
    if (read_pos + count > buf_size) first_chunk = buf_size - read_pos;
    CopyBufferAVX2(dst, buf.data() + read_pos, static_cast<size_t>(first_chunk));
    if (first_chunk < count) CopyBufferAVX2(dst + first_chunk, buf.data(), static_cast<size_t>(count - first_chunk));
}

inline void WriteRingBufferAVX2(std::vector<float>& buf, const float* src, int32_t buf_size, int32_t write_pos, int32_t count) {
    assert(count >= 0 && count <= buf_size && write_pos >= 0 && write_pos < buf_size);
    int32_t first_chunk = count;
    if (write_pos + count > buf_size) first_chunk = buf_size - write_pos;
    CopyBufferAVX2(buf.data() + write_pos, src, static_cast<size_t>(first_chunk));
    if (first_chunk < count) CopyBufferAVX2(buf.data(), src + first_chunk, static_cast<size_t>(count - first_chunk));
}

inline void SoftClipTanhAVX2(float* buf, size_t count, float drive_gain) {
    const __m256 v_gain = _mm256_set1_ps(drive_gain);
    const __m256 v_3 = _mm256_set1_ps(3.0f);
    const __m256 v_neg3 = _mm256_set1_ps(-3.0f);
    const __m256 v_1 = _mm256_set1_ps(1.0f);
    const __m256 v_neg0 = _mm256_set1_ps(-0.0f);
    detail::Run(count, [&](size_t i) {
            __m256 x = _mm256_mul_ps(_mm256_loadu_ps(buf + i), v_gain);
            x = _mm256_min_ps(_mm256_max_ps(x, v_neg3), v_3);
            const __m256 denom = _mm256_add_ps(v_1, _mm256_andnot_ps(v_neg0, x));
            _mm256_storeu_ps(buf + i, _mm256_div_ps(x, denom)); }, [&](size_t i) {
            const float x = detail::MinPs(detail::MaxPs(buf[i] * drive_gain, -3.0f), 3.0f);
            buf[i] = x / (1.0f + std::abs(x)); });
}

inline void FuzzShapeAVX2(float* buf, size_t count, float drive) {
    const float drive_scale = 1.0f + drive * 10.0f;
    const __m256 v_drive_scale = _mm256_set1_ps(drive_scale);
    const __m256 v_max = _mm256_set1_ps(0.8f);
    const __m256 v_min = _mm256_set1_ps(-0.8f);
    detail::Run(count, [&](size_t i) {
            __m256 x = _mm256_mul_ps(_mm256_loadu_ps(buf + i), v_drive_scale);
            x = _mm256_max_ps(_mm256_min_ps(x, v_max), v_min);
            _mm256_storeu_ps(buf + i, x); }, [&](size_t i) { buf[i] = detail::MaxPs(detail::MinPs(buf[i] * drive_scale, 0.8f), -0.8f); });
}

inline void QuantizeAVX2(float* buf, size_t count, float step_size) {
    const float inv_step = 1.0f / step_size;
    const __m256 v_step = _mm256_set1_ps(step_size);
    const __m256 v_inv_step = _mm256_set1_ps(inv_step);
    detail::Run(count, [&](size_t i) {
            const __m256 x = _mm256_floor_ps(_mm256_mul_ps(_mm256_loadu_ps(buf + i), v_inv_step));
            _mm256_storeu_ps(buf + i, _mm256_mul_ps(x, v_step)); }, [&](size_t i) { buf[i] = std::floor(buf[i] * inv_step) * step_size; });
}

[[nodiscard]] inline float GetPeakAbsAVX2(const float* src, size_t count) {
    size_t i = 0;
    const __m256 v_sign_mask = _mm256_set1_ps(-0.0f);
    __m256 v_max0 = _mm256_setzero_ps();
    __m256 v_max1 = _mm256_setzero_ps();
    __m256 v_max2 = _mm256_setzero_ps();
    __m256 v_max3 = _mm256_setzero_ps();

    for (; i + 32 <= count; i += 32) {
        v_max0 = _mm256_max_ps(v_max0, _mm256_andnot_ps(v_sign_mask, _mm256_loadu_ps(src + i)));
        v_max1 = _mm256_max_ps(v_max1, _mm256_andnot_ps(v_sign_mask, _mm256_loadu_ps(src + i + 8)));
        v_max2 = _mm256_max_ps(v_max2, _mm256_andnot_ps(v_sign_mask, _mm256_loadu_ps(src + i + 16)));
        v_max3 = _mm256_max_ps(v_max3, _mm256_andnot_ps(v_sign_mask, _mm256_loadu_ps(src + i + 24)));
    }
    __m256 v_max = _mm256_max_ps(_mm256_max_ps(v_max0, v_max1), _mm256_max_ps(v_max2, v_max3));
    for (; i + 8 <= count; i += 8)
        v_max = _mm256_max_ps(v_max, _mm256_andnot_ps(v_sign_mask, _mm256_loadu_ps(src + i)));

    alignas(32) float temp[8];
    _mm256_store_ps(temp, v_max);
    float max_val = 0.0f;
    for (const float t : temp)
        if (t > max_val) max_val = t;

    for (; i < count; ++i) max_val = std::max(max_val, std::abs(src[i]));
    _mm256_zeroupper();
    return max_val;
}

inline void EnvelopeFollowerAVX2(float* envelope, const float* input, size_t count, float attack_coeff, float release_coeff) {
    const float one_m_attack = 1.0f - attack_coeff;
    const float one_m_release = 1.0f - release_coeff;
    const __m256 v_attack = _mm256_set1_ps(attack_coeff);
    const __m256 v_release = _mm256_set1_ps(release_coeff);
    const __m256 v_one_m_attack = _mm256_set1_ps(one_m_attack);
    const __m256 v_one_m_release = _mm256_set1_ps(one_m_release);
    detail::Run(count, [&](size_t i) {
            const __m256 v_env = _mm256_loadu_ps(envelope + i);
            const __m256 v_in = _mm256_loadu_ps(input + i);
            const __m256 v_cmp = _mm256_cmp_ps(v_in, v_env, _CMP_GT_OS);
            const __m256 v_attack_result = _mm256_fmadd_ps(v_env, v_attack, _mm256_mul_ps(v_in, v_one_m_attack));
            const __m256 v_release_result = _mm256_fmadd_ps(v_env, v_release, _mm256_mul_ps(v_in, v_one_m_release));
            _mm256_storeu_ps(envelope + i, _mm256_blendv_ps(v_release_result, v_attack_result, v_cmp)); }, [&](size_t i) {
            const float env = envelope[i], in = input[i];
            envelope[i] = (in > env) ? std::fma(env, attack_coeff, in * one_m_attack) : std::fma(env, release_coeff, in * one_m_release); });
}

inline void AbsAVX2(float* out, const float* in, size_t count) {
    const __m256 v_mask = _mm256_set1_ps(-0.0f);
    detail::Run(count, [&](size_t i) { _mm256_storeu_ps(out + i, _mm256_andnot_ps(v_mask, _mm256_loadu_ps(in + i))); }, [&](size_t i) { out[i] = std::abs(in[i]); });
}

inline void MaxBufferAVX2(float* out, const float* src1, const float* src2, size_t count) {
    detail::Run(count, [&](size_t i) { _mm256_storeu_ps(out + i, _mm256_max_ps(_mm256_loadu_ps(src1 + i), _mm256_loadu_ps(src2 + i))); }, [&](size_t i) { out[i] = detail::MaxPs(src1[i], src2[i]); });
}

inline void ThresholdAVX2(float* out, const float* in, size_t count, float threshold) {
    const __m256 v_threshold = _mm256_set1_ps(threshold);
    const __m256 v_one = _mm256_set1_ps(1.0f);
    const __m256 v_zero = _mm256_setzero_ps();
    detail::Run(count, [&](size_t i) {
            const __m256 cmp = _mm256_cmp_ps(_mm256_loadu_ps(in + i), v_threshold, _CMP_GT_OS);
            _mm256_storeu_ps(out + i, _mm256_blendv_ps(v_zero, v_one, cmp)); }, [&](size_t i) { out[i] = in[i] > threshold ? 1.0f : 0.0f; });
}

inline void PeakDetectStereoAVX2(float* out_peak, const float* inL, const float* inR, size_t count) {
    const __m256 v_sign_mask = _mm256_set1_ps(-0.0f);
    detail::Run(count, [&](size_t i) {
            const __m256 vL = _mm256_andnot_ps(v_sign_mask, _mm256_loadu_ps(inL + i));
            const __m256 vR = _mm256_andnot_ps(v_sign_mask, _mm256_loadu_ps(inR + i));
            _mm256_storeu_ps(out_peak + i, _mm256_max_ps(vL, vR)); }, [&](size_t i) { out_peak[i] = detail::MaxPs(std::abs(inL[i]), std::abs(inR[i])); });
}

struct ParticleBatchParams {
    int32_t start_idx;
    int32_t countPerStep;
    int32_t k_min;
    float emissionInterval;
    float timeSinceStart;
    uint32_t baseSeed;
    float cx, cy;
    int32_t scrollMode;
    float gravity;
    float particleLife;
};

inline int32_t ComputeParticleBatchAVX2(const ParticleBatchParams& p, float* out_x, float* out_y, float* out_age) {
    __m256 v_gravity = _mm256_set1_ps(p.gravity);
    __m256 v_life = _mm256_set1_ps(p.particleLife);
    __m256 v_zero = _mm256_setzero_ps();
    __m256 v_cx = _mm256_set1_ps(p.cx);
    __m256 v_cy = _mm256_set1_ps(p.cy);
    __m256i v_idx = _mm256_setr_epi32(p.start_idx, p.start_idx + 1, p.start_idx + 2, p.start_idx + 3, p.start_idx + 4, p.start_idx + 5, p.start_idx + 6, p.start_idx + 7);
    __m256 v_idx_ps = _mm256_cvtepi32_ps(v_idx);
    __m256 v_count_ps = _mm256_cvtepi32_ps(_mm256_set1_epi32(p.countPerStep));
    __m256 v_k_rel_ps = _mm256_floor_ps(_mm256_div_ps(v_idx_ps, v_count_ps));
    __m256i v_k_rel_i = _mm256_cvtps_epi32(v_k_rel_ps);
    __m256i v_k_i = _mm256_add_epi32(_mm256_set1_epi32(p.k_min), v_k_rel_i);
    __m256i v_count_i = _mm256_set1_epi32(p.countPerStep);
    __m256i v_p_i = _mm256_sub_epi32(v_idx, _mm256_mullo_epi32(v_k_rel_i, v_count_i));
    __m256 v_k_ps = _mm256_cvtepi32_ps(v_k_i);
    __m256 v_emitTime = _mm256_mul_ps(v_k_ps, _mm256_set1_ps(p.emissionInterval));
    __m256 v_age = _mm256_sub_ps(_mm256_set1_ps(p.timeSinceStart), v_emitTime);
    __m256i v_baseSeed = _mm256_set1_epi32(p.baseSeed);
    __m256i v_seed = _mm256_add_epi32(v_baseSeed, _mm256_mullo_epi32(v_k_i, _mm256_set1_epi32(7193)));
    v_seed = _mm256_add_epi32(v_seed, _mm256_mullo_epi32(v_p_i, _mm256_set1_epi32(31337)));
    v_seed = _mm256_xor_si256(v_seed, _mm256_slli_epi32(v_seed, 13));
    v_seed = _mm256_xor_si256(v_seed, _mm256_srli_epi32(v_seed, 17));
    v_seed = _mm256_xor_si256(v_seed, _mm256_slli_epi32(v_seed, 5));
    __m256 v_rand1 = _mm256_mul_ps(_mm256_cvtepi32_ps(_mm256_and_si256(v_seed, _mm256_set1_epi32(0xFFFFFF))), _mm256_set1_ps(1.0f / 16777215.0f));
    v_seed = _mm256_xor_si256(v_seed, _mm256_slli_epi32(v_seed, 13));
    v_seed = _mm256_xor_si256(v_seed, _mm256_srli_epi32(v_seed, 17));
    v_seed = _mm256_xor_si256(v_seed, _mm256_slli_epi32(v_seed, 5));
    __m256 v_rand2 = _mm256_mul_ps(_mm256_cvtepi32_ps(_mm256_and_si256(v_seed, _mm256_set1_epi32(0xFFFFFF))), _mm256_set1_ps(1.0f / 16777215.0f));
    v_seed = _mm256_xor_si256(v_seed, _mm256_slli_epi32(v_seed, 13));
    v_seed = _mm256_xor_si256(v_seed, _mm256_srli_epi32(v_seed, 17));
    v_seed = _mm256_xor_si256(v_seed, _mm256_slli_epi32(v_seed, 5));
    __m256 v_rand3 = _mm256_mul_ps(_mm256_cvtepi32_ps(_mm256_and_si256(v_seed, _mm256_set1_epi32(0xFFFFFF))), _mm256_set1_ps(1.0f / 16777215.0f));
    __m256 v_one = _mm256_set1_ps(1.0f);
    __m256 v_two = _mm256_set1_ps(2.0f);
    __m256 v_rx = _mm256_sub_ps(_mm256_mul_ps(v_rand1, v_two), v_one);
    __m256 v_ry = _mm256_sub_ps(_mm256_mul_ps(v_rand2, v_two), v_one);
    __m256 v_lenSq = _mm256_add_ps(_mm256_mul_ps(v_rx, v_rx), _mm256_mul_ps(v_ry, v_ry));
    __m256 v_invLen = _mm256_rsqrt_ps(_mm256_add_ps(v_lenSq, _mm256_set1_ps(1e-6f)));
    __m256 v_speed = _mm256_add_ps(_mm256_set1_ps(50.0f), _mm256_mul_ps(v_rand3, _mm256_set1_ps(250.0f)));
    __m256 v_vx = _mm256_mul_ps(v_rx, _mm256_mul_ps(v_invLen, v_speed));
    __m256 v_vy = _mm256_mul_ps(v_ry, _mm256_mul_ps(v_invLen, v_speed));
    __m256 v_px = _mm256_add_ps(v_cx, _mm256_mul_ps(v_vx, v_age));
    __m256 v_py = _mm256_add_ps(v_cy, _mm256_mul_ps(v_vy, v_age));
    __m256 v_g_delta = _mm256_mul_ps(_mm256_set1_ps(0.5f), _mm256_mul_ps(v_gravity, _mm256_mul_ps(v_age, v_age)));
    if (p.scrollMode == 3) v_py = _mm256_sub_ps(v_py, v_g_delta);
    else v_py = _mm256_add_ps(v_py, v_g_delta);
    __m256 v_mask = _mm256_and_ps(
        _mm256_cmp_ps(v_age, v_zero, _CMP_GT_OQ),
        _mm256_cmp_ps(v_age, v_life, _CMP_LT_OQ));
    _mm256_storeu_ps(out_x, v_px);
    _mm256_storeu_ps(out_y, v_py);
    _mm256_storeu_ps(out_age, v_age);
    _mm256_zeroupper();
    return _mm256_movemask_ps(v_mask);
}

inline void FillBufferRGBAx8(PIXEL_RGBA* buf, size_t pixelCount, PIXEL_RGBA color) {
    std::fill_n(buf, pixelCount, color);
}

namespace detail {

inline void BlendOne(PIXEL_RGBA& px, PIXEL_RGBA color, float alpha, float invAlpha) {
    const PIXEL_RGBA bg = px;
    px.r = static_cast<uint8_t>(color.r * alpha + bg.r * invAlpha);
    px.g = static_cast<uint8_t>(color.g * alpha + bg.g * invAlpha);
    px.b = static_cast<uint8_t>(color.b * alpha + bg.b * invAlpha);
    px.a = static_cast<uint8_t>(std::min(255, static_cast<int32_t>(bg.a + color.a)));
}

inline void BlendRow8(PIXEL_RGBA* p, PIXEL_RGBA color, __m256 v_alpha, __m256 v_invAlpha) {
    const __m256i v_ff = _mm256_set1_epi32(0xFF);
    const __m256i px = _mm256_loadu_si256(reinterpret_cast<const __m256i*>(p));
    const __m256 bgr = _mm256_cvtepi32_ps(_mm256_and_si256(px, v_ff));
    const __m256 bgg = _mm256_cvtepi32_ps(_mm256_and_si256(_mm256_srli_epi32(px, 8), v_ff));
    const __m256 bgb = _mm256_cvtepi32_ps(_mm256_and_si256(_mm256_srli_epi32(px, 16), v_ff));
    const __m256 bga = _mm256_cvtepi32_ps(_mm256_srli_epi32(px, 24));
    const __m256 outr = _mm256_add_ps(_mm256_mul_ps(_mm256_set1_ps(static_cast<float>(color.r)), v_alpha), _mm256_mul_ps(bgr, v_invAlpha));
    const __m256 outg = _mm256_add_ps(_mm256_mul_ps(_mm256_set1_ps(static_cast<float>(color.g)), v_alpha), _mm256_mul_ps(bgg, v_invAlpha));
    const __m256 outb = _mm256_add_ps(_mm256_mul_ps(_mm256_set1_ps(static_cast<float>(color.b)), v_alpha), _mm256_mul_ps(bgb, v_invAlpha));
    const __m256 outa = _mm256_min_ps(_mm256_set1_ps(255.0f), _mm256_add_ps(bga, _mm256_set1_ps(static_cast<float>(color.a))));

    __m256i out = _mm256_cvttps_epi32(outr);
    out = _mm256_or_si256(out, _mm256_slli_epi32(_mm256_cvttps_epi32(outg), 8));
    out = _mm256_or_si256(out, _mm256_slli_epi32(_mm256_cvttps_epi32(outb), 16));
    out = _mm256_or_si256(out, _mm256_slli_epi32(_mm256_cvttps_epi32(outa), 24));
    _mm256_storeu_si256(reinterpret_cast<__m256i*>(p), out);
}

} // namespace detail

inline void BlendPixelBatchAVX2(PIXEL_RGBA* buf, const int32_t* xs, const int32_t* ys, int32_t count, int32_t imgW, int32_t imgH, PIXEL_RGBA col) {
    if (count <= 0 || col.a == 0) return;
    const float alpha = col.a / 255.0f;
    const float invAlpha = 1.0f - alpha;
    for (int32_t k = 0; k < count; ++k) {
        const int32_t x = xs[k];
        const int32_t y = ys[k];
        if (x < 0 || y < 0 || x >= imgW || y >= imgH) continue;
        PIXEL_RGBA& px = buf[static_cast<size_t>(y) * static_cast<size_t>(imgW) + static_cast<size_t>(x)];
        if (col.a == 255) px = col;
        else detail::BlendOne(px, col, alpha, invAlpha);
    }
}

inline void BlendPointsAVX2(PIXEL_RGBA* img, int32_t imgW, int32_t imgH, const float* px, const float* py, const float* ages, int32_t count, PIXEL_RGBA color, float particleLife) {
    if (count <= 0) return;
    count = std::min(count, 8);
    __m256 v_life = _mm256_set1_ps(particleLife);
    __m256 v_zero = _mm256_setzero_ps();
    __m256 v_one = _mm256_set1_ps(1.0f);
    __m256 v_alpha_scale = _mm256_set1_ps(color.a / 255.0f);
    __m256 v_px = _mm256_loadu_ps(px);
    __m256 v_py = _mm256_loadu_ps(py);
    __m256 v_age = _mm256_loadu_ps(ages);
    __m256 v_valid_lo = _mm256_cmp_ps(v_age, v_zero, _CMP_GT_OQ);
    __m256 v_valid_hi = _mm256_cmp_ps(v_age, v_life, _CMP_LT_OQ);
    __m256 v_valid = _mm256_and_ps(v_valid_lo, v_valid_hi);
    int32_t valid_mask = _mm256_movemask_ps(v_valid);
    __m256 v_age_norm = _mm256_div_ps(v_age, v_life);
    __m256 v_alpha = _mm256_mul_ps(_mm256_sub_ps(v_one, v_age_norm), v_alpha_scale);
    __m256 v_cr = _mm256_set1_ps(static_cast<float>(color.r));
    __m256 v_cg = _mm256_set1_ps(static_cast<float>(color.g));
    __m256 v_cb = _mm256_set1_ps(static_cast<float>(color.b));
    __m256 v_r = _mm256_mul_ps(v_cr, v_alpha);
    __m256 v_g = _mm256_mul_ps(v_cg, v_alpha);
    __m256 v_b = _mm256_mul_ps(v_cb, v_alpha);

    alignas(32) float pxs[8], pys[8], rx[8], gx[8], bx[8], ax[8];
    _mm256_store_ps(pxs, v_px);
    _mm256_store_ps(pys, v_py);
    _mm256_store_ps(rx, v_r);
    _mm256_store_ps(gx, v_g);
    _mm256_store_ps(bx, v_b);
    _mm256_store_ps(ax, v_alpha);

    for (int32_t k = 0; k < count; ++k) {
        if (!((valid_mask >> k) & 1)) continue;
        if (!(pxs[k] > -1.0f && pxs[k] < static_cast<float>(imgW))) continue;
        if (!(pys[k] > -1.0f && pys[k] < static_cast<float>(imgH))) continue;
        const int32_t ix = static_cast<int32_t>(pxs[k]);
        const int32_t iy = static_cast<int32_t>(pys[k]);
        float alpha = ax[k];
        float lifeRatio = ages[k] / particleLife;
        int32_t pSize = static_cast<int32_t>(3.0f * (1.0f - lifeRatio) + 1.0f);
        if (pSize < 1) pSize = 1;
        float invA = 1.0f - alpha;
        for (int32_t dy = 0; dy < pSize; ++dy) {
            int32_t yy = iy + dy;
            if (yy >= imgH) break;
            int32_t base = yy * imgW;
            for (int32_t dx = 0; dx < pSize; ++dx) {
                int32_t xx = ix + dx;
                if (xx >= imgW) break;
                int32_t idx = base + xx;
                PIXEL_RGBA src = img[idx];
                PIXEL_RGBA out;
                out.r = static_cast<uint8_t>(rx[k] + src.r * invA);
                out.g = static_cast<uint8_t>(gx[k] + src.g * invA);
                out.b = static_cast<uint8_t>(bx[k] + src.b * invA);
                out.a = static_cast<uint8_t>(std::min(255, static_cast<int32_t>(src.a + color.a * alpha)));
                img[idx] = out;
            }
        }
    }
    _mm256_zeroupper();
}

inline void ComputeRingAlphaMaskAVX2(float* outAlpha, int32_t rectX, int32_t rectY, int32_t rectW, int32_t rectH, int32_t imgW, int32_t imgH, float cx, float cy, float radius, float thickness) {
    if (rectW <= 0 || rectH <= 0) return;
    float rOut = radius;
    float rIn = (radius - thickness);
    if (rIn < 0.0f) rIn = 0.0f;
    float rOut2 = rOut * rOut;
    float rIn2 = rIn * rIn;

    constexpr int32_t simdWidth = 8;
    __m256 v_cx = _mm256_set1_ps(cx);
    __m256 v_rOut2 = _mm256_set1_ps(rOut2);
    __m256 v_rIn2 = _mm256_set1_ps(rIn2);
    __m256 v_one = _mm256_set1_ps(1.0f);
    const __m256 v_iota = _mm256_setr_ps(0.0f, 1.0f, 2.0f, 3.0f, 4.0f, 5.0f, 6.0f, 7.0f);

    for (int32_t yy = 0; yy < rectH; ++yy) {
        int32_t y = rectY + yy;
        float dy = static_cast<float>(y) - cy;
        __m256 v_dy = _mm256_set1_ps(dy);
        __m256 v_dy2 = _mm256_mul_ps(v_dy, v_dy);

        int32_t xx = 0;
        for (; xx <= rectW - simdWidth; xx += simdWidth) {
            __m256 v_x = _mm256_add_ps(_mm256_set1_ps(static_cast<float>(rectX + xx)), v_iota);
            __m256 v_dx = _mm256_sub_ps(v_x, v_cx);
            __m256 v_dx2 = _mm256_mul_ps(v_dx, v_dx);
            __m256 v_d2 = _mm256_add_ps(v_dx2, v_dy2);
            __m256 v_ge_in = _mm256_cmp_ps(v_d2, v_rIn2, _CMP_GE_OS);
            __m256 v_le_out = _mm256_cmp_ps(v_d2, v_rOut2, _CMP_LE_OS);
            __m256 v_mask = _mm256_and_ps(v_ge_in, v_le_out);
            __m256 v_distOut = _mm256_sub_ps(v_rOut2, v_d2);
            __m256 v_distIn = _mm256_sub_ps(v_d2, v_rIn2);
            __m256 v_alphaOut = _mm256_min_ps(v_one, _mm256_mul_ps(v_distOut, _mm256_set1_ps(0.25f)));
            __m256 v_alphaIn = _mm256_min_ps(v_one, _mm256_mul_ps(v_distIn, _mm256_set1_ps(0.25f)));
            __m256 v_alpha = _mm256_min_ps(v_alphaIn, v_alphaOut);
            v_alpha = _mm256_and_ps(v_alpha, v_mask);

            _mm256_storeu_ps(outAlpha + static_cast<size_t>(yy) * static_cast<size_t>(rectW) + static_cast<size_t>(xx), v_alpha);
        }
        for (; xx < rectW; ++xx) {
            int32_t x = rectX + xx;
            float dx = static_cast<float>(x) - cx;
            float d2 = dx * dx + dy * dy;
            float a = 0.0f;
            if (d2 >= rIn2 && d2 <= rOut2) {
                float distOut = rOut2 - d2;
                float distIn = d2 - rIn2;
                float ao = std::min(1.0f, distOut * 0.25f);
                float ai = std::min(1.0f, distIn * 0.25f);
                a = std::min(ao, ai);
            }
            outAlpha[yy * rectW + xx] = a;
        }
    }
    _mm256_zeroupper();
}

inline void FillLineRGBAx8(PIXEL_RGBA* buf, int32_t startX, int32_t y, int32_t lineLen, int32_t imgW, int32_t imgH, PIXEL_RGBA color) {
    if (lineLen <= 0 || y < 0 || y >= imgH) return;
    const int32_t endX = std::min(startX + lineLen, imgW);
    if (startX >= imgW || endX <= 0) return;
    if (startX < 0) startX = 0;

    PIXEL_RGBA* const row = buf + static_cast<size_t>(y) * static_cast<size_t>(imgW) + static_cast<size_t>(startX);
    std::fill_n(row, static_cast<size_t>(endX - startX), color);
}

inline void BlendLineRGBAx8(PIXEL_RGBA* buf, int32_t startX, int32_t y, int32_t lineLen, int32_t imgW, int32_t imgH, PIXEL_RGBA color) {
    if (lineLen <= 0 || y < 0 || y >= imgH || color.a == 0) return;
    if (color.a == 255) {
        FillLineRGBAx8(buf, startX, y, lineLen, imgW, imgH, color);
        return;
    }

    const int32_t endX = std::min(startX + lineLen, imgW);
    if (startX >= imgW || endX <= 0) return;
    if (startX < 0) startX = 0;

    PIXEL_RGBA* row = buf + static_cast<size_t>(y) * static_cast<size_t>(imgW) + static_cast<size_t>(startX);
    const int32_t remaining = endX - startX;
    const float alpha = color.a / 255.0f;
    const float invAlpha = 1.0f - alpha;
    const __m256 v_alpha = _mm256_set1_ps(alpha);
    const __m256 v_invAlpha = _mm256_set1_ps(invAlpha);

    int32_t i = 0;
    for (; i + 8 <= remaining; i += 8) detail::BlendRow8(row + i, color, v_alpha, v_invAlpha);
    for (; i < remaining; ++i) detail::BlendOne(row[i], color, alpha, invAlpha);
    _mm256_zeroupper();
}

inline void FillVerticalLineRGBAx8(PIXEL_RGBA* buf, int32_t x, int32_t startY, int32_t lineLen, int32_t imgW, int32_t imgH, PIXEL_RGBA color) {
    if (lineLen <= 0 || x < 0 || x >= imgW) return;
    const int32_t endY = std::min(startY + lineLen, imgH);
    if (startY >= imgH || endY <= 0) return;
    if (startY < 0) startY = 0;

    for (int32_t yy = startY; yy < endY; ++yy) buf[static_cast<size_t>(yy) * static_cast<size_t>(imgW) + static_cast<size_t>(x)] = color;
}

inline void BlendVerticalLineRGBAx8(PIXEL_RGBA* buf, int32_t x, int32_t startY, int32_t lineLen, int32_t imgW, int32_t imgH, PIXEL_RGBA color) {
    if (lineLen <= 0 || x < 0 || x >= imgW || color.a == 0) return;
    if (color.a == 255) {
        FillVerticalLineRGBAx8(buf, x, startY, lineLen, imgW, imgH, color);
        return;
    }

    const int32_t endY = std::min(startY + lineLen, imgH);
    if (startY >= imgH || endY <= 0) return;
    if (startY < 0) startY = 0;

    const float alpha = color.a / 255.0f;
    const float invAlpha = 1.0f - alpha;
    for (int32_t yy = startY; yy < endY; ++yy)
        detail::BlendOne(buf[static_cast<size_t>(yy) * static_cast<size_t>(imgW) + static_cast<size_t>(x)], color, alpha, invAlpha);
}

inline void ComplexMulAccumulateAVX2(std::complex<float>* acc, const std::complex<float>* a, const std::complex<float>* b, size_t count) {
    const float* pa = reinterpret_cast<const float*>(a);
    const float* pb = reinterpret_cast<const float*>(b);
    float* pacc = reinterpret_cast<float*>(acc);
    size_t i = 0;
    for (; i + 4 <= count; i += 4) {
        const __m256 va = _mm256_loadu_ps(pa + i * 2);
        const __m256 vb = _mm256_loadu_ps(pb + i * 2);
        const __m256 vacc = _mm256_loadu_ps(pacc + i * 2);
        const __m256 ar_ar = _mm256_moveldup_ps(va);
        const __m256 ai_ai = _mm256_movehdup_ps(va);
        const __m256 b_swap = _mm256_shuffle_ps(vb, vb, 0xB1);
        const __m256 prod = _mm256_addsub_ps(_mm256_mul_ps(ar_ar, vb), _mm256_mul_ps(ai_ai, b_swap));
        _mm256_storeu_ps(pacc + i * 2, _mm256_add_ps(vacc, prod));
    }
    for (; i < count; ++i) {
        const float ar = pa[i * 2], ai = pa[i * 2 + 1];
        const float br = pb[i * 2], bi = pb[i * 2 + 1];
        pacc[i * 2] += ar * br - ai * bi;
        pacc[i * 2 + 1] += ar * bi + ai * br;
    }
    _mm256_zeroupper();
}

} // namespace Avx2Utils
