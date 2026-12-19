#include "Avx2Utils.h"
#include "Eap2Common.h"
#include "FilterItemHelper.h"
#include "ToolCommon.h"

#include <algorithm>
#include <utility>
#include <vector>

namespace {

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
    { nullptr }
};

FILTER_ITEM_SELECT tool_mono_mode(L"Mono Mode", std::to_underlying(MonoMode::Off), mono_mode_list);

std::vector<void*> filter_items_utility = FilterItemHelper::ItemList()
                                              .Add(
                                                  tool_gain,
                                                  tool_pan,
                                                  tool_swap_s,
                                                  tool_inv_l_s,
                                                  tool_inv_r_s,
                                                  tool_mono_mode)
                                              .Build();

bool func_proc_audio_utility(FILTER_PROC_AUDIO* audio) {
    if (audio->object->sample_num <= 0) return true;

    const float gain_val = static_cast<float>(tool_gain.value);
    const float pan_val = static_cast<float>(tool_pan.value);
    const bool do_swap = tool_swap_s.value;
    const bool do_inv_l = tool_inv_l_s.value;
    const bool do_inv_r = tool_inv_r_s.value;
    const auto mono_mode = static_cast<MonoMode>(tool_mono_mode.value);

    if (gain_val == 100.0f && pan_val == 0.0f && !do_swap && !do_inv_l && !do_inv_r && mono_mode == MonoMode::Off) {
        return true;
    }

    tool::StereoIO io(audio);
    const size_t n = static_cast<size_t>(io.samples());
    const bool stereo = io.channels() >= 2;

    if (do_swap && stereo) Avx2Utils::SwapChannelsAVX2(io.L(), io.R(), n);

    if (do_inv_l) Avx2Utils::InvertBufferAVX2(io.L(), n);
    if (do_inv_r && stereo) Avx2Utils::InvertBufferAVX2(io.R(), n);

    if (stereo) {
        switch (mono_mode) {
            case MonoMode::Mix:
                Avx2Utils::MatrixMixStereoAVX2(io.L(), io.R(), io.L(), io.R(), n, 0.5f, 0.5f, 0.5f, 0.5f);
                break;
            case MonoMode::LeftToStereo:
                Avx2Utils::CopyBufferAVX2(io.R(), io.L(), n);
                break;
            case MonoMode::RightToStereo:
                Avx2Utils::CopyBufferAVX2(io.L(), io.R(), n);
                break;
            case MonoMode::Off:
                break;
        }
    }

    const float gain_ratio = gain_val / 100.0f;
    const float pan_l = (pan_val > 0.0f) ? (1.0f - pan_val / 100.0f) : 1.0f;
    const float pan_r = (pan_val < 0.0f) ? (1.0f + pan_val / 100.0f) : 1.0f;

    const float final_scale_l = pan_l * gain_ratio;
    const float final_scale_r = pan_r * gain_ratio;

    if (final_scale_l != 1.0f) Avx2Utils::ScaleBufferAVX2(io.L(), io.L(), n, final_scale_l);
    if (stereo && final_scale_r != 1.0f) Avx2Utils::ScaleBufferAVX2(io.R(), io.R(), n, final_scale_r);

    io.Commit();
    return true;
}

} // namespace

FILTER_PLUGIN_TABLE filter_plugin_table_utility = tool::MakeAudioFilterTable(TOOL_NAME, filter_items_utility, func_proc_audio_utility);
