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

constexpr auto TOOL_NAME = L"Distortion";

FILTER_ITEM_CHECK_SECTION dist_overdrive_s(L"Overdrive (Each section)", false, false);
FILTER_ITEM_CHECK_SECTION dist_fuzz_s(L"Fuzz (Each section)", false, false);
FILTER_ITEM_CHECK_SECTION dist_bitcrush_s(L"Bitcrush (Each section)", false, false);
FILTER_ITEM_TRACK dist_drive(L"Drive", 0.0, 0.0, 100.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK dist_tone(L"Tone", 20000.0, 100.0, 20000.0, 1.0, nullptr, 1.0);
FILTER_ITEM_TRACK dist_bits(L"Bits", 24.0, 1.0, 24.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK dist_downsample(L"Downsample", 1.0, 1.0, 50.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK dist_mix(L"Mix", 100.0, 0.0, 100.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK dist_output(L"Output", 0.0, -20.0, 20.0, 0.1, nullptr, 1.0);

std::vector<void*> filter_items_distortion = FilterItemHelper::ItemList()
                                                 .Add(
                                                     dist_overdrive_s,
                                                     dist_fuzz_s,
                                                     dist_bitcrush_s,
                                                     dist_drive,
                                                     dist_tone,
                                                     dist_bits,
                                                     dist_downsample,
                                                     dist_mix,
                                                     dist_output)
                                                 .Build();

struct DistortionState {
    float lp_hist_l = 0.0f;
    float lp_hist_r = 0.0f;
    float sample_hold_l = 0.0f;
    float sample_hold_r = 0.0f;
    int32_t sample_counter = 0;
    int64_t last_sample_index = -1;
};

tool::StateRegistry<DistortionState> g_states;

bool func_proc_audio_distortion(FILTER_PROC_AUDIO* audio) {
    const int32_t total_samples = audio->object->sample_num;
    if (total_samples <= 0) return true;

    const bool is_overdrive = dist_overdrive_s.value;
    const bool is_fuzz = dist_fuzz_s.value;
    const bool is_bitcrush = dist_bitcrush_s.value;

    const float drive = static_cast<float>(dist_drive.value);
    const float tone_freq = static_cast<float>(dist_tone.value);
    const float bits = static_cast<float>(dist_bits.value);
    const float downsample = static_cast<float>(dist_downsample.value);
    const float mix = static_cast<float>(dist_mix.value) / 100.0f;
    const float output_db = static_cast<float>(dist_output.value);
    const float output_gain = std::pow(10.0f, output_db / 20.0f);

    if (mix == 0.0f) return true;

    DistortionState& state = g_states.AcquireReset(audio);

    const double Fs = tool::SampleRate(audio);
    float alpha = static_cast<float>(2.0 * std::numbers::pi * tone_freq / Fs);
    if (alpha > 1.0f) alpha = 1.0f;
    const bool tone_active = (tone_freq < 19000.0f);

    const float step_size = 1.0f / std::pow(2.0f, bits);
    const float inv_step = 1.0f / step_size;
    int32_t ds_factor = static_cast<int32_t>(downsample);
    if (ds_factor < 1) ds_factor = 1;
    const bool ds_active = (ds_factor > 1);
    const bool quant_active = (bits < 24.0f);

    tool::StereoIO io(audio);

    alignas(32) float temp_wet_L[tool::kBlockSize];
    alignas(32) float temp_wet_R[tool::kBlockSize];

    float lp_hist_l = state.lp_hist_l;
    float lp_hist_r = state.lp_hist_r;
    float sample_hold_l = state.sample_hold_l;
    float sample_hold_r = state.sample_hold_r;
    int32_t sample_counter = state.sample_counter;

    for (int32_t i = 0; i < total_samples; i += tool::kBlockSize) {
        const int32_t block_count = std::min(tool::kBlockSize, total_samples - i);
        float* p_dry_L = io.L() + i;
        float* p_dry_R = io.R() + i;

        Avx2Utils::CopyBufferAVX2(temp_wet_L, p_dry_L, block_count);
        Avx2Utils::CopyBufferAVX2(temp_wet_R, p_dry_R, block_count);

        if (is_overdrive) {
            const float d_gain = 1.0f + drive * 0.5f;
            Avx2Utils::SoftClipTanhAVX2(temp_wet_L, block_count, d_gain);
            Avx2Utils::SoftClipTanhAVX2(temp_wet_R, block_count, d_gain);
        }

        if (is_fuzz) {
            const float f_drive = drive * 0.1f;
            Avx2Utils::FuzzShapeAVX2(temp_wet_L, block_count, f_drive);
            Avx2Utils::FuzzShapeAVX2(temp_wet_R, block_count, f_drive);
        }

        if (is_bitcrush) {
            if (quant_active && !ds_active) {
                Avx2Utils::QuantizeAVX2(temp_wet_L, block_count, step_size);
                Avx2Utils::QuantizeAVX2(temp_wet_R, block_count, step_size);
            }

            if (ds_active) {
                for (int32_t k = 0; k < block_count; ++k) {
                    if (sample_counter % ds_factor == 0) {
                        float l = temp_wet_L[k];
                        float r = temp_wet_R[k];
                        if (quant_active) {
                            l = std::floor(l * inv_step) * step_size;
                            r = std::floor(r * inv_step) * step_size;
                        }
                        sample_hold_l = l;
                        sample_hold_r = r;
                    }
                    temp_wet_L[k] = sample_hold_l;
                    temp_wet_R[k] = sample_hold_r;
                    sample_counter++;
                }
            }
        }

        if (tone_active) {
            for (int32_t k = 0; k < block_count; ++k) {
                lp_hist_l += alpha * (temp_wet_L[k] - lp_hist_l);
                lp_hist_r += alpha * (temp_wet_R[k] - lp_hist_r);
                temp_wet_L[k] = lp_hist_l;
                temp_wet_R[k] = lp_hist_r;
            }
        }

        Avx2Utils::MixAudioAVX2(p_dry_L, temp_wet_L, block_count, 1.0f - mix, mix, output_gain);
        Avx2Utils::MixAudioAVX2(p_dry_R, temp_wet_R, block_count, 1.0f - mix, mix, output_gain);
    }

    state.lp_hist_l = lp_hist_l;
    state.lp_hist_r = lp_hist_r;
    state.sample_hold_l = sample_hold_l;
    state.sample_hold_r = sample_hold_r;
    state.sample_counter = sample_counter;

    io.Commit();
    return true;
}

} // namespace

void CleanupDistortionResources() {
    g_states.Clear();
}

FILTER_PLUGIN_TABLE filter_plugin_table_distortion = tool::MakeAudioFilterTable(TOOL_NAME, filter_items_distortion, func_proc_audio_distortion);
