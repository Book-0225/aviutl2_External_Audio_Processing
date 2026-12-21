#include "Avx2Utils.h"
#include "Eap2Common.h"
#include "Eap2Config.h"
#include "FastRng.h"
#include "FilterItemHelper.h"
#include "ObjectRename.h"
#include "PluginManager.h"
#include "StringUtils.h"
#include "ToolCommon.h"

#include <algorithm>
#include <cmath>
#include <format>
#include <iterator>
#include <map>
#include <mutex>
#include <numbers>
#include <random>
#include <string>
#include <vector>

namespace {

constexpr auto TOOL_NAME = L"Generator";

namespace generator_core {

enum class Waveform : int32_t {
    Sine = 0,
    Square = 1,
    Triangle = 2,
    Saw = 3,
    WhiteNoise = 4,
    PinkNoise = 5,
};

inline constexpr double kTwoPi = 2.0 * std::numbers::pi;

[[nodiscard]] constexpr float TriangleFromPhase(double phase) noexcept {
    const double t = phase / kTwoPi;
    if (t < 0.25) return static_cast<float>(4.0 * t);
    if (t < 0.75) return static_cast<float>(2.0 - 4.0 * t);
    return static_cast<float>(4.0 * t - 4.0);
}

struct State {
    double phase = 0.0;
    float b0 = 0, b1 = 0, b2 = 0, b3 = 0, b4 = 0, b5 = 0, b6 = 0;
    FastRNG rng;

