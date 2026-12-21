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
constexpr float FLOOR_GAIN = 0.02f;
constexpr float KNEE_DB = 8.0f;

using Cpx = std::complex<float>;

template <int32_t N>
const std::array<float, N>& Window() {
    static const auto w = [] {
        std::array<float, N> a{};
        for (int32_t i = 0; i < N; ++i)
            a[i] = static_cast<float>(0.5 - 0.5 * std::cos(2.0 * std::numbers::pi * i / N));
        return a;
    }();
    return w;
}

float GateTargetFromLevelDb(float level_db, float threshold_db) {
    const float lower_db = threshold_db - KNEE_DB;
    if (level_db >= threshold_db) return 1.0f;
    if (level_db <= lower_db) return FLOOR_GAIN;
    const float t = (level_db - lower_db) / KNEE_DB;
    const float floor_db = 20.0f * std::log10(FLOOR_GAIN);
    const float gain_db = floor_db * (1.0f - t);
    return std::pow(10.0f, gain_db / 20.0f);
}

struct SpectralGateState {
    std::vector<float> histL, histR;
    std::vector<float> gain;
    std::vector<float> extL, extR;
    std::vector<float> accL, accR;
    std::vector<float> norm;
    int64_t last_sample_index = -1;
    std::vector<Cpx> bufL, bufR;
    int64_t samples_processed = 0;
    bool primed = false;
    bool initialized = false;

    void Init() {
        histL.assign(FFT_SIZE, 0.0f);
        histR.assign(FFT_SIZE, 0.0f);
        gain.assign(BINS, 1.0f);
        bufL.assign(FFT_SIZE, Cpx{});
        bufR.assign(FFT_SIZE, Cpx{});
        samples_processed = 0;
        primed = false;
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
    const float mix = std::clamp(static_cast<float>(spec_gate_mix.value) / 100.0f, 0.0f, 1.0f);
    const double sr = std::max(tool::SampleRate(audio), 1.0);

    SpectralGateState& st = g_states.Acquire(audio, [](SpectralGateState& s) { s = SpectralGateState{}; });
    if (!st.initialized) {
        FftUtils::Prepare(FFT_SIZE);
        st.Init();
    }

    tool::StereoIO io(audio, tool::StereoIO::Mono::Leave);
    const bool stereo = io.channels() >= 2;
    const int32_t len = total_samples;

    const auto& win = Window<FFT_SIZE>();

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

    const float dt_sec = static_cast<float>(static_cast<double>(HOP) / sr);
    const float attack_coeff = std::exp(-dt_sec / (std::max(attack_ms, 0.1f) * 0.001f));
    const float release_coeff = std::exp(-dt_sec / (std::max(release_ms, 0.1f) * 0.001f));

    std::array<float, BINS> raw_target{};
    std::array<float, BINS> smooth_target{};
    const int32_t remainder = static_cast<int32_t>(st.samples_processed % HOP);
    const int32_t first_s = (remainder == 0) ? HOP : HOP - remainder;

    for (int32_t s = first_s; s < FFT_SIZE + len; s += HOP) {
        for (int32_t i = 0; i < FFT_SIZE; ++i) st.bufL[i] = Cpx(st.extL[s + i] * win[i], 0.0f);
        FftUtils::FftInplace(st.bufL, false);
        if (stereo) {
            for (int32_t i = 0; i < FFT_SIZE; ++i) st.bufR[i] = Cpx(st.extR[s + i] * win[i], 0.0f);
            FftUtils::FftInplace(st.bufR, false);
        }
        if (s <= len) {
            for (int32_t k = 0; k < BINS; ++k) {
                float mag = std::abs(st.bufL[k]);
                if (stereo) mag = std::max(mag, std::abs(st.bufR[k]));
                const float det_ref = (k == 0 || k == FFT_SIZE / 2) ? 2.0f / static_cast<float>(FFT_SIZE) : 4.0f / static_cast<float>(FFT_SIZE);
                const float amplitude = mag * det_ref;
                const float level_db = 20.0f * std::log10(std::max(amplitude, 1.0e-8f));
                raw_target[k] = GateTargetFromLevelDb(level_db, threshold_db);
            }

            for (int32_t k = 0; k < BINS; ++k) {
                const int32_t km1 = std::max(k - 1, 0);
                const int32_t kp1 = std::min(k + 1, BINS - 1);
                smooth_target[k] = (raw_target[km1] + 2.0f * raw_target[k] + raw_target[kp1]) * 0.25f;
            }

            if (!st.primed) {
                std::copy(smooth_target.begin(), smooth_target.end(), st.gain.begin());
                st.primed = true;
            } else {
                for (int32_t k = 0; k < BINS; ++k) {
                    const float target = smooth_target[k];
                    const float coeff = (target > st.gain[k]) ? attack_coeff : release_coeff;
                    st.gain[k] = target + (st.gain[k] - target) * coeff;
                }
            }
        }

        for (int32_t k = 0; k < BINS; ++k) {
            const float g = st.gain[k];
            const bool mirror = k > 0 && k < FFT_SIZE / 2;
            st.bufL[k] *= g;
            if (mirror) st.bufL[FFT_SIZE - k] *= g;
            if (stereo) {
                st.bufR[k] *= g;
                if (mirror) st.bufR[FFT_SIZE - k] *= g;
            }
        }

        FftUtils::FftInplace(st.bufL, true);
        if (stereo) FftUtils::FftInplace(st.bufR, true);

        for (int32_t i = 0; i < FFT_SIZE; ++i) {
            const int32_t o = s + i - FFT_SIZE;
            if (o < 0 || o >= len) continue;
            const float w = win[i];
            st.accL[o] += st.bufL[i].real() * w;
            if (stereo) st.accR[o] += st.bufR[i].real() * w;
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
    st.samples_processed += len;

    io.Commit();
    return true;
}

} // namespace

void CleanupSpectralGateResources() {
    g_states.Clear();
}

FILTER_PLUGIN_TABLE filter_plugin_table_spectral_gate = tool::MakeAudioFilterTable(TOOL_NAME, filter_items_spectral_gate, func_proc_audio_spectral_gate);
