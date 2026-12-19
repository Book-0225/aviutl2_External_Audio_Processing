#include "Avx2Utils.h"
#include "Eap2Common.h"
#include "FftUtils.h"
#include "FilterItemHelper.h"
#include "ToolCommon.h"

#include <algorithm>
#include <cmath>
#include <complex>
#include <map>
#include <memory>
#include <mutex>
#include <numbers>
#include <variant>
#include <vector>

namespace {

constexpr auto TOOL_NAME = L"Pitch Shift";

FILTER_ITEM_SELECT::ITEM ps_algo_list[] = {
    { L"グラニュラー", 0 },
    { L"位相ボコーダ", 1 },
    { nullptr }
};
FILTER_ITEM_SELECT ps_algo(L"アルゴリズム", 0, ps_algo_list);
FILTER_ITEM_TRACK ps_pitch(L"Pitch", 0.0, -24.0, 24.0, 0.01, nullptr, 1.0);
FILTER_ITEM_TRACK ps_speed(L"再生速度補正", 100.0, -2000.0, 2000.0, 0.01, L"無効", 1.0);
FILTER_ITEM_TRACK ps_mix(L"Mix", 100.0, 0.0, 100.0, 0.1, nullptr, 1.0);

std::vector<void*> filter_items_pitch_shift = FilterItemHelper::ItemList()
                                                  .Add(
                                                      ps_algo,
                                                      ps_pitch,
                                                      ps_speed,
                                                      ps_mix)
                                                  .Build();

constexpr int32_t BLOCK_SIZE = tool::kBlockSize;

struct GranularState {
    static constexpr int32_t WINDOW_SIZE = 4096;
    static constexpr int32_t MAX_BUF_SIZE = 96000;

    std::vector<float> bufferL = std::vector<float>(MAX_BUF_SIZE, 0.0f);
    std::vector<float> bufferR = std::vector<float>(MAX_BUF_SIZE, 0.0f);
    int32_t write_pos = 0;
    double read_pos_a = 0.0;

    void clear() {
        std::ranges::fill(bufferL, 0.0f);
        std::ranges::fill(bufferR, 0.0f);
        write_pos = 0;
        read_pos_a = 0.0;
    }

    void process(float* dryL, float* dryR, int32_t total_samples, float pitch_rate, float mix) {
        const double dt = (1.0 - static_cast<double>(pitch_rate)) / WINDOW_SIZE;
        const double win_size = static_cast<double>(WINDOW_SIZE);
        const int32_t buf_sz = MAX_BUF_SIZE;
        float* bL = bufferL.data();
        float* bR = bufferR.data();
        double r_pos_a = read_pos_a;
        int32_t w_pos = write_pos;

        alignas(32) float wet_L[BLOCK_SIZE];
        alignas(32) float wet_R[BLOCK_SIZE];

        auto circ = [&](const float* buf, double idx) {
            while (idx < 0.0) idx += buf_sz;
            while (idx >= buf_sz) idx -= buf_sz;
            const int32_t ii = static_cast<int32_t>(idx);
            const float frac = static_cast<float>(idx - ii);
            const int32_t ii1 = (ii + 1 < buf_sz) ? ii + 1 : 0;
            return buf[ii] * (1.0f - frac) + buf[ii1] * frac;
        };

        for (int32_t i = 0; i < total_samples; i += BLOCK_SIZE) {
            const int32_t n = std::min(BLOCK_SIZE, total_samples - i);
            for (int32_t k = 0; k < n; ++k) {
                bL[w_pos] = dryL[i + k];
                bR[w_pos] = dryR[i + k];
                r_pos_a += dt;
                if (r_pos_a >= 1.0) r_pos_a -= 1.0;
                if (r_pos_a < 0.0) r_pos_a += 1.0;
                double r_pos_b = r_pos_a + 0.5;
                if (r_pos_b >= 1.0) r_pos_b -= 1.0;
                const float ga = static_cast<float>(std::sqrt(0.5 - 0.5 * std::cos(std::numbers::pi * 2 * r_pos_a)));
                const float gb = static_cast<float>(std::sqrt(0.5 - 0.5 * std::cos(std::numbers::pi * 2 * r_pos_b)));
                const double rda = w_pos - r_pos_a * win_size;
                const double rdb = w_pos - r_pos_b * win_size;
                wet_L[k] = circ(bL, rda) * ga + circ(bL, rdb) * gb;
                wet_R[k] = circ(bR, rda) * ga + circ(bR, rdb) * gb;
                if (++w_pos >= buf_sz) w_pos = 0;
            }
            Avx2Utils::MixAudioAVX2(dryL + i, wet_L, n, 1.0f - mix, mix, 1.0f);
            Avx2Utils::MixAudioAVX2(dryR + i, wet_R, n, 1.0f - mix, mix, 1.0f);
        }
        write_pos = w_pos;
        read_pos_a = r_pos_a;
    }
};

float wrap_phase(float p) {
    constexpr float kPi = static_cast<float>(std::numbers::pi);
    if (p > kPi || p < -kPi) p = static_cast<float>(std::remainder(static_cast<double>(p), 2.0 * std::numbers::pi));
    return p;
}

struct PhaseVocoderState {
    static constexpr int32_t FFT_SIZE = 2048;
    static constexpr int32_t OVERLAP = 4;
    static constexpr int32_t HOP_SIZE = FFT_SIZE / OVERLAP;
    static constexpr int32_t NUM_BINS = FFT_SIZE / 2 + 1;
    static constexpr int32_t IN_SIZE = FFT_SIZE * 4;
    static constexpr int32_t OUT_SIZE = FFT_SIZE * 4;
    static_assert(FftUtils::IsPow2(IN_SIZE) && FftUtils::IsPow2(OUT_SIZE));
    static constexpr int32_t IN_MASK = IN_SIZE - 1;
    static constexpr int32_t OUT_MASK = OUT_SIZE - 1;

