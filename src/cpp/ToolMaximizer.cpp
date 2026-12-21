#include "Avx2Utils.h"
#include "Eap2Common.h"
#include "FilterItemHelper.h"
#include "ToolCommon.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <mutex>
#include <vector>

namespace {

constexpr auto TOOL_NAME = L"Maximizer";

FILTER_ITEM_TRACK max_threshold(L"Threshold", 0.0, -40.0, 0.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK max_ceiling(L"Ceiling", -0.1, -20.0, 0.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK max_release(L"Release", 50.0, 1.0, 1000.0, 1.0, nullptr, 1.0);
FILTER_ITEM_TRACK max_lookahead(L"Lookahead", 5.0, 0.0, 20.0, 0.1, nullptr, 1.0);

std::vector<void*> filter_items_maximizer = FilterItemHelper::ItemList()
                                                .Add(
                                                    max_threshold,
                                                    max_ceiling,
                                                    max_release,
                                                    max_lookahead)
                                                .Build();

constexpr int32_t MAX_LOOKAHEAD_BUFFER = 4096;

struct MaximizerState {
    std::vector<float> bufferL = std::vector<float>(MAX_LOOKAHEAD_BUFFER, 0.0f);
    std::vector<float> bufferR = std::vector<float>(MAX_LOOKAHEAD_BUFFER, 0.0f);
    int32_t write_pos = 0;
    double envelope = 0.0;
    int64_t last_sample_index = -1;

    void Reset() {
        Avx2Utils::FillBufferAVX2(bufferL.data(), bufferL.size(), 0.0f);
        Avx2Utils::FillBufferAVX2(bufferR.data(), bufferR.size(), 0.0f);
        write_pos = 0;
        envelope = 0.0;
    }
};

tool::StateRegistry<MaximizerState> g_states;

bool func_proc_maximizer(FILTER_PROC_AUDIO* audio) {
    const int32_t total_samples = audio->object->sample_num;
    if (total_samples <= 0) return true;

    const double threshold_db = max_threshold.value;
    const double ceiling_db = max_ceiling.value;
    const double release_ms = max_release.value;
    const double lookahead_ms = max_lookahead.value;

    if (threshold_db >= 0.0 && ceiling_db >= 0.0) return true;

    MaximizerState& state = g_states.Acquire(audio, [](MaximizerState& s) { s.Reset(); });

    const double Fs = tool::SampleRate(audio);
    const float makeup_gain = static_cast<float>(std::pow(10.0, -threshold_db / 20.0));
    const double ceiling_lin = tool::DbToLinear(ceiling_db);
    const double release_coef = std::exp(-1.0 / (release_ms * 0.001 * Fs));

    int32_t lookahead_samples = static_cast<int32_t>(lookahead_ms * 0.001 * Fs);
    if (lookahead_samples >= MAX_LOOKAHEAD_BUFFER) lookahead_samples = MAX_LOOKAHEAD_BUFFER - 1;

    tool::StereoIO io(audio);
    const auto n = static_cast<size_t>(total_samples);

    int32_t w_pos = state.write_pos;
    double current_env = state.envelope;
    constexpr int32_t buf_size = MAX_LOOKAHEAD_BUFFER;

    float* const peak_buf = tool::ScratchBuffer<0>(n);
    float* const gain_buf = tool::ScratchBuffer<1>(n);

    alignas(32) float temp_out_L[tool::kBlockSize];
    alignas(32) float temp_out_R[tool::kBlockSize];

    Avx2Utils::ScaleBufferAVX2(io.L(), io.L(), n, makeup_gain);
    Avx2Utils::ScaleBufferAVX2(io.R(), io.R(), n, makeup_gain);
    Avx2Utils::PeakDetectStereoAVX2(peak_buf, io.L(), io.R(), n);

    for (int32_t i = 0; i < total_samples; i += tool::kBlockSize) {
        const int32_t block_count = std::min(tool::kBlockSize, total_samples - i);
        float* pL = io.L() + i;
        float* pR = io.R() + i;
        const float* p_peak = peak_buf + i;

        Avx2Utils::WriteRingBufferAVX2(state.bufferL, pL, buf_size, w_pos, block_count);
        Avx2Utils::WriteRingBufferAVX2(state.bufferR, pR, buf_size, w_pos, block_count);

        for (int32_t k = 0; k < block_count; ++k) {
            const double in_peak = static_cast<double>(p_peak[k]);

            if (in_peak > current_env) {
                current_env = in_peak;
            } else {
                current_env = in_peak + release_coef * (current_env - in_peak);
            }

            double gain = 1.0;
            if (current_env > ceiling_lin) {
                gain = ceiling_lin / current_env;
            }
            gain_buf[i + k] = static_cast<float>(gain);
        }

        int32_t r_pos = w_pos - lookahead_samples;
        if (r_pos < 0) r_pos += buf_size;

        Avx2Utils::ReadRingBufferAVX2(temp_out_L, state.bufferL, buf_size, r_pos, block_count);
        Avx2Utils::ReadRingBufferAVX2(temp_out_R, state.bufferR, buf_size, r_pos, block_count);
        Avx2Utils::MultiplyBufferAVX2(pL, temp_out_L, gain_buf + i, block_count);
        Avx2Utils::MultiplyBufferAVX2(pR, temp_out_R, gain_buf + i, block_count);
        w_pos += block_count;
        if (w_pos >= buf_size) w_pos -= buf_size;
    }

    state.write_pos = w_pos;
    state.envelope = current_env;

    io.Commit();
    return true;
}

} // namespace

void CleanupMaximizerResources() {
    g_states.Clear();
}

FILTER_PLUGIN_TABLE filter_plugin_table_maximizer = tool::MakeAudioFilterTable(TOOL_NAME, filter_items_maximizer, func_proc_maximizer);
