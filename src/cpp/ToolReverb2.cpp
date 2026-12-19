#include "Avx2Utils.h"
#include "Eap2Common.h"
#include "FilterItemHelper.h"
#include "Reverb.h"
#include "ToolCommon.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <map>
#include <mutex>
#include <numbers>
#include <vector>

namespace {

constexpr auto TOOL_NAME = L"Reverb";

FILTER_ITEM_TRACK rev_decay(L"ディケイ", 85.0, 0.0, 100.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK rev_size(L"部屋サイズ", 100.0, 10.0, 250.0, 1.0, nullptr, 1.0);
FILTER_ITEM_TRACK rev_diffusion(L"拡散", 70.0, 0.0, 100.0, 1.0, nullptr, 1.0);
FILTER_ITEM_TRACK rev_highcut(L"ハイカット", 18.0, 1.0, 20.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK rev_lowcut(L"ローカット", 0.02, 0.02, 1.0, 0.01, nullptr, 1.0);
FILTER_ITEM_TRACK rev_damping2(L"ダンピング", 50.0, 0.0, 100.0, 1.0, nullptr, 1.0);
FILTER_ITEM_TRACK rev_predelay2(L"プリディレイ", 20.0, 0.0, 200.0, 1.0, nullptr, 1.0);
FILTER_ITEM_TRACK rev_mod_rate(L"変動速度", 1.0, 0.1, 8.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK rev_mod_depth(L"変動量", 40.0, 0.0, 100.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK rev_mix2(L"ミックス", 40.0, 0.0, 100.0, 0.1, nullptr, 1.0);

std::vector<void*> filter_items_reverb2 = FilterItemHelper::ItemList()
                                              .Add(
                                                  rev_decay,
                                                  rev_size,
                                                  rev_diffusion,
                                                  rev_highcut,
                                                  rev_lowcut,
                                                  rev_damping2,
                                                  rev_predelay2,
                                                  rev_mod_rate,
                                                  rev_mod_depth,
                                                  rev_mix2)
                                              .Build();

constexpr int32_t MAX_BUFFER_SIZE = 96000 * 4;
constexpr int32_t PROCESS_BLOCK_SIZE = tool::kBlockSize;

float Lerp(float a, float b, float t) {
    return a + t * (b - a);
}

inline float WrapPosition(float r, float sz) {
    if (r > -sz && r < sz) return r < 0.0f ? r + sz : r;
    r = std::fmod(r, sz);
    if (r < 0.0f) r += sz;
    return r;
}

class ModDelayLine {
  public:
    std::vector<float> buffer;
    int32_t size = 0;
    int32_t w_pos = 0;

    void init(int32_t length) {
        size = length;
        buffer.assign(static_cast<int64_t>(size) + 1, 0.0f);
        w_pos = 0;
    }

    void write(float in) {
        buffer[w_pos] = in;
        w_pos++;
        if (w_pos >= size) w_pos = 0;
    }

    float read_interpolated(float delay_samples) const {
        float r_pos_f = WrapPosition(w_pos - delay_samples, static_cast<float>(size));
        const int32_t r_idx = static_cast<int32_t>(r_pos_f);
        const float frac = r_pos_f - r_idx;
        int32_t r_idx_next = r_idx + 1;
        if (r_idx_next >= size) r_idx_next = 0;
        return Lerp(buffer[r_idx], buffer[r_idx_next], frac);
    }

    void clear() {
        std::ranges::fill(buffer, 0.0f);
        w_pos = 0;
    }

    float read_at_future_wpos(int32_t future_offset, float delay_samples) const {
        float r_pos_f = WrapPosition((w_pos + future_offset) - delay_samples, static_cast<float>(size));
        const int32_t r_idx = static_cast<int32_t>(r_pos_f);
        const float frac = r_pos_f - r_idx;
        const int32_t r_next = (r_idx + 1 >= size) ? 0 : r_idx + 1;
        return Lerp(buffer[r_idx], buffer[r_next], frac);
    }

    void bulk_write(const float* src, int32_t count) {
        for (int32_t i = 0; i < count; ++i) {
            buffer[w_pos++] = src[i];
            if (w_pos >= size) w_pos = 0;
        }
    }
};

class VariableAllPass {
  public:
    ModDelayLine delay;
    float feedback = 0.5f;

    void init(int32_t length) { delay.init(length); }

    float process_scaled(float in, float base_delay, float size_scale) {
        float current_delay_len = base_delay * size_scale;
        if (current_delay_len > static_cast<float>(delay.size - 2)) current_delay_len = static_cast<float>(delay.size - 2);
        const float buf_out = delay.read_interpolated(current_delay_len);
        const float vn = in + (buf_out * feedback);
        delay.write(vn);
        return buf_out - (vn * feedback);
    }

    void clear() { delay.clear(); }
};

struct ReverbParams {
    float decay;
    float size_percent;
    float diffusion;
    float highcut_khz;
    float lowcut_khz;
    float damping;
    float predelay_ms;
    float mod_depth;
    double mod_rate;
};

struct ReverbState2 {
    static constexpr std::array<int32_t, 4> diff_tunings = { 142, 107, 379, 277 };
    static constexpr float tL_d1_base = 672.0f;
    static constexpr float tL_ap_base = 1800.0f;
    static constexpr float tL_d2_base = 4453.0f;
    static constexpr float tR_d1_base = 908.0f;
    static constexpr float tR_ap_base = 2656.0f;
    static constexpr float tR_d2_base = 4217.0f;
    static constexpr std::array<float, 7> tapL_base = { 266, 2974, 1913, 1996, 1990, 187, 1066 };
    static constexpr std::array<float, 7> tapR_base = { 353, 3627, 1228, 2673, 2111, 335, 121 };

    std::array<VariableAllPass, 4> diffusers;
    ModDelayLine delayL;
    ModDelayLine delayR;
    OnePoleLPF dampL;
    OnePoleLPF dampR;
    VariableAllPass tankAP_L;
    VariableAllPass tankAP_R;
    ModDelayLine postDelayL;
    ModDelayLine postDelayR;
    OnePoleLPF inputLPF;
    OnePoleLPF inputHPF;
    std::vector<float> pre_delay_buf;
    int32_t pre_delay_w = 0;
    float lfo_phase = 0.0f;
    float lfo_inc = 0.0f;
    bool initialized = false;
    int64_t last_sample_index = -1;
    double current_sr = 44100.0;

    void init(double sample_rate) {
        current_sr = sample_rate;
        const double scale = sample_rate / 44100.0;
        const double max_size_mult = 3.0;
        for (size_t i = 0; i < diffusers.size(); ++i) diffusers[i].init(static_cast<int32_t>((diff_tunings[i] * scale * 2.0)));
        delayL.init(static_cast<int32_t>((tL_d1_base * scale * max_size_mult) + 1024));
        delayR.init(static_cast<int32_t>((tR_d1_base * scale * max_size_mult) + 1024));
        tankAP_L.init(static_cast<int32_t>((tL_ap_base * scale * max_size_mult)));
        tankAP_R.init(static_cast<int32_t>((tR_ap_base * scale * max_size_mult)));
        postDelayL.init(static_cast<int32_t>((tL_d2_base * scale * max_size_mult)));
        postDelayR.init(static_cast<int32_t>((tR_d2_base * scale * max_size_mult)));
        pre_delay_buf.assign(MAX_BUFFER_SIZE, 0.0f);
        pre_delay_w = 0;
        lfo_phase = 0.0f;
        initialized = true;
    }

    void clear() {
        if (!initialized) return;
        for (auto& d : diffusers) d.clear();
        delayL.clear();
        delayR.clear();
        tankAP_L.clear();
        tankAP_R.clear();
        postDelayL.clear();
        postDelayR.clear();
        Avx2Utils::FillBufferAVX2(pre_delay_buf.data(), pre_delay_buf.size(), 0.0f);
        dampL.store = 0.0f;
        dampR.store = 0.0f;
        inputLPF.store = 0.0f;
        inputHPF.store = 0.0f;
    }

    void process_diffusers_block(float* io, int32_t count, float total_scale, float diff_scale, float g) {
        alignas(32) float del[4][PROCESS_BLOCK_SIZE];
        alignas(32) float s_buf[PROCESS_BLOCK_SIZE];
        for (size_t k = 0; k < diffusers.size(); ++k) {
            const float dlen = diff_tunings[k] * total_scale * diff_scale;
            for (int32_t n = 0; n < count; ++n)
                del[k][n] = diffusers[k].delay.read_at_future_wpos(n, dlen);
        }
        const __m256 vg = _mm256_set1_ps(g);
        for (size_t k = 0; k < diffusers.size(); ++k) {
            int32_t n = 0;
            for (; n + 8 <= count; n += 8) {
                const __m256 x_v = _mm256_load_ps(io + n);
                const __m256 d_v = _mm256_load_ps(del[k] + n);
                const __m256 s_v = _mm256_fmadd_ps(vg, d_v, x_v);
                const __m256 y_v = _mm256_fnmadd_ps(vg, s_v, d_v);
                _mm256_store_ps(s_buf + n, s_v);
                _mm256_store_ps(io + n, y_v);
            }
            for (; n < count; ++n) {
                const float s = io[n] + g * del[k][n];
                io[n] = del[k][n] - g * s;
                s_buf[n] = s;
            }
            diffusers[k].delay.bulk_write(s_buf, count);
        }
    }

    void process_block(float* outL, float* outR, const float* inL, const float* inR, int32_t count, const ReverbParams& p) {
        const float decay_val = p.decay;
        const float size_scale = p.size_percent / 100.0f;
        const float total_scale = static_cast<float>(current_sr / 44100.0);
        const float diff_fb_in = 0.75f * (p.diffusion / 100.0f);
        const float diff_fb_tank = 0.6f * (p.diffusion / 100.0f);
        const float damp_val = 0.02f + (p.damping / 100.0f) * 0.5f;
        inputLPF.set_cutoff(p.highcut_khz * 1000.0f, static_cast<float>(current_sr));
        inputHPF.set_cutoff(p.lowcut_khz * 1000.0f, static_cast<float>(current_sr));
        dampL.set_damping(damp_val);
        dampR.set_damping(damp_val);
        for (auto& d : diffusers) d.feedback = diff_fb_in;
        tankAP_L.feedback = -diff_fb_tank;
        tankAP_R.feedback = -diff_fb_tank;
        int32_t pre_samps = static_cast<int32_t>((p.predelay_ms * 0.001f * current_sr));
        if (pre_samps >= MAX_BUFFER_SIZE) pre_samps = MAX_BUFFER_SIZE - 1;
        int32_t pre_r_idx = pre_delay_w - pre_samps;
        if (pre_r_idx < 0) pre_r_idx += MAX_BUFFER_SIZE;
        const int32_t pd_size = std::ssize(pre_delay_buf);
        lfo_inc = static_cast<float>(2.0 * std::numbers::pi * p.mod_rate / current_sr);
        const float mod_amp = p.mod_depth * 15.0f;

        alignas(32) float diff_io[PROCESS_BLOCK_SIZE];
        const float diff_scale = 1.0f + (size_scale - 1.0f) * 0.25f;
        for (int32_t i = 0; i < count; ++i) {
            const float mono = (inL[i] + inR[i]) * 0.5f;
            pre_delay_buf[pre_delay_w] = mono;
            const float s = pre_delay_buf[pre_r_idx];
            if (++pre_delay_w >= pd_size) pre_delay_w = 0;
            if (++pre_r_idx >= pd_size) pre_r_idx = 0;
            diff_io[i] = inputLPF.process(s - inputHPF.process(s));
        }
        process_diffusers_block(diff_io, count, total_scale, diff_scale, diff_fb_in);

        const float postL_len = tL_d2_base * total_scale * size_scale;
        const float postR_len = tR_d2_base * total_scale * size_scale;
        const float d1L_base = tL_d1_base * total_scale * size_scale;
        const float d1R_base = tR_d1_base * total_scale * size_scale;
        const float apL_base = tL_ap_base * total_scale;
        const float apR_base = tR_ap_base * total_scale;
        std::array<float, 7> tapL{}, tapR{};
        for (size_t t = 0; t < 7; ++t) {
            tapL[t] = tapL_base[t] * total_scale * size_scale;
            tapR[t] = tapR_base[t] * total_scale * size_scale;
        }

        for (int32_t i = 0; i < count; ++i) {
            const float input_sample = diff_io[i];
            lfo_phase += lfo_inc;
            if (lfo_phase > 6.283185f) lfo_phase -= 6.283185f;
            const float lfo_sin = sinf(lfo_phase);
            const float lfo_cos = cosf(lfo_phase);
            const float fbL = postDelayL.read_interpolated(postL_len);
            const float fbR = postDelayR.read_interpolated(postR_len);
            const float tank_in_L = input_sample + fbR * decay_val;
            const float tank_in_R = input_sample + fbL * decay_val;
            const float modL = lfo_sin * mod_amp;
            delayL.write(tank_in_L);
            const float d1L = delayL.read_interpolated(d1L_base + modL);
            const float dampL_out = dampL.process(d1L);
            const float apL_out = tankAP_L.process_scaled(dampL_out, apL_base, size_scale);
            postDelayL.write(apL_out);
            const float modR = lfo_cos * mod_amp;
            delayR.write(tank_in_R);
            const float d1R = delayR.read_interpolated(d1R_base + modR);
            const float dampR_out = dampR.process(d1R);
            const float apR_out = tankAP_R.process_scaled(dampR_out, apR_base, size_scale);
            postDelayR.write(apR_out);
            float accL = 0.0f;
            float accR = 0.0f;
            accL += delayL.read_interpolated(tapL[0]);
            accL += delayL.read_interpolated(tapL[1]);
            accL -= tankAP_L.delay.read_interpolated(tapL[2]);
            accL += postDelayL.read_interpolated(tapL[3]);
            accL -= delayR.read_interpolated(tapL[4]);
            accL -= tankAP_R.delay.read_interpolated(tapL[5]);
            accL -= postDelayR.read_interpolated(tapL[6]);
            accR += delayR.read_interpolated(tapR[0]);
            accR += delayR.read_interpolated(tapR[1]);
            accR -= tankAP_R.delay.read_interpolated(tapR[2]);
            accR += postDelayR.read_interpolated(tapR[3]);
            accR -= delayL.read_interpolated(tapR[4]);
            accR -= tankAP_L.delay.read_interpolated(tapR[5]);
            accR -= postDelayL.read_interpolated(tapR[6]);
            outL[i] = accL * 0.6f;
            outR[i] = accR * 0.6f;
        }
    }
};

tool::StateRegistry<ReverbState2> g_states;

bool func_proc_audio_reverb2(FILTER_PROC_AUDIO* audio) {
    const int32_t total_samples = audio->object->sample_num;
    if (total_samples <= 0) return true;

    float p_decay_norm = static_cast<float>(rev_decay.value / 100.0);
    p_decay_norm *= p_decay_norm;
    const ReverbParams params{
        .decay = 0.30f + (p_decay_norm * 0.63f),
        .size_percent = static_cast<float>(rev_size.value),
        .diffusion = static_cast<float>(rev_diffusion.value),
        .highcut_khz = static_cast<float>(rev_highcut.value),
        .lowcut_khz = static_cast<float>(rev_lowcut.value),
        .damping = static_cast<float>(rev_damping2.value),
        .predelay_ms = static_cast<float>(rev_predelay2.value),
        .mod_depth = static_cast<float>(rev_mod_depth.value / 100.0),
        .mod_rate = rev_mod_rate.value,
    };
    const float p_mix = static_cast<float>(rev_mix2.value / 100.0);

    if (p_mix <= 0.0f) return true;

    const double Fs = tool::SampleRate(audio);

    ReverbState2& state = g_states.Acquire(audio, [](ReverbState2& s) { s.clear(); });
    if (!state.initialized || state.current_sr != Fs) state.init(Fs);

    tool::StereoIO io(audio);

    alignas(32) float wetL[PROCESS_BLOCK_SIZE];
    alignas(32) float wetR[PROCESS_BLOCK_SIZE];

    for (int32_t i = 0; i < total_samples; i += PROCESS_BLOCK_SIZE) {
        const int32_t block_size = std::min(PROCESS_BLOCK_SIZE, total_samples - i);
        float* p_dry_l = io.L() + i;
        float* p_dry_r = io.R() + i;
        state.process_block(wetL, wetR, p_dry_l, p_dry_r, block_size, params);
        Avx2Utils::MixAudioAVX2(wetL, p_dry_l, block_size, p_mix, 1.0f - p_mix, 1.0f);
        Avx2Utils::CopyBufferAVX2(p_dry_l, wetL, block_size);
        Avx2Utils::MixAudioAVX2(wetR, p_dry_r, block_size, p_mix, 1.0f - p_mix, 1.0f);
        Avx2Utils::CopyBufferAVX2(p_dry_r, wetR, block_size);
    }

    io.Commit();
    return true;
}

} // namespace

void CleanupReverbResources2() {
    g_states.Clear();
}

FILTER_PLUGIN_TABLE filter_plugin_table_reverb2 = tool::MakeAudioFilterTable(TOOL_NAME, filter_items_reverb2, func_proc_audio_reverb2);
