#include "Avx2Utils.h"
#include "ChainManager.h"
#include "Eap2Common.h"
#include "FilterItemHelper.h"
#include "ToolCommon.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <numbers>
#include <vector>

namespace {

constexpr auto TOOL_NAME = L"Chain Dynamic EQ";
constexpr int32_t CONTROL_RATE = 8;

FILTER_ITEM_TRACK deq_id(L"ID", 1.0, 1.0, ChainManager::MAX_ID, 1.0, nullptr, 1.0);
FILTER_ITEM_TRACK deq_freq(L"Frequency", 1000.0, 20.0, 20000.0, 1.0, nullptr, 1.0);
FILTER_ITEM_TRACK deq_q(L"Q", 1.0, 0.1, 20.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK deq_gain(L"Reduction", 6.0, 0.0, 24.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK deq_thresh(L"Threshold", -20.0, -60.0, 0.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK deq_att(L"Attack", 10.0, 0.0, 500.0, 1.0, nullptr, 1.0);
FILTER_ITEM_TRACK deq_rel(L"Release", 100.0, 0.0, 2000.0, 1.0, nullptr, 1.0);

std::vector<void*> filter_items_chain_dyn_eq = FilterItemHelper::ItemList()
                                                   .Add(
                                                       deq_id,
                                                       deq_freq,
                                                       deq_q,
                                                       deq_gain,
                                                       deq_thresh,
                                                       deq_att,
                                                       deq_rel)
                                                   .Build();

struct DynEqState : ChainReceiverState {
    tool::BiquadState filterL, filterR;
    double envelope = 0.0;
    int64_t last_sample_index = -1;
    float c_b0 = 1.0f, c_b1 = 0.0f, c_b2 = 0.0f, c_a1 = 0.0f, c_a2 = 0.0f;
};

tool::StateRegistry<DynEqState> g_states;

bool func_proc_audio_chain_dyn_eq(FILTER_PROC_AUDIO* audio) {
    const int32_t total_samples = audio->object->sample_num;
    if (total_samples <= 0) return true;

    const int32_t id_idx = static_cast<int32_t>(deq_id.value) - 1;
    if (id_idx < 0 || id_idx >= ChainManager::MAX_ID) return true;

    const double freq = deq_freq.value;
    const double q = deq_q.value;
    const double max_reduction_db = -deq_gain.value;
    const double thresh_db = deq_thresh.value;
    const double att_ms = deq_att.value;
    const double rel_ms = deq_rel.value;

    DynEqState& state = g_states.Acquire(audio, [](DynEqState& s) {
        s.filterL = {};
        s.filterR = {};
        s.envelope = 0.0;
    });

    const double Fs = tool::SampleRate(audio);
    const double att_coef = tool::SmoothingCoef(std::max(0.1, att_ms), Fs);
    const double rel_coef = tool::SmoothingCoef(std::max(0.1, rel_ms), Fs);
    const double omega = 2.0 * std::numbers::pi * freq / Fs;
    const double sn = std::sin(omega);
    const double cs = std::cos(omega);
    const double alpha = sn / (2.0 * q);

    const double trigger_abs = ChainManager::ReadSidechainLevel(id_idx, state);

    tool::StereoIO io(audio);

    double current_env = state.envelope;
    float c_b0 = state.c_b0, c_b1 = state.c_b1, c_b2 = state.c_b2;
    float c_a1 = state.c_a1, c_a2 = state.c_a2;

    for (int32_t i = 0; i < total_samples; i += tool::kBlockSize) {
        const int32_t block_count = std::min(tool::kBlockSize, total_samples - i);
        float* pL = io.L() + i;
        float* pR = io.R() + i;

        for (int32_t k = 0; k < block_count; ++k) {
            if (trigger_abs > current_env)
                current_env += att_coef * (trigger_abs - current_env);
            else
                current_env += rel_coef * (trigger_abs - current_env);

            if ((i + k) % CONTROL_RATE == 0) {
                const double env_db = tool::EnvelopeToDb(current_env);
                double current_gain_db = 0.0;

                if (env_db > thresh_db) {
                    const double over_db = env_db - thresh_db;
                    const double ratio = std::min(1.0, over_db / 20.0);
                    current_gain_db = max_reduction_db * ratio;
                }

                const double A = std::pow(10.0, current_gain_db * 0.025);
                const double norm = 1.0 + alpha / A;
                const double norm_inv = 1.0 / norm;

                c_b0 = static_cast<float>((1.0 + alpha * A) * norm_inv);
                c_b1 = static_cast<float>((-2.0 * cs) * norm_inv);
                c_b2 = static_cast<float>((1.0 - alpha * A) * norm_inv);
                c_a1 = static_cast<float>((-2.0 * cs) * norm_inv);
                c_a2 = static_cast<float>((1.0 - alpha / A) * norm_inv);
            }

            pL[k] = state.filterL.Process(pL[k], c_b0, c_b1, c_b2, c_a1, c_a2);
            pR[k] = state.filterR.Process(pR[k], c_b0, c_b1, c_b2, c_a1, c_a2);
        }
    }

    state.envelope = current_env;
    state.c_b0 = c_b0;
    state.c_b1 = c_b1;
    state.c_b2 = c_b2;
    state.c_a1 = c_a1;
    state.c_a2 = c_a2;

    io.Commit();
    return true;
}

} // namespace

void CleanupChainDynEQResources() {
    g_states.Clear();
}

FILTER_PLUGIN_TABLE filter_plugin_table_chain_dyn_eq = tool::MakeAudioFilterTable(TOOL_NAME, filter_items_chain_dyn_eq, func_proc_audio_chain_dyn_eq);