    std::vector<float> in_L = std::vector<float>(IN_SIZE, 0.0f);
    std::vector<float> in_R = std::vector<float>(IN_SIZE, 0.0f);
    int32_t in_write = 0;
    int32_t hop_counter = 0;
    std::vector<float> ana_phase_L = std::vector<float>(NUM_BINS, 0.0f);
    std::vector<float> ana_phase_R = std::vector<float>(NUM_BINS, 0.0f);
    std::vector<float> syn_phase_L = std::vector<float>(NUM_BINS, 0.0f);
    std::vector<float> syn_phase_R = std::vector<float>(NUM_BINS, 0.0f);
    std::vector<float> out_L = std::vector<float>(OUT_SIZE, 0.0f);
    std::vector<float> out_R = std::vector<float>(OUT_SIZE, 0.0f);
    int32_t out_read = 0;
    int32_t out_write_pos = 0;
    int32_t out_available = 0;
    std::vector<float> hann = MakeHann();
    std::vector<std::complex<float>> fft_buf = std::vector<std::complex<float>>(FFT_SIZE);
    std::vector<float> mag = std::vector<float>(NUM_BINS);
    std::vector<float> ifreq = std::vector<float>(NUM_BINS);
    std::vector<float> out_mag = std::vector<float>(NUM_BINS);
    std::vector<float> out_ifreq = std::vector<float>(NUM_BINS);
    std::vector<int32_t> peak_owner = std::vector<int32_t>(NUM_BINS, 0);
    std::vector<float> pass1_syn_phase = std::vector<float>(NUM_BINS, 0.0f);
    std::vector<std::complex<float>> spec_L = std::vector<std::complex<float>>(NUM_BINS);
    std::vector<std::complex<float>> spec_R = std::vector<std::complex<float>>(NUM_BINS);
    std::vector<std::complex<float>> y_L = std::vector<std::complex<float>>(NUM_BINS);
    std::vector<std::complex<float>> y_R = std::vector<std::complex<float>>(NUM_BINS);
    std::vector<int32_t> peaks_buf = [] {
        std::vector<int32_t> v;
        v.reserve(NUM_BINS / 4);
        return v;
    }();

    static std::vector<float> MakeHann() {
        std::vector<float> h(FFT_SIZE);
        for (int32_t i = 0; i < FFT_SIZE; ++i) h[i] = 0.5f - 0.5f * static_cast<float>(std::cos(std::numbers::pi * 2 * i / FFT_SIZE));
        return h;
    }

    void clear() {
        std::ranges::fill(in_L, 0.0f);
        std::ranges::fill(in_R, 0.0f);
        std::ranges::fill(out_L, 0.0f);
        std::ranges::fill(out_R, 0.0f);
        std::ranges::fill(ana_phase_L, 0.0f);
        std::ranges::fill(ana_phase_R, 0.0f);
        std::ranges::fill(syn_phase_L, 0.0f);
        std::ranges::fill(syn_phase_R, 0.0f);
        hop_counter = 0;
        out_read = 0;
        out_write_pos = 0;
        out_available = 0;
    }