    void Reset() noexcept {
        phase = 0.0;
        b0 = b1 = b2 = b3 = b4 = b5 = b6 = 0.0f;
    }
};

namespace detail {

template <class Gen>
void FillPeriodic(State& s, double phase_inc, float* out, int32_t n, Gen&& gen) {
    double phase = s.phase;
    for (int32_t i = 0; i < n; ++i) {
        out[i] = gen(phase);
        phase += phase_inc;
        if (phase > kTwoPi) phase -= kTwoPi;
    }
    s.phase = phase;
}

} // namespace detail

inline void Render(State& s, Waveform type, double phase_inc, float* out, int32_t n) {
    switch (type) {
        case Waveform::Sine:
            detail::FillPeriodic(s, phase_inc, out, n, [](double ph) { return static_cast<float>(std::sin(ph)); });
            break;
        case Waveform::Square:
            detail::FillPeriodic(s, phase_inc, out, n, [](double ph) { return ph < std::numbers::pi ? 1.0f : -1.0f; });
            break;
        case Waveform::Triangle:
            detail::FillPeriodic(s, phase_inc, out, n, [](double ph) { return TriangleFromPhase(ph); });
            break;
        case Waveform::Saw:
            detail::FillPeriodic(s, phase_inc, out, n, [](double ph) { return static_cast<float>(1.0 - (ph / std::numbers::pi)); });
            break;
        case Waveform::WhiteNoise:
            for (int32_t i = 0; i < n; ++i) out[i] = s.rng.nextFloat();
            break;
        case Waveform::PinkNoise:
            for (int32_t i = 0; i < n; ++i) {
                const float white = s.rng.nextFloat();
                s.b0 = 0.99886f * s.b0 + white * 0.0555179f;
                s.b1 = 0.99332f * s.b1 + white * 0.0750759f;
                s.b2 = 0.96900f * s.b2 + white * 0.1538520f;
                s.b3 = 0.86650f * s.b3 + white * 0.3104856f;
                s.b4 = 0.55000f * s.b4 + white * 0.5329522f;
                s.b5 = -0.7616f * s.b5 - white * 0.0168980f;
                const float sample = s.b0 + s.b1 + s.b2 + s.b3 + s.b4 + s.b5 + s.b6 + white * 0.5362f;
                s.b6 = white * 0.115926f;
                out[i] = sample * 0.11f;
            }
            break;
        default:
            for (int32_t i = 0; i < n; ++i) out[i] = 0.0f;
            break;
    }
}

} // namespace generator_core

FILTER_ITEM_SELECT::ITEM gen_type_list[] = {
    { L"Sine", 0 },
    { L"Square", 1 },
    { L"Triangle", 2 },
    { L"Saw", 3 },
    { L"White Noise", 4 },
    { L"Pink Noise", 5 },
    { nullptr }
};
constexpr int32_t kWaveformCount = static_cast<int32_t>(std::size(gen_type_list)) - 1;

FILTER_ITEM_SELECT gen_type(L"Waveform", 0, gen_type_list);
FILTER_ITEM_TRACK gen_freq(L"Frequency", 440.0, 20.0, 20000.0, 1.0, nullptr, 1.0);

struct GenData {
    char uuid[object_rename::kUuidSize] = { 0 };
    int32_t last_type = -1;
};

FILTER_ITEM_DATA<GenData> gen_data(L"GEN_DATA");

std::vector<void*> filter_items_generator = FilterItemHelper::ItemList()
                                                .Add(
                                                    gen_type,
                                                    gen_freq,
                                                    gen_data)
                                                .Build();

struct GeneratorState {
    generator_core::State core;
    int64_t last_sample_index = -1;
};

tool::StateRegistry<GeneratorState> g_states;

std::wstring GetGenParamsString(int32_t type) {
    const wchar_t* typeName = (type >= 0 && type < kWaveformCount) ? gen_type_list[type].name : L"Unknown";
    return std::format(L" ({})", typeName);
}

bool func_proc_audio_generator(FILTER_PROC_AUDIO* audio) {
    const int32_t total_samples = audio->object->sample_num;
    if (total_samples <= 0) return true;
    const int32_t channels = tool::ChannelCount(audio);

    const int32_t type = gen_type.value;
    const float freq = static_cast<float>(gen_freq.value);
    std::string instance_id;
    if (gen_data.value->uuid[0] != '\0') {
        instance_id = gen_data.value->uuid;
    } else {
        instance_id = StringUtils::GenerateUUID();
        strcpy_s(gen_data.value->uuid, sizeof(gen_data.value->uuid), instance_id.c_str());
        gen_data.value->last_type = -1;
    }
    if (!instance_id.empty()) {
        const int64_t effect_id = audio->object->effect_id;
        bool is_copy = false;
        PluginManager::GetInstance().RegisterOrUpdateInstance(instance_id, effect_id, is_copy);
        if (is_copy) {
            strcpy_s(gen_data.value->uuid, sizeof(gen_data.value->uuid), instance_id.c_str());
            gen_data.value->last_type = -1;
        }
    } else {
        return true;
    }
    if (gen_data.value->last_type != type) {
        const int32_t old_type = (gen_data.value->last_type == -1) ? type : gen_data.value->last_type;
        g_main_thread_tasks.push_back([instance_id, type, old_type] {
            if (g_edit_handle) {
                object_rename::Param rp;
                rp.id = instance_id;
                rp.defaultName = TOOL_NAME;
                rp.newName = rp.defaultName + GetGenParamsString(type);
                rp.oldNameCandidate = rp.defaultName + GetGenParamsString(old_type);
                rp.toolName = gen_tool_name(TOOL_NAME);
                rp.dataItemName = gen_data.name;
                if (g_edit_handle->get_edit_state() == g_edit_handle->EDIT_STATE_EDIT)
                    g_edit_handle->call_edit_section_param(&rp, object_rename::Callback);
            }
        });

        gen_data.value->last_type = type;
    }

    GeneratorState& state = g_states.Acquire(audio, [](GeneratorState& s) { s.core.Reset(); }, 100);

    const double Fs = tool::SampleRate(audio);
    const double phase_inc = (2.0 * std::numbers::pi * freq) / Fs;

    float* const gen = tool::ScratchBuffer<0>(static_cast<size_t>(total_samples));
    generator_core::Render(state.core, static_cast<generator_core::Waveform>(type), phase_inc, gen, total_samples);

    if (channels >= 1) audio->set_sample_data(gen, 0);
    if (channels >= 2) audio->set_sample_data(gen, 1);

    return true;
}

} // namespace

void CleanupGeneratorResources() {
    g_states.Clear();
}

FILTER_PLUGIN_TABLE filter_plugin_table_generator = tool::MakeAudioFilterTable<TYPE_AUDIO_MEDIA>(TOOL_NAME, filter_items_generator, func_proc_audio_generator);
