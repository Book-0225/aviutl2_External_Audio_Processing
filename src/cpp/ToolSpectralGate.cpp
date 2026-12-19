#include "Eap2Common.h"
#include "FftUtils.h"
#include "FilterItemHelper.h"
#include "ToolCommon.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <complex>
#include <cstring>
#include <numbers>
#include <vector>

namespace {

constexpr auto TOOL_NAME = L"Spectral Gate";

FILTER_ITEM_TRACK spec_gate_threshold(L"Threshold (dB)", -40.0, -80.0, 0.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK spec_gate_attack(L"Attack (ms)", 10.0, 1.0, 500.0, 1.0, nullptr, 1.0);
FILTER_ITEM_TRACK spec_gate_release(L"Release (ms)", 100.0, 1.0, 2000.0, 1.0, nullptr, 1.0);
FILTER_ITEM_TRACK spec_gate_mix(L"Mix", 100.0, 0.0, 100.0, 0.1, nullptr, 1.0);

std::vector<void*> filter_items_spectral_gate = FilterItemHelper::ItemList()
                                                    .Add(
                                                        spec_gate_threshold,
                                                        spec_gate_attack,
                                                        spec_gate_release,
                                                        spec_gate_mix)
                                                    .Build();

constexpr int32_t FFT_SIZE = 2048;
constexpr int32_t HOP = FFT_SIZE / 4;
constexpr int32_t BINS = FFT_SIZE / 2 + 1;
constexpr float FLOOR_GAIN = 0.01f;

using Cpx = std::complex<float>;

const std::array<float, FFT_SIZE>& Window() {
    static const auto w = [] {
        std::array<float, FFT_SIZE> a{};
        for (int32_t i = 0; i < FFT_SIZE; ++i)
            a[i] = static_cast<float>(0.5 - 0.5 * std::cos(2.0 * std::numbers::pi * i / FFT_SIZE));
        return a;
    }();
    return w;
}

struct SpectralGateState {
    std::vector<float> histL, histR;
    std::vector<float> gain;
    std::vector<float> extL, extR;
    std::vector<float> accL, accR;
    std::vector<float> norm;
    int64_t last_sample_index = -1;
    bool initialized = false;

    void Init() {
        histL.assign(FFT_SIZE, 0.0f);
        histR.assign(FFT_SIZE, 0.0f);
        gain.assign(BINS, 1.0f);
        initialized = true;
    }
};

tool::StateRegistry<SpectralGateState> g_states;

bool func_proc_audio_spectral_gate(FILTER_PROC_AUDIO* audio) {
    const int32_t total_samples = audio->object->sample_num;
    if (total_samples <= 0) return true;

    const float threshold_db = static_cast<float>(spec_gate_threshold.value);
    const float attack_ms = static_cast<float>(spec_gate_attack.value);
    const float release_ms = static_cast<float>(spec_gate_release.value);
    const float mix = static_cast<float>(spec_gate_mix.value) / 100.0f;
    const double sr = tool::SampleRate(audio);

    SpectralGateState& st = g_states.Acquire(audio, [](SpectralGateState& s) { s = SpectralGateState{}; });
    if (!st.initialized) {
        FftUtils::Prepare(FFT_SIZE);
        st.Init();
    }

    const int64_t idx = static_cast<int64_t>(audio->object->sample_index);
    if (st.last_sample_index >= 0 && idx != st.last_sample_index) st.Init();
    st.last_sample_index = idx + total_samples;

    tool::StereoIO io(audio, tool::StereoIO::Mono::Leave);
    const int32_t channels = io.channels();
    const bool stereo = channels >= 2;
    const int32_t len = total_samples;

    const auto& win = Window();

    const size_t ext_size = static_cast<size_t>(FFT_SIZE) * 2 + len;
    auto prep = [&](std::vector<float>& v, size_t n) { if (v.size() < n) v.resize(n); };
    prep(st.extL, ext_size);
    prep(st.extR, ext_size);
    prep(st.accL, len);
    prep(st.accR, len);
    prep(st.norm, len);

    auto fill_ext = [&](std::vector<float>& ext, const std::vector<float>& hist, const float* in) {
        std::memcpy(ext.data(), hist.data(), sizeof(float) * FFT_SIZE);
        std::memcpy(ext.data() + FFT_SIZE, in, sizeof(float) * len);
        std::memset(ext.data() + FFT_SIZE + len, 0, sizeof(float) * FFT_SIZE);
    };
    fill_ext(st.extL, st.histL, io.L());
    if (stereo) fill_ext(st.extR, st.histR, io.R());

    std::fill_n(st.accL.data(), len, 0.0f);
    std::fill_n(st.accR.data(), len, 0.0f);
    std::fill_n(st.norm.data(), len, 0.0f);

    int32_t num_frames = 0;
    for (int32_t s = HOP; s < FFT_SIZE + len; s += HOP) ++num_frames;

    const float dt_sec = (static_cast<float>(len) / static_cast<float>(std::max(num_frames, 1))) / static_cast<float>(sr);
    const float attack_coeff = std::exp(-dt_sec / (std::max(attack_ms, 0.1f) * 0.001f));
    const float release_coeff = std::exp(-dt_sec / (std::max(release_ms, 0.1f) * 0.001f));

    const float inv_ref = 4.0f / static_cast<float>(FFT_SIZE);
    const float thr_lin = std::pow(10.0f, threshold_db / 20.0f);

    std::array<Cpx, FFT_SIZE> bufL, bufR;
    float sg[BINS];

    for (int32_t s = HOP; s < FFT_SIZE + len; s += HOP) {
        for (int32_t i = 0; i < FFT_SIZE; ++i) bufL[i] = Cpx(st.extL[s + i] * win[i], 0.0f);
        FftUtils::FftInplace(bufL, false);
        if (stereo) {
            for (int32_t i = 0; i < FFT_SIZE; ++i) bufR[i] = Cpx(st.extR[s + i] * win[i], 0.0f);
            FftUtils::FftInplace(bufR, false);
        }

        for (int32_t k = 0; k < BINS; ++k) {
            float mag = std::abs(bufL[k]);
            if (stereo) mag = std::max(mag, std::abs(bufR[k]));
            const float target = (mag * inv_ref >= thr_lin) ? 1.0f : FLOOR_GAIN;
            const float c = (target > st.gain[k]) ? attack_coeff : release_coeff;
            st.gain[k] = target + (st.gain[k] - target) * c;
        }

        for (int32_t k = 0; k < BINS; ++k) {
            const float a = st.gain[k > 0 ? k - 1 : 0];
            const float b = st.gain[k];
            const float c = st.gain[k < BINS - 1 ? k + 1 : BINS - 1];
            sg[k] = 0.25f * a + 0.5f * b + 0.25f * c;
        }

        for (int32_t k = 0; k < BINS; ++k) {
            const bool mirror = k > 0 && k < FFT_SIZE / 2;
            bufL[k] *= sg[k];
            if (mirror) bufL[FFT_SIZE - k] *= sg[k];
            if (stereo) {
                bufR[k] *= sg[k];
                if (mirror) bufR[FFT_SIZE - k] *= sg[k];
            }
        }

        FftUtils::FftInplace(bufL, true);
        if (stereo) FftUtils::FftInplace(bufR, true);

        for (int32_t i = 0; i < FFT_SIZE; ++i) {
            const int32_t o = s + i - FFT_SIZE;
            if (o < 0 || o >= len) continue;
            const float w = win[i];
            st.accL[o] += bufL[i].real() * w;
            if (stereo) st.accR[o] += bufR[i].real() * w;
            st.norm[o] += w * w;
        }
    }

    float* outL = io.L();
    float* outR = stereo ? io.R() : nullptr;
    for (int32_t i = 0; i < len; ++i) {
        const float inv = st.norm[i] > 1e-6f ? 1.0f / st.norm[i] : 0.0f;
        outL[i] = outL[i] * (1.0f - mix) + st.accL[i] * inv * mix;
        if (stereo) outR[i] = outR[i] * (1.0f - mix) + st.accR[i] * inv * mix;
    }

    std::memcpy(st.histL.data(), st.extL.data() + len, sizeof(float) * FFT_SIZE);
    if (stereo) std::memcpy(st.histR.data(), st.extR.data() + len, sizeof(float) * FFT_SIZE);

    io.Commit();
    return true;
}

} // namespace

void CleanupSpectralGateResources() {
    g_states.Clear();
}

FILTER_PLUGIN_TABLE filter_plugin_table_spectral_gate = tool::MakeAudioFilterTable(TOOL_NAME, filter_items_spectral_gate, func_proc_audio_spectral_gate);
