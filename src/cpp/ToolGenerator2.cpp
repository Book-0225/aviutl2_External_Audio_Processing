#include "Avx2Utils.h"
#include "Eap2Common.h"
#include "FilterItemHelper.h"
#include "SynthCommon.h"
#include "ToolCommon.h"

#include <algorithm>
#include <cmath>
#include <map>
#include <mutex>
#include <vector>

namespace {

constexpr auto TOOL_NAME = L"Generator";

FILTER_ITEM_SELECT gen_type2(L"波形", 0, gen_type_list);
FILTER_ITEM_TRACK gen_freq2(L"周波数", 440.0, 20.0, 20000.0, 1.0, nullptr, 1.0);
FILTER_ITEM_TRACK gen_attack(L"アタック", 0.0, 0.0, 2000.0, 1.0, nullptr, 1.0);
FILTER_ITEM_TRACK gen_decay(L"ディケイ", 0.0, 0.0, 5000.0, 1.0, nullptr, 1.0);
FILTER_ITEM_TRACK gen_sustain(L"サスティン", 0.0, -60.0, 0.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK gen_release(L"リリース", 0.0, 0.0, 5000.0, 1.0, nullptr, 1.0);
FILTER_ITEM_TRACK gen_timbre(L"音色", 0.0, 0.0, 1.0, 0.01, nullptr, 1.0);
FILTER_ITEM_TRACK gen_cutoff(L"カットオフ", 1.0, 0.0, 1.0, 0.01, nullptr, 1.0);
FILTER_ITEM_TRACK gen_reso(L"レゾナンス", 0.0, 0.0, 1.0, 0.01, nullptr, 1.0);
FILTER_ITEM_TRACK gen_detune(L"デチューン", 0.0, 0.0, 1.0, 0.01, nullptr, 1.0);
FILTER_ITEM_TRACK gen_offset(L"オフセット", 0.0, 0.0, 600.0, 0.001, nullptr, 1.0);
FILTER_ITEM_TRACK gen_duration(L"長さ", 0.0, 0.0, 600.0, 0.001, L"オブジェクト長", 1.0);

struct GenData {
    char uuid[40] = { 0 };
    int32_t last_type = -1;
};

FILTER_ITEM_DATA<GenData> gen_data2(L"GEN_DATA");

std::vector<void*> filter_items_generator2 = FilterItemHelper::ItemList()
                                                 .Add(
                                                     gen_type2,
                                                     gen_freq2,
                                                     gen_attack,
                                                     gen_decay,
                                                     gen_sustain,
                                                     gen_release,
                                                     gen_timbre,
                                                     gen_cutoff,
                                                     gen_reso,
                                                     gen_detune,
                                                     gen_data2,
                                                     gen_offset,
                                                     gen_duration)
                                                 .Build();

struct GeneratorObjState {
    VoiceState voice;
    bool initialized = false;
    int64_t last_sample_index = -1;
};

tool::StateRegistry<GeneratorObjState> g_states;

bool func_proc_audio_generator2(FILTER_PROC_AUDIO* audio) {
    const int32_t total_samples = audio->object->sample_num;
    if (total_samples <= 0) return true;
    const int32_t channels = tool::ChannelCount(audio);
    const int64_t current_obj_sample_index = audio->object->sample_index;
    const int64_t total_obj_samples = audio->object->sample_total;

    SynthParams p;
    p.type = gen_type2.value;
    p.freq = static_cast<float>(gen_freq2.value);
    p.attack = gen_attack.value / 1000.0;
    p.decay = gen_decay.value / 1000.0;
    p.sustain = static_cast<float>(tool::DbToLinear(gen_sustain.value));
    p.release = gen_release.value / 1000.0;
    p.timbre = static_cast<float>(gen_timbre.value);
    p.filter_cutoff = static_cast<float>(gen_cutoff.value);
    p.filter_res = static_cast<float>(gen_reso.value);
    p.detune = static_cast<float>(gen_detune.value);

    const double Fs = tool::SampleRate(audio);
    const double total_duration_sec = total_obj_samples / Fs;
    const double offset_sec = gen_offset.value;
    const double duration_sec = (gen_duration.value > 0.0)
                                    ? gen_duration.value
                                    : (total_duration_sec - offset_sec);
    const double sound_end_sec = offset_sec + duration_sec;

    GeneratorObjState& state = g_states.Acquire(audio, [](GeneratorObjState& s) { s.voice.init(); });
    const double block_start_sec = current_obj_sample_index / Fs;
    const double block_end_sec = (current_obj_sample_index + total_samples) / Fs;
    if (!state.initialized || (block_start_sec < offset_sec && block_end_sec >= offset_sec)) {
        state.voice.init();
        state.initialized = true;
    }
    VoiceState& voice = state.voice;

    const auto n = static_cast<size_t>(total_samples);
    float* const genL = tool::ScratchBuffer<0>(n);
    float* const genR = tool::ScratchBuffer<1>(n);

    for (int32_t i = 0; i < total_samples; ++i) {
        const int64_t current_pos = current_obj_sample_index + i;
        const double elapsed = current_pos / Fs;
        if (elapsed < offset_sec || elapsed >= sound_end_sec) {
            genL[i] = 0.0f;
            genR[i] = 0.0f;
            continue;
        }
        const StereoSample s = GenerateSampleStereo(voice, p, elapsed - offset_sec, Fs, duration_sec);
        genL[i] = static_cast<float>(s.l);
        genR[i] = static_cast<float>(s.r);
    }

    if (channels >= 1) audio->set_sample_data(genL, 0);
    if (channels >= 2) audio->set_sample_data(genR, 1);
    return true;
}

} // namespace

void CleanupGeneratorResources2() {
    g_states.Clear();
}

FILTER_PLUGIN_TABLE filter_plugin_table_generator2 = tool::MakeAudioFilterTable<TYPE_AUDIO_MEDIA>(TOOL_NAME, filter_items_generator2, func_proc_audio_generator2);
