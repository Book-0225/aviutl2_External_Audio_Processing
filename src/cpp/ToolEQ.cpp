#include "Avx2Utils.h"
#include "Eap2Common.h"
#include "FilterItemHelper.h"
#include "ToolCommon.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <map>
#include <mutex>
#include <numbers>
#include <vector>

namespace {

constexpr auto TOOL_NAME = L"EQ";

FILTER_ITEM_GROUP cut_group(L"Cut Filters", false);
FILTER_ITEM_TRACK eq_hpf(L"Low Cut", 0.0, 0.0, 2000.0, 1.0, nullptr, 1.0);
FILTER_ITEM_TRACK eq_lpf(L"High Cut", 20000.0, 500.0, 20000.0, 1.0, nullptr, 1.0);
FILTER_ITEM_GROUP eq_group(L"EQ Bands", true);
FILTER_ITEM_TRACK eq_low(L"Low Gain", 0.0, -20.0, 20.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK eq_ml(L"M-Low Gain", 0.0, -20.0, 20.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK eq_mid(L"Mid Gain", 0.0, -20.0, 20.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK eq_mh(L"M-High Gain", 0.0, -20.0, 20.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK eq_high(L"High Gain", 0.0, -20.0, 20.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK eq_low_freq(L"Low Freq", 100.0, 20.0, 1000.0, 1.0, nullptr, 1.0);
FILTER_ITEM_TRACK eq_ml_freq(L"M-Low Freq", 350.0, 100.0, 5000.0, 1.0, nullptr, 1.0);
FILTER_ITEM_TRACK eq_mid_freq(L"Mid Freq", 1000.0, 200.0, 10000.0, 1.0, nullptr, 1.0);
FILTER_ITEM_TRACK eq_mh_freq(L"M-High Freq", 3500.0, 1000.0, 20000.0, 1.0, nullptr, 1.0);
FILTER_ITEM_TRACK eq_high_freq(L"High Freq", 10000.0, 2000.0, 20000.0, 1.0, nullptr, 1.0);

std::vector<void*> filter_items_eq = FilterItemHelper::ItemList()
                                         .Add(
                                             cut_group,
                                             eq_hpf,
                                             eq_lpf,
                                             eq_group,
                                             eq_low,
                                             eq_ml,
                                             eq_mid,
                                             eq_mh,
                                             eq_high,
                                             eq_low_freq,
                                             eq_ml_freq,
                                             eq_mid_freq,
                                             eq_mh_freq,
                                             eq_high_freq)
                                         .Build();

struct BiquadCoeffs {
    double b0 = 1.0;
    double b1 = 0.0;
    double b2 = 0.0;
    double a1 = 0.0;
    double a2 = 0.0;

    [[nodiscard]] constexpr bool IsPassThrough() const {
        return b0 == 1.0 && b1 == 0.0 && b2 == 0.0 && a1 == 0.0 && a2 == 0.0;
    }
};

struct BiquadHistory {
    double x1 = 0.0;
    double x2 = 0.0;
    double y1 = 0.0;
    double y2 = 0.0;
};

double AngularFreq(double Fs, double f0) {
    return 2.0 * std::numbers::pi * std::min(f0, Fs * 0.49) / Fs;
}

BiquadCoeffs MakeHPF(double Fs, double f0) {
    if (f0 <= 0.0) return {};
    const double w0 = AngularFreq(Fs, f0);
    const double alpha = std::sin(w0) / (2.0 * 0.7071);
    const double cosw0 = std::cos(w0);
    const double a0 = 1.0 + alpha;
    BiquadCoeffs c;
    c.b0 = (1.0 + cosw0) / 2.0 / a0;
    c.b1 = -(1.0 + cosw0) / a0;
    c.b2 = (1.0 + cosw0) / 2.0 / a0;
    c.a1 = -2.0 * cosw0 / a0;
    c.a2 = (1.0 - alpha) / a0;
    return c;
}

BiquadCoeffs MakeLPF(double Fs, double f0) {
    if (f0 >= Fs * 0.49) return {};
    const double w0 = AngularFreq(Fs, f0);
    const double alpha = std::sin(w0) / (2.0 * 0.7071);
    const double cosw0 = std::cos(w0);
    const double a0 = 1.0 + alpha;
    BiquadCoeffs c;
    c.b0 = (1.0 - cosw0) / 2.0 / a0;
    c.b1 = (1.0 - cosw0) / a0;
    c.b2 = (1.0 - cosw0) / 2.0 / a0;
    c.a1 = -2.0 * cosw0 / a0;
    c.a2 = (1.0 - alpha) / a0;
    return c;
}

BiquadCoeffs MakeLowShelf(double Fs, double f0, double dB_gain) {
    if (std::abs(dB_gain) < 0.001) return {};
    const double A = std::pow(10.0, dB_gain / 40.0);
    const double w0 = AngularFreq(Fs, f0);
    const double alpha = std::sin(w0) / 2.0 * std::sqrt((A + 1 / A) * (1 / 0.707 - 1) + 2);
    const double cosw0 = std::cos(w0);
    const double a0 = (A + 1) + (A - 1) * cosw0 + 2 * std::sqrt(A) * alpha;
    BiquadCoeffs c;
    c.b0 = A * ((A + 1) - (A - 1) * cosw0 + 2 * std::sqrt(A) * alpha) / a0;
    c.b1 = 2 * A * ((A - 1) - (A + 1) * cosw0) / a0;
    c.b2 = A * ((A + 1) - (A - 1) * cosw0 - 2 * std::sqrt(A) * alpha) / a0;
    c.a1 = -2 * ((A - 1) + (A + 1) * cosw0) / a0;
    c.a2 = ((A + 1) + (A - 1) * cosw0 - 2 * std::sqrt(A) * alpha) / a0;
    return c;
}

BiquadCoeffs MakeHighShelf(double Fs, double f0, double dB_gain) {
    if (std::abs(dB_gain) < 0.001) return {};
    const double A = std::pow(10.0, dB_gain / 40.0);
    const double w0 = AngularFreq(Fs, f0);
    const double alpha = std::sin(w0) / 2.0 * std::sqrt((A + 1 / A) * (1 / 0.707 - 1) + 2);
    const double cosw0 = std::cos(w0);
    const double a0 = (A + 1) - (A - 1) * cosw0 + 2 * std::sqrt(A) * alpha;
    BiquadCoeffs c;
    c.b0 = A * ((A + 1) + (A - 1) * cosw0 + 2 * std::sqrt(A) * alpha) / a0;
    c.b1 = -2 * A * ((A - 1) + (A + 1) * cosw0) / a0;
    c.b2 = A * ((A + 1) + (A - 1) * cosw0 - 2 * std::sqrt(A) * alpha) / a0;
    c.a1 = 2 * ((A - 1) - (A + 1) * cosw0) / a0;
    c.a2 = ((A + 1) - (A - 1) * cosw0 - 2 * std::sqrt(A) * alpha) / a0;
    return c;
}

BiquadCoeffs MakePeaking(double Fs, double f0, double dB_gain, double Q) {
    if (std::abs(dB_gain) < 0.001) return {};
    const double A = std::pow(10.0, dB_gain / 40.0);
    const double w0 = AngularFreq(Fs, f0);
    const double alpha = std::sin(w0) / (2.0 * Q);
    const double cosw0 = std::cos(w0);
    const double a0 = 1.0 + alpha / A;
    BiquadCoeffs c;
    c.b0 = (1.0 + alpha * A) / a0;
    c.b1 = (-2.0 * cosw0) / a0;
    c.b2 = (1.0 - alpha * A) / a0;
    c.a1 = (-2.0 * cosw0) / a0;
    c.a2 = (1.0 - alpha / A) / a0;
    return c;
}

void ProcessStage(const BiquadCoeffs& c, BiquadHistory& h, float* buf, size_t n) {
    if (n == 0) return;

    if (c.IsPassThrough()) {
        const double last = buf[n - 1];
        h.x2 = (n >= 2) ? static_cast<double>(buf[n - 2]) : h.x1;
        h.y2 = (n >= 2) ? static_cast<double>(buf[n - 2]) : h.y1;
        h.x1 = last;
        h.y1 = last;
        return;
    }

    double x1 = h.x1, x2 = h.x2, y1 = h.y1, y2 = h.y2;
    for (size_t i = 0; i < n; ++i) {
        const float in = buf[i];
        double out = c.b0 * in + c.b1 * x1 + c.b2 * x2 - c.a1 * y1 - c.a2 * y2;
        if (std::abs(out) < 1.0e-15) out = 0.0;
        x2 = x1;
        x1 = in;
        y2 = y1;
        y1 = out;
        buf[i] = static_cast<float>(out);
    }
    h = { x1, x2, y1, y2 };
}

constexpr size_t FILTER_STAGES = 7;

struct EQState {
    std::array<BiquadHistory, FILTER_STAGES> historyL;
    std::array<BiquadHistory, FILTER_STAGES> historyR;
    int64_t last_sample_index = -1;
};

tool::StateRegistry<EQState> g_states;

bool func_proc_audio_eq(FILTER_PROC_AUDIO* audio) {
    if (audio->object->sample_num <= 0) return true;

    const double val_hpf = eq_hpf.value;
    const double val_lpf = eq_lpf.value;
    const double val_low = eq_low.value;
    const double val_ml = eq_ml.value;
    const double val_mid = eq_mid.value;
    const double val_mh = eq_mh.value;
    const double val_high = eq_high.value;
    const double val_low_freq = eq_low_freq.value;
    const double val_ml_freq = eq_ml_freq.value;
    const double val_mid_freq = eq_mid_freq.value;
    const double val_mh_freq = eq_mh_freq.value;
    const double val_high_freq = eq_high_freq.value;

    if (val_hpf == 0.0 && val_lpf == 20000.0 &&
        val_low == 0.0 && val_ml == 0.0 && val_mid == 0.0 &&
        val_mh == 0.0 && val_high == 0.0) {
        return true;
    }

    EQState& state = g_states.AcquireReset(audio);

    const double Fs = tool::SampleRate(audio);

    const std::array<BiquadCoeffs, FILTER_STAGES> coeffs{
        MakeHPF(Fs, val_hpf),
        MakeLPF(Fs, val_lpf),
        MakeLowShelf(Fs, val_low_freq, val_low),
        MakePeaking(Fs, val_ml_freq, val_ml, 1.0),
        MakePeaking(Fs, val_mid_freq, val_mid, 1.0),
        MakePeaking(Fs, val_mh_freq, val_mh, 1.0),
        MakeHighShelf(Fs, val_high_freq, val_high),
    };

    tool::StereoIO io(audio);
    const auto n = static_cast<size_t>(io.samples());

    for (size_t s = 0; s < FILTER_STAGES; ++s) {
        ProcessStage(coeffs[s], state.historyL[s], io.L(), n);
        ProcessStage(coeffs[s], state.historyR[s], io.R(), n);
    }

    io.Commit();
    return true;
}

} // namespace

void CleanupEQResources() {
    g_states.Clear();
}

FILTER_PLUGIN_TABLE filter_plugin_table_eq = tool::MakeAudioFilterTable(TOOL_NAME, filter_items_eq, func_proc_audio_eq);
