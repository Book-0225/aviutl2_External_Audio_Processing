#include "Avx2Utils.h"
#include "Eap2Common.h"
#include "FilterItemHelper.h"
#include "ToolCommon.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <mutex>
#include <numbers>
#include <vector>

namespace {

constexpr auto TOOL_NAME = L"Spectral Gate";

FILTER_ITEM_TRACK spec_gate_threshold(L"Threshold (dB)", -40.0, -80.0, 0.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK spec_gate_attack(L"Attack (ms)", 10.0, 1.0, 500.0, 1.0, nullptr, 1.0);
FILTER_ITEM_TRACK spec_gate_release(L"Release (ms)", 100.0, 1.0, 2000.0, 1.0, nullptr, 1.0);
FILTER_ITEM_TRACK spec_gate_mix(L"Mix", 100.0, 0.0, 100.0, 0.1, nullptr, 1.0);

std::vector<void*> filter_items_spectral_gate = FilterItemHelper::ItemList()
                                                    .Add(
                                                        spec_gate_threshold,
                                                        spec_gate_attack,
                                                        spec_gate_release,
                                                        spec_gate_mix)
                                                    .Build();

struct HighpassCoeffs {
    float b0 = 0.0f, b1 = 0.0f, b2 = 0.0f, a1 = 0.0f, a2 = 0.0f;

    void design(float cutoff_freq, double sample_rate) {
        const float omega = 2.0f * static_cast<float>(std::numbers::pi) * cutoff_freq / static_cast<float>(sample_rate);
        const float sin_omega = std::sin(omega);
        const float cos_omega = std::cos(omega);
        const float alpha = sin_omega / (2.0f * 0.707107f);
        const float denom = 1.0f + alpha;
        b0 = (1.0f + cos_omega) / (2.0f * denom);
        b1 = -(1.0f + cos_omega) / denom;
        b2 = b0;
        a1 = (-2.0f * cos_omega) / denom;
        a2 = (1.0f - alpha) / denom;
    }
};

struct SpectralGateState {
    HighpassCoeffs hp;
    tool::BiquadState hpL, hpR;
    float envelope = 0.0f;
    bool designed = false;
    int64_t last_sample_index = -1;
};

tool::StateRegistry<SpectralGateState> g_states;

bool func_proc_audio_spectral_gate(FILTER_PROC_AUDIO* audio) {
    const int32_t total_samples = audio->object->sample_num;
    if (total_samples <= 0) return true;

    const float threshold_db = static_cast<float>(spec_gate_threshold.value);
    const float attack_ms = static_cast<float>(spec_gate_attack.value);
    const float release_ms = static_cast<float>(spec_gate_release.value);
    const float mix = static_cast<float>(spec_gate_mix.value) / 100.0f;

    const double sr = tool::SampleRate(audio);

    SpectralGateState& state = g_states.Acquire(audio, [](SpectralGateState& s) {
        s.designed = false;
        s.hpL = {};
        s.hpR = {};
    });
    if (!state.designed) {
        state.hp.design(100.0f, sr);
        state.designed = true;
    }
    const HighpassCoeffs& hp = state.hp;

    const float threshold_linear = std::pow(10.0f, threshold_db / 20.0f);
    const float attack_coeff = std::exp(-1.0f / (attack_ms * static_cast<float>(sr) / 1000.0f + 1.0f));
    const float release_coeff = std::exp(-1.0f / (release_ms * static_cast<float>(sr) / 1000.0f + 1.0f));

    tool::StereoIO io(audio, tool::StereoIO::Mono::Leave);
    const int32_t channels = io.channels();
    const auto n = static_cast<size_t>(total_samples);

    float* const envL_buf = tool::ScratchBuffer<0>(n);
    float* const envR_buf = tool::ScratchBuffer<1>(n);
    float* const max_env_buf = tool::ScratchBuffer<2>(n);
    float* const gate_envelope = tool::ScratchBuffer<3>(n);
    float* const wetL = tool::ScratchBuffer<4>(n);
    float* const wetR = tool::ScratchBuffer<5>(n);

    for (int32_t i = 0; i < total_samples; ++i) {
        envL_buf[i] = std::abs(state.hpL.Process(io.L()[i], hp.b0, hp.b1, hp.b2, hp.a1, hp.a2));
        if (channels >= 2)
            envR_buf[i] = std::abs(state.hpR.Process(io.R()[i], hp.b0, hp.b1, hp.b2, hp.a1, hp.a2));
    }

    if (channels >= 2)
        Avx2Utils::MaxBufferAVX2(max_env_buf, envL_buf, envR_buf, n);
    else
        Avx2Utils::CopyBufferAVX2(max_env_buf, envL_buf, n);

    {
        float env = state.envelope;
        const float one_m_attack = 1.0f - attack_coeff;
        const float one_m_release = 1.0f - release_coeff;
        for (int32_t i = 0; i < total_samples; ++i) {
            const float in = max_env_buf[i];
            env = (in > env) ? std::fma(env, attack_coeff, in * one_m_attack) : std::fma(env, release_coeff, in * one_m_release);
            gate_envelope[i] = env;
        }
        state.envelope = env;
    }

    Avx2Utils::ThresholdAVX2(max_env_buf, gate_envelope, n, threshold_linear);

    Avx2Utils::MultiplyBufferAVX2(wetL, io.L(), max_env_buf, n);
    if (channels >= 2) Avx2Utils::MultiplyBufferAVX2(wetR, io.R(), max_env_buf, n);

    if (channels >= 1) Avx2Utils::MixAudioAVX2(io.L(), wetL, n, 1.0f - mix, mix, 1.0f);
    if (channels >= 2) Avx2Utils::MixAudioAVX2(io.R(), wetR, n, 1.0f - mix, mix, 1.0f);

    io.Commit();
    return true;
}

} // namespace

void CleanupSpectralGateResources() {
    g_states.Clear();
}

FILTER_PLUGIN_TABLE filter_plugin_table_spectral_gate = tool::MakeAudioFilterTable(TOOL_NAME, filter_items_spectral_gate, func_proc_audio_spectral_gate);
