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

constexpr auto TOOL_NAME = L"Dynamics";

FILTER_ITEM_GROUP gate_group(L"Gate Settings", true);
FILTER_ITEM_TRACK dyn_gate_thresh(L"Gate Threshold", -60.0, -90.0, 0.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK dyn_gate_att(L"Gate Attack", 10.0, 0.1, 100.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK dyn_gate_rel(L"Gate Release", 200.0, 10.0, 2000.0, 1.0, nullptr, 1.0);
FILTER_ITEM_GROUP comp_group(L"Compressor Settings", true);
FILTER_ITEM_TRACK dyn_comp_thresh(L"Comp Threshold", 0.0, -60.0, 0.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK dyn_comp_ratio(L"Comp Ratio", 1.0, 1.0, 20.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK dyn_comp_attack(L"Comp Attack", 5.0, 0.1, 100.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK dyn_comp_release(L"Comp Release", 50.0, 10.0, 1000.0, 1.0, nullptr, 1.0);
FILTER_ITEM_TRACK dyn_comp_makeup(L"Makeup Gain", 0.0, 0.0, 30.0, 0.1, nullptr, 1.0);
FILTER_ITEM_GROUP upcomp_group(L"Upward Comp Settings", true);
FILTER_ITEM_TRACK dyn_upcomp_thresh(L"Upward Thresh", -40.0, -90.0, 0.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK dyn_upcomp_ratio(L"Upward Ratio", 1.0, 1.0, 20.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK dyn_upcomp_range(L"Upward Range", 12.0, 0.0, 60.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK dyn_upcomp_attack(L"Upward Attack", 5.0, 0.1, 100.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK dyn_upcomp_release(L"Upward Release", 50.0, 10.0, 1000.0, 1.0, nullptr, 1.0);
FILTER_ITEM_GROUP lim_group(L"", true);
FILTER_ITEM_TRACK dyn_limiter(L"Limiter", 0.0, -20.0, 0.0, 0.1, nullptr, 1.0);

std::vector<void*> filter_items_dynamics = FilterItemHelper::ItemList()
                                               .Add(
                                                   gate_group,
                                                   dyn_gate_thresh,
                                                   dyn_gate_att,
                                                   dyn_gate_rel,
                                                   comp_group,
                                                   dyn_comp_thresh,
                                                   dyn_comp_ratio,
                                                   dyn_comp_attack,
                                                   dyn_comp_release,
                                                   dyn_comp_makeup,
                                                   upcomp_group,
                                                   dyn_upcomp_thresh,
                                                   dyn_upcomp_ratio,
                                                   dyn_upcomp_range,
                                                   dyn_upcomp_attack,
                                                   dyn_upcomp_release,
                                                   lim_group,
                                                   dyn_limiter)
                                               .Build();

struct DynamicsState {
    double gate_gain = 1.0;
    double comp_envelope = 0.0;
    double upcomp_envelope = 0.0;
    int64_t last_sample_index = -1;
};

tool::StateRegistry<DynamicsState> g_states;

bool func_proc_audio_dynamics(FILTER_PROC_AUDIO* audio) {
    const int32_t total_samples = audio->object->sample_num;
    if (total_samples <= 0) return true;

    const double gate_th_db = dyn_gate_thresh.value;
    const double gate_att_ms = dyn_gate_att.value;
    const double gate_rel_ms = dyn_gate_rel.value;

    const double comp_th_db = dyn_comp_thresh.value;
    const double comp_ratio = dyn_comp_ratio.value;
    const double comp_att_ms = dyn_comp_attack.value;
    const double comp_rel_ms = dyn_comp_release.value;
    const double comp_makeup_db = dyn_comp_makeup.value;

    const double upcomp_th_db = dyn_upcomp_thresh.value;
    const double upcomp_ratio = dyn_upcomp_ratio.value;
    const double upcomp_range_db = dyn_upcomp_range.value;
    const double upcomp_att_ms = dyn_upcomp_attack.value;
    const double upcomp_rel_ms = dyn_upcomp_release.value;

    const double lim_db = dyn_limiter.value;

    if (gate_th_db <= -90.0 && comp_ratio == 1.0 && comp_makeup_db == 0.0 && upcomp_ratio == 1.0 && lim_db >= 0.0)
        return true;

    DynamicsState& state = g_states.AcquireReset(audio);

    const double Fs = tool::SampleRate(audio);
    const double gate_th_lin = tool::DbToLinear(gate_th_db);
    const double gate_rel_coef = tool::SmoothingCoef(std::max(0.1, gate_rel_ms), Fs);
    const double gate_atk_coef = tool::SmoothingCoef(std::max(0.1, gate_att_ms), Fs);
    const double comp_att_coef = tool::SmoothingCoef(std::max(0.1, comp_att_ms), Fs);
    const double comp_rel_coef = tool::SmoothingCoef(std::max(0.1, comp_rel_ms), Fs);
    const double upcomp_att_coef = tool::SmoothingCoef(std::max(0.1, upcomp_att_ms), Fs);
    const double upcomp_rel_coef = tool::SmoothingCoef(std::max(0.1, upcomp_rel_ms), Fs);
    const double makeup_lin = tool::DbToLinear(comp_makeup_db);
    const bool use_comp = (comp_ratio > 1.0 || comp_makeup_db > 0.0);
    const bool use_upcomp = (upcomp_ratio > 1.0);
    const float lim_lin = static_cast<float>(tool::DbToLinear(lim_db));

    tool::StereoIO io(audio);
    const auto n = static_cast<size_t>(total_samples);
    float* const peak_buf = tool::ScratchBuffer<0>(n);
    float* const gate_target_buf = tool::ScratchBuffer<1>(n);

    double current_gate_gain = state.gate_gain;
    double current_comp_env = state.comp_envelope;
    double current_upcomp_env = state.upcomp_envelope;

    Avx2Utils::PeakDetectStereoAVX2(peak_buf, io.L(), io.R(), n);
    Avx2Utils::ThresholdAVX2(gate_target_buf, peak_buf, n, static_cast<float>(gate_th_lin));

    alignas(32) float temp_gain[tool::kBlockSize];

    for (int32_t i = 0; i < total_samples; i += tool::kBlockSize) {
        const int32_t block_count = std::min(tool::kBlockSize, total_samples - i);
        float* pL = io.L() + i;
        float* pR = io.R() + i;
        const float* p_peak = peak_buf + i;
        const float* p_gate_target = gate_target_buf + i;

        for (int32_t k = 0; k < block_count; ++k) {
            const double gate_target = p_gate_target[k] > 0.5f ? 1.0 : 0.0;
            tool::FollowEnvelope(current_gate_gain, gate_target, gate_atk_coef, gate_rel_coef);

            const double gated_abs = p_peak[k] * current_gate_gain;

            double comp_gain = 1.0;
            if (use_comp) {
                tool::FollowEnvelope(current_comp_env, gated_abs, comp_att_coef, comp_rel_coef);

                const double env_db = tool::EnvelopeToDb(current_comp_env);
                double gain_reduction_db = 0.0;

                if (env_db > comp_th_db) {
                    gain_reduction_db = (env_db - comp_th_db) * (1.0 / comp_ratio - 1.0);
                }
                comp_gain = tool::DbToLinear(gain_reduction_db);
                comp_gain *= makeup_lin;
            }

            const double comped_abs = gated_abs * comp_gain;

            double upcomp_gain = 1.0;
            if (use_upcomp) {
                tool::FollowEnvelope(current_upcomp_env, comped_abs, upcomp_att_coef, upcomp_rel_coef);

                const double up_env_db = tool::EnvelopeToDb(current_upcomp_env);
                double gain_increase_db = 0.0;

                if (up_env_db < upcomp_th_db) {
                    gain_increase_db = (upcomp_th_db - up_env_db) * (1.0 - 1.0 / upcomp_ratio);
                    gain_increase_db = std::min(gain_increase_db, upcomp_range_db);
                }
                upcomp_gain = tool::DbToLinear(gain_increase_db);
            }
            temp_gain[k] = static_cast<float>(current_gate_gain * comp_gain * upcomp_gain);
        }

        Avx2Utils::MultiplyBufferAVX2(pL, temp_gain, block_count);
        Avx2Utils::MultiplyBufferAVX2(pR, temp_gain, block_count);

        if (lim_db < 0.0) {
            Avx2Utils::HardClipAVX2(pL, block_count, -lim_lin, lim_lin);
            Avx2Utils::HardClipAVX2(pR, block_count, -lim_lin, lim_lin);
        }
    }

    state.gate_gain = current_gate_gain;
    state.comp_envelope = current_comp_env;
    state.upcomp_envelope = current_upcomp_env;

    io.Commit();
    return true;
}

} // namespace

void CleanupDynamicsResources() {
    g_states.Clear();
}

FILTER_PLUGIN_TABLE filter_plugin_table_dynamics = tool::MakeAudioFilterTable(TOOL_NAME, filter_items_dynamics, func_proc_audio_dynamics);
