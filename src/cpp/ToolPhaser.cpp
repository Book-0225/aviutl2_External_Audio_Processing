#include "Avx2Utils.h"
#include "Eap2Common.h"
#include "FilterItemHelper.h"
#include "ToolCommon.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <mutex>
#include <numbers>
#include <vector>

namespace {

constexpr auto TOOL_NAME = L"Phaser";

FILTER_ITEM_TRACK ph_rate(L"Rate", 0.5, 0.01, 10.0, 0.01, nullptr, 1.0);
FILTER_ITEM_TRACK ph_depth(L"Depth", 50.0, 0.0, 100.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK ph_feedback(L"Feedback", 40.0, 0.0, 95.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK ph_mix(L"Mix", 50.0, 0.0, 100.0, 0.1, nullptr, 1.0);

std::vector<void*> filter_items_phaser = FilterItemHelper::ItemList()
                                             .Add(
                                                 ph_rate,
                                                 ph_depth,
                                                 ph_feedback,
                                                 ph_mix)
                                             .Build();

struct PhaserAPF {
    float x_z1 = 0.0f;
    float y_z1 = 0.0f;

    float process(float input, float a) {
        float output = -a * input + x_z1 + a * y_z1;
        if (std::abs(output) < 1e-20f) output = 0.0f;
        x_z1 = input;
        y_z1 = output;
        return output;
    }
};

struct PhaserState {
    static constexpr int32_t STAGES = 6;
    std::array<PhaserAPF, STAGES> filtersL;
    std::array<PhaserAPF, STAGES> filtersR;

    float last_feedbackL = 0.0f;
    float last_feedbackR = 0.0f;

    double phase = 0.0;
    int64_t last_sample_index = -1;

    void Reset() {
        const int64_t keep = last_sample_index;
        *this = PhaserState{};
        last_sample_index = keep;
    }
};

tool::StateRegistry<PhaserState> g_states;

bool func_proc_audio_phaser(FILTER_PROC_AUDIO* audio) {
    const int32_t total_samples = audio->object->sample_num;
    if (total_samples <= 0) return true;

    const float rate = static_cast<float>(ph_rate.value);
    const float depth = static_cast<float>(ph_depth.value) / 100.0f;
    const float feedback = static_cast<float>(ph_feedback.value) / 100.0f;
    const float mix_val = static_cast<float>(ph_mix.value);
    const float mix = mix_val / 100.0f;

    if (mix_val == 0.0f) return true;

    PhaserState& state = g_states.Acquire(audio, [](PhaserState& s) { s.Reset(); });

    const double Fs = tool::SampleRate(audio);
    const double lfo_inc = (2.0 * std::numbers::pi * rate) / Fs;

    constexpr float min_freq = 200.0f;
    constexpr float max_freq = 2000.0f;

    tool::StereoIO io(audio);

    double current_phase = state.phase;

    alignas(32) float temp_wet_L[tool::kBlockSize];
    alignas(32) float temp_wet_R[tool::kBlockSize];

    for (int32_t i = 0; i < total_samples; i += tool::kBlockSize) {
        const int32_t block_count = std::min(tool::kBlockSize, total_samples - i);
        float* p_dry_L = io.L() + i;
        float* p_dry_R = io.R() + i;

        for (int32_t k = 0; k < block_count; ++k) {
            const float lfo = static_cast<float>(std::sin(current_phase) + 1.0f) * 0.5f;
            current_phase += lfo_inc;
            if (current_phase > 2.0 * std::numbers::pi) current_phase -= 2.0 * std::numbers::pi;

            const float freq = min_freq + (max_freq - min_freq) * lfo * depth;
            const float tan_val = static_cast<float>(std::tan(std::numbers::pi * freq / Fs));
            const float a = (tan_val - 1.0f) / (tan_val + 1.0f);

            float out_l = p_dry_L[k] + state.last_feedbackL * feedback;
            for (auto& stage : state.filtersL) out_l = stage.process(out_l, a);
            state.last_feedbackL = out_l;
            temp_wet_L[k] = out_l;

            float out_r = p_dry_R[k] + state.last_feedbackR * feedback;
            for (auto& stage : state.filtersR) out_r = stage.process(out_r, a);
            state.last_feedbackR = out_r;
            temp_wet_R[k] = out_r;
        }

        Avx2Utils::MixAudioAVX2(p_dry_L, temp_wet_L, block_count, 1.0f - mix, mix, 1.0f);
        Avx2Utils::MixAudioAVX2(p_dry_R, temp_wet_R, block_count, 1.0f - mix, mix, 1.0f);
    }

    state.phase = current_phase;
    io.Commit();
    return true;
}

} // namespace

void CleanupPhaserResources() {
    g_states.Clear();
}

FILTER_PLUGIN_TABLE filter_plugin_table_phaser = tool::MakeAudioFilterTable(TOOL_NAME, filter_items_phaser, func_proc_audio_phaser);
