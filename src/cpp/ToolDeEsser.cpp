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

constexpr auto TOOL_NAME = L"DeEsser";
constexpr int32_t CONTROL_RATE = 8;

FILTER_ITEM_TRACK deess_freq(L"Frequency", 6000.0, 2000.0, 15000.0, 1.0, nullptr, 1.0);
FILTER_ITEM_TRACK deess_thresh(L"Threshold", -20.0, -60.0, 0.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK deess_amt(L"Amount", 10.0, 0.0, 48.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK deess_width(L"Width", 2.0, 0.1, 10.0, 0.1, nullptr, 1.0);

std::vector<void*> filter_items_deesser = FilterItemHelper::ItemList()
                                              .Add(
                                                  deess_freq,
                                                  deess_thresh,
                                                  deess_amt,
                                                  deess_width)
                                              .Build();

struct DeesserState {
    tool::BiquadState scFilterL, scFilterR;
    tool::BiquadState mainFilterL, mainFilterR;
    float envelope = 0.0f;
    int64_t last_sample_index = -1;
    float cur_b0 = 1.0f, cur_b1 = 0.0f, cur_b2 = 0.0f, cur_a1 = 0.0f, cur_a2 = 0.0f;
};

tool::StateRegistry<DeesserState> g_states;

bool func_proc_audio_deesser(FILTER_PROC_AUDIO* audio) {
    const int32_t total_samples = audio->object->sample_num;
    if (total_samples <= 0) return true;

    const float freq = static_cast<float>(deess_freq.value);
    const float thresh_db = static_cast<float>(deess_thresh.value);
    const float thresh_lin = std::pow(10.0f, thresh_db / 20.0f);
    const float max_cut = -static_cast<float>(deess_amt.value);
    const float q = static_cast<float>(deess_width.value);
    const double sr = tool::SampleRate(audio);

    const float att_coeff = std::exp(-1.0f / (5.0f * 0.001f * static_cast<float>(sr)));
    const float rel_coeff = std::exp(-1.0f / (50.0f * 0.001f * static_cast<float>(sr)));

    DeesserState& state = g_states.Acquire(audio, [](DeesserState& s) {
        s.scFilterL = {};
        s.scFilterR = {};
        s.mainFilterL = {};
        s.mainFilterR = {};
        s.envelope = 0.0f;
    });

    tool::StereoIO io(audio);

    const float omega = 2.0f * static_cast<float>(std::numbers::pi) * freq / static_cast<float>(sr);
    const float sn = std::sin(omega);
    const float cs = std::cos(omega);

    const float alpha_sc = sn / (2.0f * 0.707f);
    const float norm_sc_inv = 1.0f / (1.0f + alpha_sc);
    const float b0_sc = ((1.0f + cs) * 0.5f) * norm_sc_inv;
    const float b1_sc = -(1.0f + cs) * norm_sc_inv;
    const float b2_sc = b0_sc;
    const float a1_sc = (-2.0f * cs) * norm_sc_inv;
    const float a2_sc = (1.0f - alpha_sc) * norm_sc_inv;

    const float alpha = sn / (2.0f * q);

    float c_b0 = state.cur_b0;
    float c_b1 = state.cur_b1;
    float c_b2 = state.cur_b2;
    float c_a1 = state.cur_a1;
    float c_a2 = state.cur_a2;

    float envelope = state.envelope;

    for (int32_t i = 0; i < total_samples; i += tool::kBlockSize) {
        const int32_t block_count = std::min(tool::kBlockSize, total_samples - i);
        float* pL = io.L() + i;
        float* pR = io.R() + i;

        for (int32_t k = 0; k < block_count; ++k) {
            const float scL = state.scFilterL.Process(pL[k], b0_sc, b1_sc, b2_sc, a1_sc, a2_sc);
            const float scR = state.scFilterR.Process(pR[k], b0_sc, b1_sc, b2_sc, a1_sc, a2_sc);
            const float sc_level = std::max(std::abs(scL), std::abs(scR));

            if (sc_level > envelope)
                envelope = att_coeff * (envelope - sc_level) + sc_level;
            else
                envelope = rel_coeff * (envelope - sc_level) + sc_level;

            if ((i + k) % CONTROL_RATE == 0) {
                float gain_db = 0.0f;
                if (envelope > thresh_lin) {
                    const float over = envelope - thresh_lin;
                    const float ratio = std::min(1.0f, over * 4.0f);
                    gain_db = max_cut * ratio;
                }

                const float A = std::pow(10.0f, gain_db * 0.025f);
                const float norm = 1.0f + alpha / A;
                const float norm_inv = 1.0f / norm;

                c_b0 = (1.0f + alpha * A) * norm_inv;
                c_b1 = (-2.0f * cs) * norm_inv;
                c_b2 = (1.0f - alpha * A) * norm_inv;
                c_a1 = (-2.0f * cs) * norm_inv;
                c_a2 = (1.0f - alpha / A) * norm_inv;
            }

            pL[k] = state.mainFilterL.Process(pL[k], c_b0, c_b1, c_b2, c_a1, c_a2);
            pR[k] = state.mainFilterR.Process(pR[k], c_b0, c_b1, c_b2, c_a1, c_a2);
        }
    }

    state.envelope = envelope;
    state.cur_b0 = c_b0;
    state.cur_b1 = c_b1;
    state.cur_b2 = c_b2;
    state.cur_a1 = c_a1;
    state.cur_a2 = c_a2;

    io.Commit();
    return true;
}

} // namespace

void CleanupDeEsserResources() {
    g_states.Clear();
}

FILTER_PLUGIN_TABLE filter_plugin_table_deesser = tool::MakeAudioFilterTable(TOOL_NAME, filter_items_deesser, func_proc_audio_deesser);
