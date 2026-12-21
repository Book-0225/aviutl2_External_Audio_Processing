#include "Avx2Utils.h"
#include "ConvolutionEngine.h"
#include "Eap2Common.h"
#include "FilterItemHelper.h"
#include "Reverb.h"
#include "StringUtils.h"
#include "ToolCommon.h"
#include "WavLoader.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <filesystem>
#include <format>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <vector>

namespace {

constexpr auto TOOL_NAME = L"Convolution Reverb";

FILTER_ITEM_FILE conv_ir_file(L"IRファイル(L)", L"", L"WAV File (*.wav)\0*.wav\0");
FILTER_ITEM_FILE conv_ir_file_r(L"IRファイル(R)", L"", L"WAV File (*.wav)\0*.wav\0");
FILTER_ITEM_CHECK conv_normalize(L"正規化", true);
FILTER_ITEM_TRACK conv_ir_gain(L"IRゲイン", 0.0, -24.0, 24.0, 0.1, nullptr, 1.0);

FILTER_ITEM_SELECT::ITEM conv_ch_mode_list[] = {
    { L"モノラルIR", 0 },
    { L"ステレオIR(独立)", 1 },
    { nullptr }
};
FILTER_ITEM_SELECT conv_ch_mode(L"チャンネルモード", 1, conv_ch_mode_list);
FILTER_ITEM_SELECT::ITEM conv_ts4ch_order_list[] = {
    { L"標準 (LL,LR,RL,RR)", 0 },
    { L"入力別 (LL,RL,LR,RR)", 1 },
    { nullptr }
};
FILTER_ITEM_SELECT conv_ts4ch_order(L"チャンネル順", 0, conv_ts4ch_order_list);

FILTER_ITEM_TRACK conv_predelay(L"プリディレイ", 0.0, 0.0, 500.0, 1.0, nullptr, 1.0);
FILTER_ITEM_TRACK conv_highcut(L"ハイカット", 20.0, 1.0, 20.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK conv_lowcut(L"ローカット", 0.02, 0.02, 1.0, 0.01, nullptr, 1.0);
FILTER_ITEM_TRACK conv_mix(L"Mix", 40.0, 0.0, 100.0, 0.1, nullptr, 1.0);

std::vector<void*> filter_items_convolution_reverb = FilterItemHelper::ItemList()
                                                         .Add(
                                                             conv_ir_file,
                                                             conv_ir_file_r,
                                                             conv_normalize,
                                                             conv_ir_gain,
                                                             conv_ch_mode,
                                                             conv_ts4ch_order,
                                                             conv_predelay,
                                                             conv_highcut,
                                                             conv_lowcut,
                                                             conv_mix)
                                                         .Build();

constexpr int32_t CONV_BLOCK_SIZE = 1024;
constexpr double MAX_IR_SECONDS = 8.0;
constexpr double MAX_PREDELAY_MS = 500.0;
constexpr int32_t MIN_PREDELAY_BUFFER_SAMPLES = static_cast<int32_t>(MAX_PREDELAY_MS * 48000.0 / 1000.0) + 16;

class SimpleDelayLine {
  public:
    void init(int32_t max_samples) {
        buffer.assign(static_cast<size_t>(max_samples) + 1, 0.0f);
        size = static_cast<int32_t>(buffer.size());
        w_pos = 0;
    }

    [[nodiscard]] int32_t capacity() const { return size - 1; }

    float process(float in, int32_t delay_samples) {
        if (size <= 1) return in;
        if (delay_samples >= size) delay_samples = size - 1;
        if (delay_samples < 0) delay_samples = 0;
        buffer[w_pos] = in;
        int32_t r_pos = w_pos - delay_samples;
        if (r_pos < 0) r_pos += size;
        const float out = buffer[r_pos];
        if (++w_pos >= size) w_pos = 0;
        return out;
    }

    void clear() {
        std::ranges::fill(buffer, 0.0f);
        w_pos = 0;
    }

  private:
    std::vector<float> buffer;
    int32_t size = 0;
    int32_t w_pos = 0;
};

struct ConvEngine {
    bool true_stereo = false;
    ConvReverb::StreamingConvolver conv_l;
    ConvReverb::StreamingConvolver conv_r;
    ConvReverb::TrueStereoStreamingConvolver ts_conv;

    void Clear() {
        if (true_stereo) {
            ts_conv.Clear();
        } else {
            conv_l.Clear();
            conv_r.Clear();
        }
    }
};

struct ConvReverbState {
    std::atomic<bool> loading{ false };
    tool::JoiningThread loader;
    std::shared_ptr<ConvEngine> published;
    std::wstring loaded_path_l;
    std::wstring loaded_path_r;
    double loaded_sample_rate = 0.0;
    int32_t loaded_ts4ch_order = -1;

    std::shared_ptr<ConvEngine> engine;
    SimpleDelayLine predelay_l;
    SimpleDelayLine predelay_r;
    OnePoleLPF hicut_l;
    OnePoleLPF hicut_r;
    OnePoleLPF lowcut_l;
    OnePoleLPF lowcut_r;
    int64_t last_sample_index = -1;

    void EnsureDelayLines(double Fs) {
        const int32_t required = std::max(MIN_PREDELAY_BUFFER_SAMPLES, static_cast<int32_t>(MAX_PREDELAY_MS * Fs / 1000.0) + 16);
        if (predelay_l.capacity() >= required) return;
        predelay_l.init(required);
        predelay_r.init(required);
    }

    void ClearFilters() {
        predelay_l.clear();
        predelay_r.clear();
        hicut_l.clear();
        hicut_r.clear();
        lowcut_l.clear();
        lowcut_r.clear();
    }

    void ClearStreamState() {
        ClearFilters();
        if (engine) engine->Clear();
    }
};

std::mutex g_conv_state_mutex;
std::map<int64_t, ConvReverbState> g_conv_states;

void SanitizeSamples(std::span<float> v) {
    for (auto& s : v)
        if (!std::isfinite(s)) s = 0.0f;
}

void SafetyClamp(float* buf, int32_t n, float ceiling) {
    for (int32_t i = 0; i < n; ++i) {
        const float s = buf[i];
        if (std::isnan(s))
            buf[i] = 0.0f;
        else if (s > ceiling)
            buf[i] = ceiling;
        else if (s < -ceiling)
            buf[i] = -ceiling;
    }
}

void PrepareChannel(std::vector<float>& v, int32_t src_sample_rate, double project_sr) {
    if (src_sample_rate > 0 && project_sr > 0 && src_sample_rate != static_cast<int32_t>(project_sr))
        v = WavLoader::ResampleLinear(v, src_sample_rate, static_cast<int32_t>(project_sr));
    const auto max_len = static_cast<int64_t>(project_sr * MAX_IR_SECONDS);
    if (max_len > 0 && static_cast<int64_t>(v.size()) > max_len)
        v.resize(static_cast<size_t>(max_len));
    SanitizeSamples(v);
}

bool LoadAndPrepareWav(const std::wstring& path, double project_sr, std::vector<float>& out_l, std::vector<float>& out_r) {
    WavLoader::WavData wav = WavLoader::Load(path);
    if (!wav.valid) return false;
    out_l = std::move(wav.left);
    out_r = std::move(wav.right);
    PrepareChannel(out_l, wav.sample_rate, project_sr);
    PrepareChannel(out_r, wav.sample_rate, project_sr);
    return true;
}

void NormalizeTogether(std::initializer_list<std::vector<float>*> arrays) {
    constexpr float kMaxNormalizeGain = 100.0f;
    float peak = 0.0f;
    for (const auto* v : arrays)
        for (const float s : *v)
            if (std::isfinite(s)) peak = std::max(peak, std::fabs(s));
    if (peak <= 1e-6f) return;
    constexpr float kTargetPeak = 0.06f;
    const float g = std::min(kTargetPeak / peak, kMaxNormalizeGain);
    for (auto* v : arrays)
        for (auto& s : *v) s *= g;
}

void LoadIRAsync(const std::atomic<bool>& stop, int64_t effect_id, const std::wstring& path_l, const std::wstring& path_r, double sample_rate, bool normalize, int32_t channel_mode, int32_t ts4ch_order) {
    bool ok = false;
    auto engine = std::make_shared<ConvEngine>();

    if (!path_r.empty()) {
        std::vector<float> ir_ll, ir_lr, ir_rl, ir_rr;
        const bool ok_l = LoadAndPrepareWav(path_l, sample_rate, ir_ll, ir_lr);
        const bool ok_r = !stop.load() && LoadAndPrepareWav(path_r, sample_rate, ir_rl, ir_rr);
        ok = ok_l && ok_r;
        if (ok) {
            if (normalize) NormalizeTogether({ &ir_ll, &ir_lr, &ir_rl, &ir_rr });
            auto ts_spec = std::make_shared<ConvReverb::TrueStereoSpectrum>();
            ts_spec->Build(ir_ll, ir_lr, ir_rl, ir_rr, CONV_BLOCK_SIZE);
            engine->true_stereo = true;
            engine->ts_conv.Init(ts_spec);
        }
    } else {
        WavLoader::WavDataMulti multi = WavLoader::LoadMulti(path_l);
        if (multi.valid && multi.channels >= 4) {
            const size_t idx_ll = 0, idx_rr = 3;
            const size_t idx_lr = (ts4ch_order == 1) ? 2 : 1;
            const size_t idx_rl = (ts4ch_order == 1) ? 1 : 2;
            std::vector<float> ir_ll = std::move(multi.ch[idx_ll]);
            std::vector<float> ir_lr = std::move(multi.ch[idx_lr]);
            std::vector<float> ir_rl = std::move(multi.ch[idx_rl]);
            std::vector<float> ir_rr = std::move(multi.ch[idx_rr]);
            PrepareChannel(ir_ll, multi.sample_rate, sample_rate);
            PrepareChannel(ir_lr, multi.sample_rate, sample_rate);
            PrepareChannel(ir_rl, multi.sample_rate, sample_rate);
            PrepareChannel(ir_rr, multi.sample_rate, sample_rate);
            ok = true;
            if (normalize) NormalizeTogether({ &ir_ll, &ir_lr, &ir_rl, &ir_rr });
            auto ts_spec = std::make_shared<ConvReverb::TrueStereoSpectrum>();
            ts_spec->Build(ir_ll, ir_lr, ir_rl, ir_rr, CONV_BLOCK_SIZE);
            engine->true_stereo = true;
            engine->ts_conv.Init(ts_spec);
        } else if (multi.valid) {
            ok = true;
            std::vector<float> ir_l = std::move(multi.ch[0]);
            std::vector<float> ir_r = (multi.channels >= 2) ? std::move(multi.ch[1]) : ir_l;
            PrepareChannel(ir_l, multi.sample_rate, sample_rate);
            PrepareChannel(ir_r, multi.sample_rate, sample_rate);
            if (normalize) NormalizeTogether({ &ir_l, &ir_r });
            const bool stereo_ir = (channel_mode == 1) && (multi.channels >= 2);
            auto spec_l = std::make_shared<ConvReverb::IrSpectrum>();
            spec_l->Build(ir_l, CONV_BLOCK_SIZE);
            std::shared_ptr<ConvReverb::IrSpectrum> spec_r = spec_l;
            if (stereo_ir) {
                spec_r = std::make_shared<ConvReverb::IrSpectrum>();
                spec_r->Build(ir_r, CONV_BLOCK_SIZE);
            }
            engine->conv_l.Init(spec_l);
            engine->conv_r.Init(spec_r);
        } else {
            DbgPrint(std::format(L"{}{}", TOOL_NAME, StringUtils::Utf8ToWide(multi.error)), LOG_TYPE::LOG_WARN);
        }
    }

    const std::lock_guard lock(g_conv_state_mutex);
    const auto it = g_conv_states.find(effect_id);
    if (it == g_conv_states.end()) return;
    ConvReverbState& state = it->second;

    state.loaded_path_l = path_l;
    state.loaded_path_r = path_r;
    state.loaded_sample_rate = sample_rate;
    state.loaded_ts4ch_order = ts4ch_order;
    if (ok && !stop.load()) state.published = std::move(engine);
    state.loading = false;
}

bool func_proc_audio_convolution_reverb(FILTER_PROC_AUDIO* audio) {
    const int32_t total_samples = audio->object->sample_num;
    if (total_samples <= 0) return true;
    const double Fs = tool::SampleRate(audio);
    const std::wstring ir_path_l = (conv_ir_file.value && *conv_ir_file.value) ? std::filesystem::path(conv_ir_file.value).wstring() : L"";
    const std::wstring ir_path_r = (conv_ir_file_r.value && *conv_ir_file_r.value) ? std::filesystem::path(conv_ir_file_r.value).wstring() : L"";
    const bool normalize = conv_normalize.value;
    const int32_t channel_mode = static_cast<int32_t>(conv_ch_mode.value);
    const int32_t ts4ch_order = static_cast<int32_t>(conv_ts4ch_order.value);
    const float p_ir_gain = powf(10.0f, static_cast<float>(conv_ir_gain.value) / 20.0f);
    const float p_predelay_ms = static_cast<float>(conv_predelay.value);
    const float p_highcut_khz = static_cast<float>(conv_highcut.value);
    const float p_lowcut_khz = static_cast<float>(conv_lowcut.value);
    const float p_mix = static_cast<float>(conv_mix.value / 100.0);

    ConvReverbState* state = nullptr;
    {
        const std::lock_guard lock(g_conv_state_mutex);
        state = &g_conv_states[audio->object->effect_id];
        state->EnsureDelayLines(Fs);
        if (state->last_sample_index != -1 && state->last_sample_index != audio->object->sample_index)
            state->ClearStreamState();
        state->last_sample_index = audio->object->sample_index + total_samples;

        const bool path_changed = (ir_path_l != state->loaded_path_l) || (ir_path_r != state->loaded_path_r) || (state->loaded_sample_rate != Fs) || (state->loaded_ts4ch_order != ts4ch_order);
        if (!ir_path_l.empty() && path_changed && !state->loading) {
            state->loading = true;
            state->loader.Start([effect_id = audio->object->effect_id, ir_path_l, ir_path_r, Fs, normalize, channel_mode, ts4ch_order](const std::atomic<bool>& stop) {
                LoadIRAsync(stop, effect_id, ir_path_l, ir_path_r, Fs, normalize, channel_mode, ts4ch_order);
            });
        }

        if (state->published && state->published != state->engine) {
            state->engine = state->published;
            state->ClearFilters();
        }
    }

    if (ir_path_l.empty() || !state->engine || p_mix <= 0.0f) return true;
    ConvEngine& engine = *state->engine;

    state->hicut_l.set_cutoff(p_highcut_khz * 1000.0f, static_cast<float>(Fs));
    state->hicut_r.set_cutoff(p_highcut_khz * 1000.0f, static_cast<float>(Fs));
    state->lowcut_l.set_cutoff(p_lowcut_khz * 1000.0f, static_cast<float>(Fs));
    state->lowcut_r.set_cutoff(p_lowcut_khz * 1000.0f, static_cast<float>(Fs));
    const int32_t predelay_samples = static_cast<int32_t>(p_predelay_ms * 0.001f * static_cast<float>(Fs));

    tool::StereoIO io(audio);
    const auto n = static_cast<size_t>(total_samples);
    SanitizeSamples({ io.L(), n });
    SanitizeSamples({ io.R(), n });

    float* const sendL = tool::ScratchBuffer<0>(n);
    float* const sendR = tool::ScratchBuffer<1>(n);
    float* const wetL = tool::ScratchBuffer<2>(n);
    float* const wetR = tool::ScratchBuffer<3>(n);

    for (int32_t i = 0; i < total_samples; ++i) {
        sendL[i] = state->predelay_l.process(io.L()[i], predelay_samples) * p_ir_gain;
        sendR[i] = state->predelay_r.process(io.R()[i], predelay_samples) * p_ir_gain;
    }

    if (engine.true_stereo) {
        engine.ts_conv.Process(sendL, sendR, wetL, wetR, total_samples);
    } else {
        engine.conv_l.Process(sendL, wetL, total_samples);
        engine.conv_r.Process(sendR, wetR, total_samples);
    }

    for (int32_t i = 0; i < total_samples; ++i) {
        float l = state->hicut_l.process(wetL[i]);
        l = l - state->lowcut_l.process(l);
        wetL[i] = l;
        float r = state->hicut_r.process(wetR[i]);
        r = r - state->lowcut_r.process(r);
        wetR[i] = r;
    }

    Avx2Utils::MixAudioAVX2(wetL, io.L(), n, p_mix, 1.0f - p_mix, 1.0f);
    Avx2Utils::MixAudioAVX2(wetR, io.R(), n, p_mix, 1.0f - p_mix, 1.0f);

    constexpr float kOutputSafetyCeiling = 16.0f;
    SafetyClamp(wetL, total_samples, kOutputSafetyCeiling);
    SafetyClamp(wetR, total_samples, kOutputSafetyCeiling);

    io.CommitFrom(wetL, wetR);
    return true;
}

} // namespace

void CleanupConvolutionReverbResources() {
    std::map<int64_t, ConvReverbState> doomed;
    {
        const std::lock_guard lock(g_conv_state_mutex);
        doomed.swap(g_conv_states);
    }
    for (auto& [id, state] : doomed) state.loader.RequestStop();
}

FILTER_PLUGIN_TABLE filter_plugin_table_convolution_reverb = tool::MakeAudioFilterTable(TOOL_NAME, filter_items_convolution_reverb, func_proc_audio_convolution_reverb);
