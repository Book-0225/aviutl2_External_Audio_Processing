#include "Avx2Utils.h"
#include "Eap2Common.h"
#include "FilterItemHelper.h"
#include "ToolCommon.h"

#include <algorithm>
#include <vector>

namespace {

constexpr auto TOOL_NAME = L"Stereo";

FILTER_ITEM_TRACK tool_width(L"Width", 100.0, 0.0, 200.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK tool_mid(L"Mid Level", 100.0, 0.0, 200.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK tool_side(L"Side Level", 100.0, 0.0, 200.0, 0.1, nullptr, 1.0);

std::vector<void*> filter_items_stereo = FilterItemHelper::ItemList()
                                             .Add(
                                                 tool_width,
                                                 tool_mid,
                                                 tool_side)
                                             .Build();

bool func_proc_audio_stereo(FILTER_PROC_AUDIO* audio) {
    if (audio->object->sample_num <= 0) return true;

    const float width_val = static_cast<float>(tool_width.value);
    const float mid_val = static_cast<float>(tool_mid.value);
    const float side_val = static_cast<float>(tool_side.value);

    if (width_val == 100.0f && mid_val == 100.0f && side_val == 100.0f) {
        return true;
    }

    tool::StereoIO io(audio);
    const size_t n = static_cast<size_t>(io.samples());

    const float width_ratio = width_val / 100.0f;
    const float mid_ratio = mid_val / 100.0f;
    const float side_ratio = side_val / 100.0f;

    if (io.channels() >= 2) {
        const float term_common = 0.5f * mid_ratio;
        const float term_diff = 0.5f * width_ratio * side_ratio;

        const float coeff_same = term_common + term_diff;
        const float coeff_swap = term_common - term_diff;

        Avx2Utils::MatrixMixStereoAVX2(io.L(), io.R(), io.L(), io.R(), n, coeff_same, coeff_swap, coeff_swap, coeff_same);
    } else {
        Avx2Utils::ScaleBufferAVX2(io.L(), io.L(), n, mid_ratio);
        Avx2Utils::CopyBufferAVX2(io.R(), io.L(), n);
    }

    io.Commit();
    return true;
}

} // namespace

FILTER_PLUGIN_TABLE filter_plugin_table_stereo = tool::MakeAudioFilterTable(TOOL_NAME, filter_items_stereo, func_proc_audio_stereo);
