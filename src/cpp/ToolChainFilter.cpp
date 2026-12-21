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

constexpr auto TOOL_NAME = L"Chain Filter";
constexpr int32_t CONTROL_RATE = 8;

FILTER_ITEM_TRACK cfilt_id(L"ID", 1.0, 1.0, ChainManager::MAX_ID, 1.0, nullptr, 1.0);
FILTER_ITEM_TRACK cfilt_base(L"Base Freq", 400.0, 20.0, 20000.0, 1.0, nullptr, 1.0);
FILTER_ITEM_TRACK cfilt_mod(L"Mod Depth", 2000.0, -10000.0, 10000.0, 1.0, nullptr, 1.0);
FILTER_ITEM_TRACK cfilt_q(L"Resonance", 2.0, 0.1, 20.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK cfilt_att(L"Attack", 10.0, 0.0, 500.0, 1.0, nullptr, 1.0);
FILTER_ITEM_TRACK cfilt_rel(L"Release", 100.0, 0.0, 2000.0, 1.0, nullptr, 1.0);

std::vector<void*> filter_items_chain_filter = FilterItemHelper::ItemList()
                                                   .Add(
                                                       cfilt_id,
                                                       cfilt_base,
                                                       cfilt_mod,
                                                       cfilt_q,
                                                       cfilt_att,
                                                       cfilt_rel)
                                                   .Build();

struct ChainFilterState : ChainReceiverState {
    tool::BiquadState filterL, filterR;
    double envelope = 0.0;
    int64_t last_sample_index = -1;
    float c_b0 = 1.0f, c_b1 = 0.0f, c_b2 = 0.0f, c_a1 = 0.0f, c_a2 = 0.0f;
};

tool::StateRegistry<ChainFilterState> g_states;

bool func_proc_audio_chain_filter(FILTER_PROC_AUDIO* audio) {
    const int32_t total_samples = audio->object->sample_num;
    if (total_samples <= 0) return true;

    const int32_t id_idx = static_cast<int32_t>(cfilt_id.value) - 1;
    if (id_idx < 0 || id_idx >= ChainManager::MAX_ID) return true;

    const double base_freq = cfilt_base.value;
    const double mod_depth = cfilt_mod.value;
    const double q = cfilt_q.value;
    const double att_ms = cfilt_att.value;
    const double rel_ms = cfilt_rel.value;

    ChainFilterState& state = g_states.Acquire(audio, [](ChainFilterState& s) {
        s.filterL = {};
        s.filterR = {};
        s.envelope = 0.0;
    });

    const double Fs = tool::SampleRate(audio);
    const double att_coef = tool::SmoothingCoef(std::max(0.1, att_ms), Fs);
    const double rel_coef = tool::SmoothingCoef(std::max(0.1, rel_ms), Fs);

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
                double target_freq = base_freq + (current_env * mod_depth);
                if (target_freq < 20.0) target_freq = 20.0;
                if (target_freq > Fs * 0.45) target_freq = Fs * 0.45;

                const double omega = 2.0 * std::numbers::pi * target_freq / Fs;
                const double sn = std::sin(omega);
                const double cs = std::cos(omega);
                const double alpha = sn / (2.0 * q);
                const double norm = 1.0 + alpha;
                const double norm_inv = 1.0 / norm;

                c_b0 = static_cast<float>(((1.0 - cs) * 0.5) * norm_inv);
                c_b1 = static_cast<float>((1.0 - cs) * norm_inv);
                c_b2 = c_b0;
                c_a1 = static_cast<float>((-2.0 * cs) * norm_inv);
                c_a2 = static_cast<float>((1.0 - alpha) * norm_inv);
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

void CleanupChainFilterResources() {
    g_states.Clear();
}

FILTER_PLUGIN_TABLE filter_plugin_table_chain_filter = tool::MakeAudioFilterTable(TOOL_NAME, filter_items_chain_filter, func_proc_audio_chain_filter);
