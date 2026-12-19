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

constexpr auto TOOL_NAME = L"Chain Comp";

FILTER_ITEM_TRACK chain_comp_id(L"ID", 1.0, 1.0, ChainManager::MAX_ID, 1.0, nullptr, 1.0);
FILTER_ITEM_TRACK chain_comp_thresh(L"Threshold", -20.0, -60.0, 0.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK chain_comp_ratio(L"Ratio", 4.0, 1.0, 20.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK chain_comp_attack(L"Attack", 5.0, 0.1, 100.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK chain_comp_release(L"Release", 50.0, 10.0, 1000.0, 1.0, nullptr, 1.0);
FILTER_ITEM_TRACK chain_comp_makeup(L"Makeup", 0.0, 0.0, 20.0, 0.1, nullptr, 1.0);

std::vector<void*> filter_items_chain_comp = FilterItemHelper::ItemList()
                                                 .Add(
                                                     chain_comp_id,
                                                     chain_comp_thresh,
                                                     chain_comp_ratio,
                                                     chain_comp_attack,
                                                     chain_comp_release,
                                                     chain_comp_makeup)
                                                 .Build();

struct ChainCompState : ChainReceiverState {
    double comp_envelope = 0.0;
    int64_t last_sample_index = -1;
};

tool::StateRegistry<ChainCompState> g_states;

bool func_proc_audio_chain_comp(FILTER_PROC_AUDIO* audio) {
    const int32_t total_samples = audio->object->sample_num;
    if (total_samples <= 0) return true;

    const int32_t id_idx = static_cast<int32_t>(chain_comp_id.value) - 1;
    const double comp_th_db = chain_comp_thresh.value;
    const double comp_ratio = chain_comp_ratio.value;
    const double comp_att_ms = chain_comp_attack.value;
    const double comp_rel_ms = chain_comp_release.value;
    const double comp_makeup_db = chain_comp_makeup.value;

    if (id_idx < 0 || id_idx >= ChainManager::MAX_ID) return true;
    if (comp_ratio == 1.0 && comp_makeup_db == 0.0) return true;

    ChainCompState& state = g_states.Acquire(audio, [](ChainCompState& s) { s.comp_envelope = 0.0; });

    const double Fs = tool::SampleRate(audio);
    const double comp_att_coef = tool::SmoothingCoef(std::max(0.1, comp_att_ms), Fs);
    const double comp_rel_coef = tool::SmoothingCoef(std::max(0.1, comp_rel_ms), Fs);
    const double makeup_lin = tool::DbToLinear(comp_makeup_db);

    tool::StereoIO io(audio);
    const double trigger_abs = ChainManager::ReadSidechainLevel(id_idx, state);

    double current_comp_env = state.comp_envelope;
    alignas(32) float temp_gain[tool::kBlockSize];

    for (int32_t i = 0; i < total_samples; i += tool::kBlockSize) {
        const int32_t block_count = std::min(tool::kBlockSize, total_samples - i);

        for (int32_t k = 0; k < block_count; ++k) {
            if (trigger_abs > current_comp_env)
                current_comp_env += comp_att_coef * (trigger_abs - current_comp_env);
            else
                current_comp_env += comp_rel_coef * (trigger_abs - current_comp_env);

            const double env_db = tool::EnvelopeToDb(current_comp_env);
            double gain_reduction_db = 0.0;
            if (env_db > comp_th_db) {
                gain_reduction_db = (env_db - comp_th_db) * (1.0 / comp_ratio - 1.0);
            }
            double comp_gain = tool::DbToLinear(gain_reduction_db);
            comp_gain *= makeup_lin;

            temp_gain[k] = static_cast<float>(comp_gain);
        }

        Avx2Utils::MultiplyBufferAVX2(io.L() + i, temp_gain, block_count);
        Avx2Utils::MultiplyBufferAVX2(io.R() + i, temp_gain, block_count);
    }

    state.comp_envelope = current_comp_env;
    io.Commit();
    return true;
}

} // namespace

void CleanupChainCompResources() {
    g_states.Clear();
}

FILTER_PLUGIN_TABLE filter_plugin_table_chain_comp = tool::MakeAudioFilterTable(TOOL_NAME, filter_items_chain_comp, func_proc_audio_chain_comp);
