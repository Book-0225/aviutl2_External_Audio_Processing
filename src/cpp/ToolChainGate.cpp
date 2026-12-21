#include "Avx2Utils.h"
#include "ChainManager.h"
#include "Eap2Common.h"
#include "FilterItemHelper.h"
#include "ToolCommon.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <mutex>
#include <vector>

namespace {

constexpr auto TOOL_NAME = L"Chain Gate";

FILTER_ITEM_TRACK chain_gate_id(L"ID", 1.0, 1.0, ChainManager::MAX_ID, 1.0, nullptr, 1.0);
FILTER_ITEM_TRACK chain_gate_thresh(L"Threshold", -20.0, -60.0, 0.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK chain_gate_ratio(L"Ratio", 4.0, 1.0, 20.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK chain_gate_attack(L"Attack", 5.0, 0.1, 100.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK chain_gate_release(L"Release", 50.0, 10.0, 1000.0, 1.0, nullptr, 1.0);

std::vector<void*> filter_items_chain_gate = FilterItemHelper::ItemList()
                                                 .Add(
                                                     chain_gate_id,
                                                     chain_gate_thresh,
                                                     chain_gate_ratio,
                                                     chain_gate_attack,
                                                     chain_gate_release)
                                                 .Build();

struct ChaingateState : ChainReceiverState {
    double gate_envelope = 0.0;
    int64_t last_sample_index = -1;
};

tool::StateRegistry<ChaingateState> g_states;

bool func_proc_audio_chain_gate(FILTER_PROC_AUDIO* audio) {
    const int32_t total_samples = audio->object->sample_num;
    if (total_samples <= 0) return true;

    const int32_t id_idx = static_cast<int32_t>(chain_gate_id.value) - 1;
    const double gate_th_db = chain_gate_thresh.value;
    const double gate_ratio = chain_gate_ratio.value;
    const double gate_att_ms = chain_gate_attack.value;
    const double gate_rel_ms = chain_gate_release.value;

    if (id_idx < 0 || id_idx >= ChainManager::MAX_ID) return true;
    if (gate_ratio == 1.0) return true;

    ChaingateState& state = g_states.Acquire(audio, [](ChaingateState& s) {
        s.gate_envelope = 0.0;
        s.missed_count.fill(0);
    });

    const double Fs = tool::SampleRate(audio);
    const double gate_att_coef = tool::SmoothingCoef(std::max(0.1, gate_att_ms), Fs);
    const double gate_rel_coef = tool::SmoothingCoef(std::max(0.1, gate_rel_ms), Fs);

    tool::StereoIO io(audio);
    const double trigger_abs = ChainManager::ReadSidechainLevel(id_idx, state);

    double current_gate_env = state.gate_envelope;
    alignas(32) float temp_gain[tool::kBlockSize];

    for (int32_t i = 0; i < total_samples; i += tool::kBlockSize) {
        const int32_t block_count = std::min(tool::kBlockSize, total_samples - i);

        for (int32_t k = 0; k < block_count; ++k) {
            if (trigger_abs > current_gate_env)
                current_gate_env += gate_att_coef * (trigger_abs - current_gate_env);
            else
                current_gate_env += gate_rel_coef * (trigger_abs - current_gate_env);

            const double env_db = tool::EnvelopeToDb(current_gate_env);
            double gain_reduction_db = 0.0;
            if (env_db < gate_th_db) {
                gain_reduction_db = (env_db - gate_th_db) * (gate_ratio - 1.0);
            }
            temp_gain[k] = static_cast<float>(tool::DbToLinear(gain_reduction_db));
        }

        Avx2Utils::MultiplyBufferAVX2(io.L() + i, temp_gain, block_count);
        Avx2Utils::MultiplyBufferAVX2(io.R() + i, temp_gain, block_count);
    }

    state.gate_envelope = current_gate_env;
    io.Commit();
    return true;
}

} // namespace

void CleanupChainGateResources() {
    g_states.Clear();
}

FILTER_PLUGIN_TABLE filter_plugin_table_chain_gate = tool::MakeAudioFilterTable(TOOL_NAME, filter_items_chain_gate, func_proc_audio_chain_gate);
