#include "Avx2Utils.h"
#include "Eap2Common.h"
#include "FilterItemHelper.h"
#include "ToolCommon.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <numbers>
#include <vector>

namespace {

constexpr auto TOOL_NAME = L"Auto Wah";
constexpr int32_t CONTROL_RATE = 8;

FILTER_ITEM_TRACK wah_sens(L"Sensitivity", 50.0, 0.0, 100.0, 1.0, nullptr, 1.0);
FILTER_ITEM_TRACK wah_base(L"Base Freq", 200.0, 50.0, 5000.0, 1.0, nullptr, 1.0);
FILTER_ITEM_TRACK wah_range(L"Range", 2000.0, 100.0, 10000.0, 1.0, nullptr, 1.0);
FILTER_ITEM_TRACK wah_res(L"Resonance", 3.0, 0.1, 20.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK wah_mix(L"Mix", 100.0, 0.0, 100.0, 1.0, nullptr, 1.0);

std::vector<void*> filter_items_autowah = FilterItemHelper::ItemList()
                                              .Add(
                                                  wah_sens,
                                                  wah_base,
                                                  wah_range,
                                                  wah_res,
                                                  wah_mix)
                                              .Build();

struct AutoWahState {
    tool::BiquadState filterL, filterR;
    float envelope = 0.0f;
    int64_t last_sample_index = -1;
    bool has_coeffs = false;
    float c_b0 = 0.0f;
    float c_b1 = 0.0f;
    float c_b2 = 0.0f;
    float c_a1 = 0.0f;
    float c_a2 = 0.0f;
};

tool::StateRegistry<AutoWahState> g_states;

struct LowpassCoeffs {
    float b0, b1, b2, a1, a2;
};

LowpassCoeffs MakeLowpass(float target_freq, float sr, float q) {
    const float omega = 2.0f * static_cast<float>(std::numbers::pi) * target_freq / sr;
    const float sn = std::sin(omega);
    const float cs = std::cos(omega);
    const float alpha = sn / (2.0f * q);
    const float norm = 1.0f + alpha;
    const float norm_inv = 1.0f / norm;
    const float b0 = ((1.0f - cs) * 0.5f) * norm_inv;
    return { b0, (1.0f - cs) * norm_inv, b0, (-2.0f * cs) * norm_inv, (1.0f - alpha) * norm_inv };
}

bool func_proc_audio_autowah(FILTER_PROC_AUDIO* audio) {
    const int32_t total_samples = audio->object->sample_num;
    if (total_samples <= 0) return true;

    const float sens = static_cast<float>(wah_sens.value) / 20.0f;
    const float base_f = static_cast<float>(wah_base.value);
    const float range_f = static_cast<float>(wah_range.value);
    const float q = static_cast<float>(wah_res.value);
    const float mix = static_cast<float>(wah_mix.value) / 100.0f;
    const double sr = tool::SampleRate(audio);
    const auto sr_f = static_cast<float>(sr);

    const float att_coeff = std::exp(-1.0f / (30.0f * 0.001f * sr_f));
    const float rel_coeff = std::exp(-1.0f / (150.0f * 0.001f * sr_f));

    AutoWahState& state = g_states.Acquire(audio, [](AutoWahState& s) {
        s.filterL = {};
        s.filterR = {};
        s.envelope = 0.0f;
    });

    tool::StereoIO io(audio);

    auto target_freq_for = [&](float env) {
        const float target_freq = base_f + (env * range_f);
        return std::min(target_freq, sr_f * 0.45f);
    };

    float current_env = state.envelope;
    LowpassCoeffs c{ state.c_b0, state.c_b1, state.c_b2, state.c_a1, state.c_a2 };
    if (!state.has_coeffs) c = MakeLowpass(target_freq_for(current_env), sr_f, q);

    alignas(32) float temp_wet_L[tool::kBlockSize];
    alignas(32) float temp_wet_R[tool::kBlockSize];

    for (int32_t i = 0; i < total_samples; i += tool::kBlockSize) {
        const int32_t block_count = std::min(tool::kBlockSize, total_samples - i);
        float* pL = io.L() + i;
        float* pR = io.R() + i;

        for (int32_t k = 0; k < block_count; ++k) {
            const float inL = pL[k];
            const float inR = pR[k];
            const float input_level = (std::abs(inL) + std::abs(inR)) * 0.5f;
            const float input_drive = input_level * sens;

            if (input_drive > current_env)
                current_env = att_coeff * (current_env - input_drive) + input_drive;
            else
                current_env = rel_coeff * (current_env - input_drive) + input_drive;

            if ((i + k) % CONTROL_RATE == 0) c = MakeLowpass(target_freq_for(current_env), sr_f, q);

            temp_wet_L[k] = state.filterL.Process(inL, c.b0, c.b1, c.b2, c.a1, c.a2);
            temp_wet_R[k] = state.filterR.Process(inR, c.b0, c.b1, c.b2, c.a1, c.a2);
        }

        Avx2Utils::MixAudioAVX2(pL, temp_wet_L, block_count, 1.0f - mix, mix, 1.0f);
        Avx2Utils::MixAudioAVX2(pR, temp_wet_R, block_count, 1.0f - mix, mix, 1.0f);
    }

    state.envelope = current_env;
    state.c_b0 = c.b0;
    state.c_b1 = c.b1;
    state.c_b2 = c.b2;
    state.c_a1 = c.a1;
    state.c_a2 = c.a2;
    state.has_coeffs = true;

    io.Commit();
    return true;
}

} // namespace

void CleanupAutoWahResources() {
    g_states.Clear();
}

FILTER_PLUGIN_TABLE filter_plugin_table_autowah = tool::MakeAudioFilterTable(TOOL_NAME, filter_items_autowah, func_proc_audio_autowah);
