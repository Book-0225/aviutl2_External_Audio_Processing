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

constexpr auto TOOL_NAME = L"Modulation";

FILTER_ITEM_CHECK_SECTION mod_chorus_s(L"Chorus (Each section)", false, false);
FILTER_ITEM_CHECK_SECTION mod_flanger_s(L"Flanger (Each section)", false, false);
FILTER_ITEM_CHECK_SECTION mod_tremolo_s(L"Tremolo (Each section)", false, false);
FILTER_ITEM_TRACK mod_rate(L"Rate", 1.0, 0.01, 20.0, 0.01, nullptr, 1.0);
FILTER_ITEM_TRACK mod_depth(L"Depth", 50.0, 0.0, 100.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK mod_feedback(L"Feedback", 0.0, 0.0, 95.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK mod_delay(L"Delay", 10.0, 0.1, 50.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK mod_mix(L"Mix", 50.0, 0.0, 100.0, 0.1, nullptr, 1.0);

std::vector<void*> filter_items_modulation = FilterItemHelper::ItemList()
                                                 .Add(
                                                     mod_chorus_s,
                                                     mod_flanger_s,
                                                     mod_tremolo_s,
                                                     mod_rate,
                                                     mod_depth,
                                                     mod_feedback,
                                                     mod_delay,
                                                     mod_mix)
                                                 .Build();

constexpr int32_t MAX_BUFFER_SIZE = 48000 * 2;

struct ModulationState {
    tool::StereoRing<MAX_BUFFER_SIZE> ring;
    double phase = 0.0;
    int64_t last_sample_index = -1;
};

tool::StateRegistry<ModulationState> g_states;

float Interpolate(const float* buffer, double index, int32_t size) {
    int32_t i = static_cast<int32_t>(index);
    const float frac = static_cast<float>(index - i);
    if (i >= size) i -= size;
    int32_t i_next = i + 1;
    if (i_next >= size) i_next = 0;
    return buffer[i] * (1.0f - frac) + buffer[i_next] * frac;
}

bool func_proc_audio_modulation(FILTER_PROC_AUDIO* audio) {
    const int32_t total_samples = audio->object->sample_num;
    if (total_samples <= 0) return true;

    const bool is_chorus = mod_chorus_s.value;
    const bool is_flanger = mod_flanger_s.value;
    const bool is_tremolo = mod_tremolo_s.value;
    const bool is_delay_mod = is_chorus || is_flanger;

    const float rate = static_cast<float>(mod_rate.value);
    const float depth = static_cast<float>(mod_depth.value) / 100.0f;
    const float feedback = static_cast<float>(mod_feedback.value) / 100.0f;
    const float base_delay_ms = static_cast<float>(mod_delay.value);
    const float mix_val = static_cast<float>(mod_mix.value);
    const float mix = mix_val / 100.0f;

    if (!is_delay_mod && !is_tremolo) return true;

    ModulationState& state = g_states.Acquire(audio, [](ModulationState& s) {
        s.ring.Clear();
        s.phase = 0.0;
    });

    const double Fs = tool::SampleRate(audio);
    const double lfo_inc = (2.0 * std::numbers::pi * rate) / Fs;

    tool::StereoIO io(audio);

    int32_t w_pos = state.ring.write_pos;
    constexpr int32_t buf_size = MAX_BUFFER_SIZE;
    float* bL = state.ring.L.data();
    float* bR = state.ring.R.data();
    double current_phase = state.phase;

    const float base_delay_samples = static_cast<float>(base_delay_ms * 0.001 * Fs);

    alignas(32) float temp_wet_L[tool::kBlockSize];
    alignas(32) float temp_wet_R[tool::kBlockSize];
    alignas(32) float temp_tremolo_mod[tool::kBlockSize];

    auto advance_phase = [&] {
        current_phase += lfo_inc;
        if (current_phase > 2.0 * std::numbers::pi) current_phase -= 2.0 * std::numbers::pi;
    };

    for (int32_t i = 0; i < total_samples; i += tool::kBlockSize) {
        const int32_t block_count = std::min(tool::kBlockSize, total_samples - i);
        float* p_dry_L = io.L() + i;
        float* p_dry_R = io.R() + i;

        if (is_delay_mod) {
            for (int32_t k = 0; k < block_count; ++k) {
                const float lfo = static_cast<float>(std::sin(current_phase));
                if (!is_tremolo) advance_phase();

                float mod_delay_samples = base_delay_samples * (1.0f + lfo * depth * 0.5f);
                if (mod_delay_samples < 1.0f) mod_delay_samples = 1.0f;
                if (mod_delay_samples > MAX_BUFFER_SIZE - 100) mod_delay_samples = MAX_BUFFER_SIZE - 100;

                double read_pos = w_pos - mod_delay_samples;
                if (read_pos < 0) read_pos += buf_size;

                const float delayed_l = Interpolate(bL, read_pos, buf_size);
                const float delayed_r = Interpolate(bR, read_pos, buf_size);

                float next_l = p_dry_L[k] + delayed_l * feedback;
                float next_r = p_dry_R[k] + delayed_r * feedback;
                if (next_l > 2.0f) next_l = 2.0f;
                else if (next_l < -2.0f) next_l = -2.0f;
                if (next_r > 2.0f) next_r = 2.0f;
                else if (next_r < -2.0f) next_r = -2.0f;

                bL[w_pos] = next_l;
                bR[w_pos] = next_r;

                temp_wet_L[k] = delayed_l;
                temp_wet_R[k] = delayed_r;

                if (is_tremolo) {
                    temp_tremolo_mod[k] = 1.0f - depth * (0.5f * (lfo + 1.0f));
                    advance_phase();
                }

                w_pos++;
                if (w_pos >= buf_size) w_pos = 0;
            }

            Avx2Utils::MixAudioAVX2(p_dry_L, temp_wet_L, block_count, 1.0f - mix, mix, 1.0f);
            Avx2Utils::MixAudioAVX2(p_dry_R, temp_wet_R, block_count, 1.0f - mix, mix, 1.0f);

        } else {
            for (int32_t k = 0; k < block_count; ++k) {
                bL[w_pos] = p_dry_L[k];
                bR[w_pos] = p_dry_R[k];

                if (is_tremolo) {
                    const float lfo = static_cast<float>(std::sin(current_phase));
                    temp_tremolo_mod[k] = 1.0f - depth * (0.5f * (lfo + 1.0f));
                    advance_phase();
                }

                w_pos++;
                if (w_pos >= buf_size) w_pos = 0;
            }
        }

        if (is_tremolo) {
            Avx2Utils::MultiplyBufferAVX2(p_dry_L, temp_tremolo_mod, block_count);
            Avx2Utils::MultiplyBufferAVX2(p_dry_R, temp_tremolo_mod, block_count);
        }
    }

    state.ring.write_pos = w_pos;
    state.phase = current_phase;

    io.Commit();
    return true;
}

} // namespace

void CleanupModulationResources() {
    g_states.Clear();
}

FILTER_PLUGIN_TABLE filter_plugin_table_modulation = tool::MakeAudioFilterTable(TOOL_NAME, filter_items_modulation, func_proc_audio_modulation);