    void synthesize_spectrum(const std::complex<float>* spec, std::vector<float>& ana_phase, std::vector<float>& syn_phase, float pitch_rate, std::complex<float>* y) {
        const float freq_per_bin = static_cast<float>(std::numbers::pi * 2 * HOP_SIZE / FFT_SIZE);

        for (int32_t k = 0; k < NUM_BINS; ++k) {
            const float phase = std::arg(spec[k]);
            mag[k] = std::sqrt(spec[k].real() * spec[k].real() + spec[k].imag() * spec[k].imag());
            const float delta = wrap_phase(phase - ana_phase[k] - static_cast<float>(k) * freq_per_bin);
            ana_phase[k] = phase;
            ifreq[k] = static_cast<float>(k) + delta / freq_per_bin;
        }
        {
            peaks_buf.clear();
            if (mag[0] >= mag[1]) peaks_buf.push_back(0);
            for (int32_t k = 1; k < NUM_BINS - 1; ++k)
                if (mag[k] >= mag[k - 1] && mag[k] >= mag[k + 1]) peaks_buf.push_back(k);
            if (mag[NUM_BINS - 1] >= mag[NUM_BINS - 2]) peaks_buf.push_back(NUM_BINS - 1);
            if (peaks_buf.empty()) peaks_buf.push_back(0);
            int32_t pi = 0;
            for (int32_t k = 0; k < NUM_BINS; ++k) {
                while (pi + 1 < static_cast<int32_t>(peaks_buf.size()) && std::abs(k - peaks_buf[pi + 1]) < std::abs(k - peaks_buf[pi])) ++pi;
                peak_owner[k] = peaks_buf[pi];
            }
        }
        std::ranges::fill(out_mag, 0.0f);
        std::ranges::fill(out_ifreq, 0.0f);
        for (int32_t out_k = 0; out_k < NUM_BINS; ++out_k) {
            const float in_k_f = static_cast<float>(out_k) / pitch_rate;
            const int32_t in_k0 = static_cast<int32_t>(in_k_f);
            if (in_k0 < 0 || in_k0 >= NUM_BINS) continue;
            const float frac = in_k_f - static_cast<float>(in_k0);
            const int32_t in_k1 = (in_k0 + 1 < NUM_BINS) ? in_k0 + 1 : in_k0;
            out_mag[out_k] = mag[in_k0] * (1.0f - frac) + mag[in_k1] * frac;
            const int32_t in_peak = peak_owner[in_k0];
            out_ifreq[out_k] = ifreq[in_peak] * pitch_rate;
        }
        for (int32_t k = 0; k < NUM_BINS; ++k) {
            syn_phase[k] = wrap_phase(syn_phase[k] + out_ifreq[k] * freq_per_bin);
            pass1_syn_phase[k] = syn_phase[k];
        }
        for (int32_t out_k = 0; out_k < NUM_BINS; ++out_k) {
            const float in_k_f = static_cast<float>(out_k) / pitch_rate;
            const int32_t in_k0 = std::max(0, std::min(NUM_BINS - 1, static_cast<int32_t>(in_k_f)));
            const int32_t in_peak = peak_owner[in_k0];
            const int32_t out_peak = std::max(0, std::min(NUM_BINS - 1, static_cast<int32_t>(std::lround(static_cast<float>(in_peak) * pitch_rate))));
            if (out_k == out_peak) continue;
            const float rel_phase = ana_phase[in_k0] - ana_phase[in_peak];
            syn_phase[out_k] = wrap_phase(pass1_syn_phase[out_peak] + rel_phase);
        }
        for (int32_t k = 0; k < NUM_BINS; ++k) y[k] = { out_mag[k] * std::cos(syn_phase[k]), out_mag[k] * std::sin(syn_phase[k]) };
    }

