#include "Avx2Utils.h"
#include "Eap2Common.h"
#include "FilterItemHelper.h"
#include "ToolCommon.h"

#include <algorithm>
#include <map>
#include <mutex>
#include <vector>

namespace {

constexpr auto TOOL_NAME = L"Spatial";

FILTER_ITEM_TRACK sp_time(L"Delay Time", 0.0, 0.0, 1000.0, 1.0, nullptr, 1.0);
FILTER_ITEM_TRACK sp_feedback(L"Feedback", 0.0, 0.0, 90.0, 1.0, nullptr, 1.0);
FILTER_ITEM_TRACK sp_mix(L"Delay Mix", 0.0, 0.0, 100.0, 1.0, nullptr, 1.0);
FILTER_ITEM_TRACK sp_pseudo(L"Pseudo Width", 0.0, 0.0, 40.0, 0.1, nullptr, 1.0);

std::vector<void*> filter_items_spatial = FilterItemHelper::ItemList()
                                              .Add(
                                                  sp_time,
                                                  sp_feedback,
                                                  sp_mix,
                                                  sp_pseudo)
                                              .Build();

constexpr int32_t MAX_BUFFER_SIZE = 48000 * 2;

struct SpatialState {
    tool::StereoRing<MAX_BUFFER_SIZE> ring;
    int64_t last_sample_index = -1;
};

tool::StateRegistry<SpatialState> g_states;

void ReadDelayed(float* out, const std::vector<float>& buf, int32_t w_pos, int32_t delay_samples, int32_t count) {
    Avx2Utils::ReadRingBufferAVX2(out, buf, MAX_BUFFER_SIZE, w_pos - delay_samples, count);
}

bool func_proc_audio_spatial(FILTER_PROC_AUDIO* audio) {
    const int32_t total_samples = audio->object->sample_num;
    if (total_samples <= 0) return true;

    const float d_time = static_cast<float>(sp_time.value);
    const float d_fb = static_cast<float>(sp_feedback.value);
    const float d_mix = static_cast<float>(sp_mix.value);
    const float p_width = static_cast<float>(sp_pseudo.value);

    if (d_time == 0.0f && p_width == 0.0f) return true;

    SpatialState& state = g_states.Acquire(audio, [](SpatialState& s) { s.ring.Clear(); });

    const double Fs = tool::SampleRate(audio);
    int32_t delay_samples = static_cast<int32_t>(d_time * 0.001 * Fs);
    if (delay_samples >= MAX_BUFFER_SIZE) delay_samples = MAX_BUFFER_SIZE - 1;

    int32_t pseudo_samples = static_cast<int32_t>(p_width * 0.001 * Fs);
    if (pseudo_samples >= MAX_BUFFER_SIZE) pseudo_samples = MAX_BUFFER_SIZE - 1;

    const float fb_ratio = d_fb / 100.0f;
    const float wet_ratio = d_mix / 100.0f;
    const float dry_ratio = 1.0f - wet_ratio;

    tool::StereoIO io(audio);

    alignas(32) float temp_in_L[tool::kBlockSize];
    alignas(32) float temp_in_R[tool::kBlockSize];
    alignas(32) float temp_delay_L[tool::kBlockSize];
    alignas(32) float temp_delay_R[tool::kBlockSize];
    alignas(32) float temp_next_L[tool::kBlockSize];
    alignas(32) float temp_next_R[tool::kBlockSize];
    alignas(32) float temp_mono[tool::kBlockSize];
    alignas(32) float temp_dummy[tool::kBlockSize];

    int32_t current_w_pos = state.ring.write_pos;

    for (int32_t i = 0; i < total_samples; i += tool::kBlockSize) {
        const int32_t block_count = std::min(tool::kBlockSize, total_samples - i);
        float* pL = io.L() + i;
        float* pR = io.R() + i;

        if (pseudo_samples > 0) {
            Avx2Utils::MatrixMixStereoAVX2(temp_mono, temp_dummy, pL, pR, block_count, 0.5f, 0.5f, 0.0f, 0.0f);

            Avx2Utils::CopyBufferAVX2(temp_in_L, temp_mono, block_count);

            ReadDelayed(temp_delay_L, state.ring.L, current_w_pos, pseudo_samples, block_count);
            ReadDelayed(temp_delay_R, state.ring.R, current_w_pos, pseudo_samples, block_count);
            Avx2Utils::MatrixMixStereoAVX2(temp_in_R, temp_dummy, temp_delay_L, temp_delay_R, block_count, 0.5f, 0.5f, 0.0f, 0.0f);
        } else {
            Avx2Utils::CopyBufferAVX2(temp_in_L, pL, block_count);
            Avx2Utils::CopyBufferAVX2(temp_in_R, pR, block_count);
        }

        if (delay_samples > 0) {
            ReadDelayed(temp_delay_L, state.ring.L, current_w_pos, delay_samples, block_count);
            ReadDelayed(temp_delay_R, state.ring.R, current_w_pos, delay_samples, block_count);
            Avx2Utils::CopyBufferAVX2(temp_next_L, temp_in_L, block_count);
            Avx2Utils::CopyBufferAVX2(temp_next_R, temp_in_R, block_count);
            Avx2Utils::AccumulateScaledAVX2(temp_next_L, temp_delay_L, block_count, fb_ratio);
            Avx2Utils::AccumulateScaledAVX2(temp_next_R, temp_delay_R, block_count, fb_ratio);
            Avx2Utils::HardClipAVX2(temp_next_L, block_count, -2.0f, 2.0f);
            Avx2Utils::HardClipAVX2(temp_next_R, block_count, -2.0f, 2.0f);
            Avx2Utils::WriteRingBufferAVX2(state.ring.L, temp_next_L, MAX_BUFFER_SIZE, current_w_pos, block_count);
            Avx2Utils::WriteRingBufferAVX2(state.ring.R, temp_next_R, MAX_BUFFER_SIZE, current_w_pos, block_count);
            Avx2Utils::ScaleBufferAVX2(pL, temp_in_L, block_count, dry_ratio);
            Avx2Utils::AccumulateScaledAVX2(pL, temp_delay_L, block_count, wet_ratio);
            Avx2Utils::ScaleBufferAVX2(pR, temp_in_R, block_count, dry_ratio);
            Avx2Utils::AccumulateScaledAVX2(pR, temp_delay_R, block_count, wet_ratio);
        } else {
            Avx2Utils::WriteRingBufferAVX2(state.ring.L, temp_in_L, MAX_BUFFER_SIZE, current_w_pos, block_count);
            Avx2Utils::WriteRingBufferAVX2(state.ring.R, temp_in_R, MAX_BUFFER_SIZE, current_w_pos, block_count);
            Avx2Utils::CopyBufferAVX2(pL, temp_in_L, block_count);
            Avx2Utils::CopyBufferAVX2(pR, temp_in_R, block_count);
        }
        current_w_pos += block_count;
        if (current_w_pos >= MAX_BUFFER_SIZE) current_w_pos -= MAX_BUFFER_SIZE;
    }
    state.ring.write_pos = current_w_pos;

    io.Commit();
    return true;
}

} // namespace

void CleanupSpatialResources() {
    g_states.Clear();
}

FILTER_PLUGIN_TABLE filter_plugin_table_spatial = tool::MakeAudioFilterTable(TOOL_NAME, filter_items_spatial, func_proc_audio_spatial);
