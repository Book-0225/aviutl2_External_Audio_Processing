#include "Avx2Utils.h"
#include "Eap2Common.h"
#include "FilterItemHelper.h"
#include "ToolCommon.h"

#include <algorithm>
#include <array>
#include <map>
#include <mutex>
#include <vector>

namespace {

constexpr auto TOOL_NAME = L"Reverb";

FILTER_ITEM_TRACK rev_time(L"Room Size", 50.0, 0.0, 100.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK rev_damping(L"Damping", 50.0, 0.0, 100.0, 0.1, nullptr, 1.0);
FILTER_ITEM_TRACK rev_predelay(L"Pre-Delay", 0.0, 0.0, 200.0, 1.0, nullptr, 1.0);
FILTER_ITEM_TRACK rev_mix(L"Mix", 30.0, 0.0, 100.0, 0.1, nullptr, 1.0);

std::vector<void*> filter_items_reverb = FilterItemHelper::ItemList()
                                             .Add(
                                                 rev_time,
                                                 rev_damping,
                                                 rev_predelay,
                                                 rev_mix)
                                             .Build();

constexpr int32_t MAX_BUFFER_SIZE = 48000 * 4;
constexpr int32_t PROCESS_BLOCK_SIZE = tool::kBlockSize;

class CombFilter {
  public:
    std::vector<float> buffer;
    int32_t buf_size = 0;
    int32_t write_pos = 0;
    float feedback = 0.0f;
    float damp = 0.0f;
    float filter_store = 0.0f;

    void set_buffer_size(int32_t size) {
        if (buf_size != size) {
            buffer.assign(size, 0.0f);
            buf_size = size;
            write_pos = 0;
            filter_store = 0.0f;
        }
    }

    float process_sample(float input) {
        const float output = buffer[write_pos];
        filter_store = output * (1.0f - damp) + filter_store * damp;
        buffer[write_pos] = input + filter_store * feedback;

        write_pos++;
        if (write_pos >= buf_size) write_pos = 0;
        return output;
    }

    void process_block(float* out, const float* in, int32_t count) {
        if (buf_size == 0) {
            Avx2Utils::FillBufferAVX2(out, count, 0.0f);
            return;
        }
        for (int32_t i = 0; i < count; ++i)
            out[i] = process_sample(in[i]);
    }

    void clear() {
        Avx2Utils::FillBufferAVX2(buffer.data(), buffer.size(), 0.0f);
        filter_store = 0.0f;
        write_pos = 0;
    }
};

class AllPassFilter {
  public:
    std::vector<float> buffer;
    int32_t buf_size = 0;
    int32_t write_pos = 0;
    float feedback = 0.5f;

    void set_buffer_size(int32_t size) {
        if (buf_size != size) {
            buffer.assign(size, 0.0f);
            buf_size = size;
            write_pos = 0;
        }
    }

    float process_sample(float input) {
        const float buf_out = buffer[write_pos];
        const float output = -input + buf_out;
        buffer[write_pos] = input + (buf_out * feedback);

        write_pos++;
        if (write_pos >= buf_size) write_pos = 0;
        return output;
    }

    void process_block(float* data, int32_t count) {
        if (buf_size == 0) return;
        for (int32_t i = 0; i < count; ++i)
            data[i] = process_sample(data[i]);
    }

    void clear() {
        Avx2Utils::FillBufferAVX2(buffer.data(), buffer.size(), 0.0f);
        write_pos = 0;
    }
};

struct ReverbChannel {
    static constexpr size_t NUM_COMBS = 4;
    static constexpr size_t NUM_ALLPASS = 2;

    std::array<CombFilter, NUM_COMBS> combs;
    std::array<AllPassFilter, NUM_ALLPASS> allpass;
    std::vector<float> pre_delay_buf;

    void init(const std::array<int32_t, NUM_COMBS>& comb_tunings, const std::array<int32_t, NUM_ALLPASS>& allpass_tunings, double sr_scale) {
        for (size_t i = 0; i < NUM_COMBS; ++i) combs[i].set_buffer_size(static_cast<int32_t>(comb_tunings[i] * sr_scale));
        for (size_t i = 0; i < NUM_ALLPASS; ++i) allpass[i].set_buffer_size(static_cast<int32_t>(allpass_tunings[i] * sr_scale));
        pre_delay_buf.assign(MAX_BUFFER_SIZE, 0.0f);
    }

    void update_params(float feedback, float damp) {
        for (auto& c : combs) {
            c.feedback = feedback;
            c.damp = damp;
        }
    }

    void clear() {
        for (auto& c : combs) c.clear();
        for (auto& a : allpass) a.clear();
        Avx2Utils::FillBufferAVX2(pre_delay_buf.data(), pre_delay_buf.size(), 0.0f);
    }
};

struct ReverbState {
    static constexpr std::array<int32_t, 4> comb_tuningsL = { 1116, 1188, 1277, 1356 };
    static constexpr std::array<int32_t, 4> comb_tuningsR = { 1116 + 23, 1188 + 23, 1277 + 23, 1356 + 23 };
    static constexpr std::array<int32_t, 2> allpass_tuningsL = { 556, 441 };
    static constexpr std::array<int32_t, 2> allpass_tuningsR = { 556 + 23, 441 + 23 };

    ReverbChannel left;
    ReverbChannel right;
    int32_t pre_delay_write_pos = 0;

    bool initialized = false;
    double current_sr = 0.0;
    int64_t last_sample_index = -1;

    void init(double sample_rate) {
        const double sr_scale = sample_rate / 44100.0;
        left.init(comb_tuningsL, allpass_tuningsL, sr_scale);
        right.init(comb_tuningsR, allpass_tuningsR, sr_scale);
        pre_delay_write_pos = 0;
        current_sr = sample_rate;
        initialized = true;
    }

    void update_params(float room_size, float damping) {
        const float fb = 0.7f + (room_size / 100.0f) * 0.28f;
        const float d = damping / 100.0f * 0.4f;
        left.update_params(fb, d);
        right.update_params(fb, d);
    }

    void clear() {
        left.clear();
        right.clear();
        pre_delay_write_pos = 0;
    }
};

tool::StateRegistry<ReverbState> g_states;

void ProcessPreDelayBlock(float* out, const float* in, std::vector<float>& buf, int32_t& w_pos, int32_t delay_samples, int32_t count) {
    const int32_t buf_size = std::ssize(buf);
    int32_t r_pos = w_pos - delay_samples;
    if (r_pos < 0) r_pos += buf_size;

    for (int32_t i = 0; i < count; ++i) {
        buf[w_pos] = in[i];
        out[i] = buf[r_pos];

        w_pos++;
        if (w_pos >= buf_size) w_pos = 0;
        r_pos++;
        if (r_pos >= buf_size) r_pos = 0;
    }
}

void ProcessChannelBlock(ReverbChannel& ch, float* dry, int32_t block_size, int32_t& w_pos, int32_t pre_delay_samples, float mix) {
    alignas(32) float temp_wet_in[PROCESS_BLOCK_SIZE];
    alignas(32) float temp_comb_out[PROCESS_BLOCK_SIZE];
    alignas(32) float temp_accum[PROCESS_BLOCK_SIZE];

    ProcessPreDelayBlock(temp_wet_in, dry, ch.pre_delay_buf, w_pos, pre_delay_samples, block_size);

    Avx2Utils::ScaleBufferAVX2(temp_wet_in, temp_wet_in, block_size, 0.2f);
    Avx2Utils::FillBufferAVX2(temp_accum, block_size, 0.0f);

    for (auto& comb : ch.combs) {
        comb.process_block(temp_comb_out, temp_wet_in, block_size);
        Avx2Utils::AccumulateAVX2(temp_accum, temp_comb_out, block_size);
    }

    for (auto& ap : ch.allpass)
        ap.process_block(temp_accum, block_size);

    Avx2Utils::MixAudioAVX2(temp_accum, dry, block_size, mix, 1.0f - mix, 1.0f);
    Avx2Utils::CopyBufferAVX2(dry, temp_accum, block_size);
}

bool func_proc_audio_reverb(FILTER_PROC_AUDIO* audio) {
    const int32_t total_samples = audio->object->sample_num;
    if (total_samples <= 0) return true;

    const float room_size = static_cast<float>(rev_time.value);
    const float damping = static_cast<float>(rev_damping.value);
    const float pre_delay_ms = static_cast<float>(rev_predelay.value);
    const float mix_percent = static_cast<float>(rev_mix.value);
    const float mix = mix_percent / 100.0f;

    if (mix <= 0.0f) return true;

    const double Fs = tool::SampleRate(audio);

    ReverbState& state = g_states.Acquire(audio, [](ReverbState& s) { s.clear(); });
    if (!state.initialized || state.current_sr != Fs) state.init(Fs);

    state.update_params(room_size, damping);

    int32_t pre_delay_samples = static_cast<int32_t>(pre_delay_ms * 0.001 * Fs);
    if (pre_delay_samples >= MAX_BUFFER_SIZE) pre_delay_samples = MAX_BUFFER_SIZE - 1;

    tool::StereoIO io(audio);

    for (int32_t i = 0; i < total_samples; i += PROCESS_BLOCK_SIZE) {
        const int32_t block_size = std::min(PROCESS_BLOCK_SIZE, total_samples - i);

        int32_t w_pos_l = state.pre_delay_write_pos;
        int32_t w_pos_r = state.pre_delay_write_pos;
        ProcessChannelBlock(state.left, io.L() + i, block_size, w_pos_l, pre_delay_samples, mix);
        ProcessChannelBlock(state.right, io.R() + i, block_size, w_pos_r, pre_delay_samples, mix);
        state.pre_delay_write_pos = w_pos_l;
    }

    io.Commit();
    return true;
}

} // namespace

void CleanupReverbResources() {
    g_states.Clear();
}

FILTER_PLUGIN_TABLE filter_plugin_table_reverb = tool::MakeAudioFilterTable(TOOL_NAME, filter_items_reverb, func_proc_audio_reverb);