    void process_frame(float pitch_rate) {
        const float ola_gain = 2.0f / 3.0f;
        const int32_t frame_start = (in_write - FFT_SIZE + IN_SIZE) & IN_MASK;
        for (int32_t j = 0; j < FFT_SIZE; ++j) {
            const int32_t idx = (frame_start + j) & IN_MASK;
            fft_buf[j] = { in_L[idx] * hann[j], in_R[idx] * hann[j] };
        }
        FftUtils::FftInplace(fft_buf.data(), FFT_SIZE, false);

        for (int32_t k = 0; k < NUM_BINS; ++k) {
            const std::complex<float> zk = fft_buf[k];
            const std::complex<float> zn = fft_buf[(FFT_SIZE - k) & (FFT_SIZE - 1)];
            spec_L[k] = { 0.5f * (zk.real() + zn.real()), 0.5f * (zk.imag() - zn.imag()) };
            spec_R[k] = { 0.5f * (zk.imag() + zn.imag()), 0.5f * (zn.real() - zk.real()) };
        }

        synthesize_spectrum(spec_L.data(), ana_phase_L, syn_phase_L, pitch_rate, y_L.data());
        synthesize_spectrum(spec_R.data(), ana_phase_R, syn_phase_R, pitch_rate, y_R.data());

        constexpr int32_t NYQ = NUM_BINS - 1;
        fft_buf[0] = { y_L[0].real(), y_R[0].real() };
        fft_buf[NYQ] = { y_L[NYQ].real(), y_R[NYQ].real() };
        for (int32_t k = 1; k < NYQ; ++k) {
            const std::complex<float> yl = y_L[k];
            const std::complex<float> yr = y_R[k];
            fft_buf[k] = { yl.real() - yr.imag(), yl.imag() + yr.real() };
            fft_buf[FFT_SIZE - k] = { yl.real() + yr.imag(), yr.real() - yl.imag() };
        }
        FftUtils::FftInplace(fft_buf.data(), FFT_SIZE, true);

        for (int32_t j = 0; j < FFT_SIZE; ++j) {
            const int32_t p = (out_write_pos + j) & OUT_MASK;
            out_L[p] += fft_buf[j].real() * hann[j] * ola_gain;
            out_R[p] += fft_buf[j].imag() * hann[j] * ola_gain;
        }
        out_write_pos = (out_write_pos + HOP_SIZE) & OUT_MASK;
        out_available += HOP_SIZE;
    }

    void process(float* dryL, float* dryR, int32_t total_samples, float pitch_rate, float mix) {
        for (int32_t i = 0; i < total_samples; ++i) {
            in_L[in_write] = dryL[i];
            in_R[in_write] = dryR[i];
            in_write = (in_write + 1) & IN_MASK;
            if (++hop_counter >= HOP_SIZE) {
                hop_counter = 0;
                process_frame(pitch_rate);
            }
            float wet_l, wet_r;
            if (out_available > 0) {
                wet_l = out_L[out_read];
                wet_r = out_R[out_read];
                out_L[out_read] = 0.0f;
                out_R[out_read] = 0.0f;
                out_read = (out_read + 1) & OUT_MASK;
                --out_available;
            } else {
                wet_l = wet_r = 0.0f;
            }
            dryL[i] = dryL[i] * (1.0f - mix) + wet_l * mix;
            dryR[i] = dryR[i] * (1.0f - mix) + wet_r * mix;
        }
    }
};

struct PitchShiftHandle {
    std::variant<std::monostate, GranularState, PhaseVocoderState> state;
    int32_t algo_id = -1;
    int64_t last_sample_index = -1;
};

tool::StateRegistry<PitchShiftHandle> g_handles;

bool func_proc_audio_pitch_shift(FILTER_PROC_AUDIO* audio) {
    const int32_t total_samples = audio->object->sample_num;
    if (total_samples <= 0) return true;
    const int32_t algo = ps_algo.value;
    const float pitch = static_cast<float>(ps_pitch.value);
    const float speed = static_cast<float>(std::abs(ps_speed.value) / 100.0);
    const float mix = static_cast<float>(ps_mix.value / 100.0);

    float pitch_total = pitch;
    if (speed > 0.0f && speed != 1.0f) pitch_total -= 12.0f * std::log2(speed);
    if (mix <= 1e-6f || std::abs(pitch_total) < 1e-6f) return true;
    const float pitch_rate = std::pow(2.0f, pitch_total / 12.0f);

    PitchShiftHandle& handle = g_handles.Acquire(audio, [](PitchShiftHandle& h) {
        std::visit([](auto& s) {
            if constexpr (!std::is_same_v<std::decay_t<decltype(s)>, std::monostate>) s.clear();
        },
                   h.state);
    });
    if (handle.algo_id != algo) {
        if (algo == 0) handle.state.emplace<GranularState>();
        else handle.state.emplace<PhaseVocoderState>();
        handle.algo_id = algo;
    }

    tool::StereoIO io(audio);
    std::visit([&](auto& s) {
        if constexpr (!std::is_same_v<std::decay_t<decltype(s)>, std::monostate>)
            s.process(io.L(), io.R(), total_samples, pitch_rate, mix);
    },
               handle.state);

    io.Commit();
    return true;
}

} // namespace

void CleanupPitchShiftResources() {
    g_handles.Clear();
}

FILTER_PLUGIN_TABLE filter_plugin_table_pitch_shift = tool::MakeAudioFilterTable(TOOL_NAME, filter_items_pitch_shift, func_proc_audio_pitch_shift);
