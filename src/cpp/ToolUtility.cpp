#include "Avx2Utils.h"
#include "Eap2Common.h"
#include "FilterItemHelper.h"

#include <algorithm>
#include <vector>

constexpr auto TOOL_NAME = L"Utility";

enum class MonoMode : int32_t {
    Off = 0,
    Mix,
    LeftToStereo,
    RightToStereo,
};

FILTER_ITEM_TRACK tool_gain(L"Gain", 100.0, 0.0, 1000.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK tool_pan(L"Pan(L-R)", 0.0, -100.0, 100.0, 0.1, nullptr, 1.0);
FILTER_ITEM_CHECK_SECTION tool_swap_s(L"Swap(L/R) (Each section)", false, false);
FILTER_ITEM_CHECK_SECTION tool_inv_l_s(L"Invert L (Each section)", false, false);
FILTER_ITEM_CHECK_SECTION tool_inv_r_s(L"Invert R (Each section)", false, false);

FILTER_ITEM_SELECT::ITEM mono_mode_list[] = {
    { L"Stereo (Off)", std::to_underlying(MonoMode::Off) },
    { L"Mix (L+R)", std::to_underlying(MonoMode::Mix) },
    { L"Left to Stereo", std::to_underlying(MonoMode::LeftToStereo) },
    { L"Right to Stereo", std::to_underlying(MonoMode::RightToStereo) },
    { nullptr, 0 }
};

FILTER_ITEM_SELECT tool_mono_mode(L"Mono Mode", 0, mono_mode_list);

static std::vector<void*> filter_items_utility = FilterItemHelper::ItemList()
                                                     .Add(
                                                         tool_gain,
                                                         tool_pan,
                                                         tool_swap_s,
                                                         tool_inv_l_s,
                                                         tool_inv_r_s,
                                                         tool_mono_mode)
                                                     .Build();

bool func_proc_audio_utility(FILTER_PROC_AUDIO* audio) {
    int32_t total_samples = audio->object->sample_num;
    if (total_samples <= 0) return true;
    int32_t channels = std::min(2, audio->object->channel_num);

    float gain_val = static_cast<float>(tool_gain.value);
    float pan_val = static_cast<float>(tool_pan.value);
    bool do_swap = tool_swap_s.value;
    bool do_inv_l = tool_inv_l_s.value;
    bool do_inv_r = tool_inv_r_s.value;

    int32_t mono_mode = tool_mono_mode.value;

    if (gain_val == 100.0f && pan_val == 0.0f && !do_swap && !do_inv_l && !do_inv_r && mono_mode == 0) {
        return true;
    }

    thread_local std::vector<float> bufL, bufR;
    if (bufL.size() < static_cast<size_t>(total_samples)) {
        bufL.resize(total_samples);
        bufR.resize(total_samples);
    }

    if (channels >= 1) audio->get_sample_data(bufL.data(), 0);
    if (channels >= 2) audio->get_sample_data(bufR.data(), 1);
    else if (channels == 1) Avx2Utils::CopyBufferAVX2(bufR.data(), bufL.data(), total_samples);

    if (do_swap && channels >= 2) {
        Avx2Utils::SwapChannelsAVX2(bufL.data(), bufR.data(), total_samples);
    }

    if (do_inv_l) Avx2Utils::InvertBufferAVX2(bufL.data(), total_samples);
    if (do_inv_r && channels >= 2) Avx2Utils::InvertBufferAVX2(bufR.data(), total_samples);

    if (channels >= 2) {
        switch (mono_mode) {
            case 1:
                Avx2Utils::MatrixMixStereoAVX2(
                    bufL.data(), bufR.data(),
                    bufL.data(), bufR.data(),
                    total_samples,
                    0.5f, 0.5f, 0.5f, 0.5f);
                break;
            case 2:
                Avx2Utils::CopyBufferAVX2(bufR.data(), bufL.data(), total_samples);
                break;
            case 3:
                Avx2Utils::CopyBufferAVX2(bufL.data(), bufR.data(), total_samples);
                break;
            default:
                break;
        }
    }

    float gain_ratio = gain_val / 100.0f;
    float pan_l = (pan_val > 0.0f) ? (1.0f - pan_val / 100.0f) : 1.0f;
    float pan_r = (pan_val < 0.0f) ? (1.0f + pan_val / 100.0f) : 1.0f;

    float final_scale_l = pan_l * gain_ratio;
    float final_scale_r = pan_r * gain_ratio;

    if (final_scale_l != 1.0f) Avx2Utils::ScaleBufferAVX2(bufL.data(), bufL.data(), total_samples, final_scale_l);
    if (channels >= 2 && final_scale_r != 1.0f) Avx2Utils::ScaleBufferAVX2(bufR.data(), bufR.data(), total_samples, final_scale_r);

    if (channels >= 1) audio->set_sample_data(bufL.data(), 0);
    if (channels >= 2) audio->set_sample_data(bufR.data(), 1);

    return true;
}

FILTER_PLUGIN_TABLE filter_plugin_table_utility = {
    TYPE_AUDIO_FILTER_OBJECT,
    gen_tool_name(TOOL_NAME),
    eap2::label.c_str(),
    gen_filter_info(TOOL_NAME),
    filter_items_utility.data(),
    nullptr,
    func_proc_audio_utility,
    nullptr,
    nullptr
};
