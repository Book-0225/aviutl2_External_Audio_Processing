#pragma once
#include "Avx2Utils.h"
#include "Eap2Common.h"

#include <algorithm>
#include <atomic>
#include <cassert>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <map>
#include <memory>
#include <mutex>
#include <string_view>
#include <thread>
#include <vector>

namespace tool {

inline constexpr int32_t kBlockSize = 64;

[[nodiscard]] inline double SampleRate(const FILTER_PROC_AUDIO* audio) {
    return (audio->scene->sample_rate > 0) ? audio->scene->sample_rate : 44100.0;
}

[[nodiscard]] inline int32_t ChannelCount(const FILTER_PROC_AUDIO* audio) {
    return std::min(2, audio->object->channel_num);
}

[[nodiscard]] inline double SmoothingCoef(double ms, double fs) {
    return 1.0 - std::exp(-1.0 / (ms * 0.001 * fs));
}

[[nodiscard]] inline double DbToLinear(double db) {
    return std::pow(10.0, db / 20.0);
}

inline void FollowEnvelope(double& env, double target, double attack_coef, double release_coef) {
    env += (target > env ? attack_coef : release_coef) * (target - env);
}

[[nodiscard]] inline double EnvelopeToDb(double env) {
    return (env > 1.0e-6) ? 20.0 * std::log10(env) : -120.0;
}

struct BiquadState {
    float x1 = 0.0f, x2 = 0.0f, y1 = 0.0f, y2 = 0.0f;

    float Process(float in, float b0, float b1, float b2, float a1, float a2) {
        float out = b0 * in + b1 * x1 + b2 * x2 - a1 * y1 - a2 * y2;
        if (std::abs(out) < 1e-20f) out = 0.0f;
        x2 = x1;
        x1 = in;
        y2 = y1;
        y1 = out;
        return out;
    }
};

template <int32_t Slot>
[[nodiscard]] float* ScratchBuffer(size_t n) {
    thread_local std::vector<float> buf;
    if (buf.size() < n) buf.resize(n);
    return buf.data();
}

template <int32_t Size>
struct StereoRing {
    static constexpr int32_t kSize = Size;
    std::vector<float> L = std::vector<float>(Size, 0.0f);
    std::vector<float> R = std::vector<float>(Size, 0.0f);
    int32_t write_pos = 0;

    void Clear() {
        Avx2Utils::FillBufferAVX2(L.data(), L.size(), 0.0f);
        Avx2Utils::FillBufferAVX2(R.data(), R.size(), 0.0f);
        write_pos = 0;
    }
};

class JoiningThread {
  public:
    JoiningThread() = default;
    JoiningThread(const JoiningThread&) = delete;
    JoiningThread& operator=(const JoiningThread&) = delete;

    ~JoiningThread() { Join(); }

    template <class Fn>
    void Start(Fn&& fn) {
        Join();
        stop_ = std::make_shared<std::atomic<bool>>(false);
        thread_ = std::thread([flag = stop_, f = std::forward<Fn>(fn)]() mutable { f(static_cast<const std::atomic<bool>&>(*flag)); });
    }

    void RequestStop() noexcept {
        if (stop_) stop_->store(true);
    }

    void Join() {
        if (!thread_.joinable()) return;
        RequestStop();
        thread_.join();
    }

  private:
    std::shared_ptr<std::atomic<bool>> stop_;
    std::thread thread_;
};

class StereoIO {
  public:
    enum class Mono { Duplicate,
                      Leave };

    explicit StereoIO(FILTER_PROC_AUDIO* audio, Mono mono = Mono::Duplicate)
        : audio_(audio),
          samples_(audio->object->sample_num),
          channels_(ChannelCount(audio)) {
        assert(samples_ > 0);
        thread_local std::vector<float> bufL, bufR;
        const auto n = static_cast<size_t>(samples_);
        if (bufL.size() < n) {
            bufL.resize(n);
            bufR.resize(n);
        }
        left_ = bufL.data();
        right_ = bufR.data();

        if (channels_ >= 1) audio->get_sample_data(left_, 0);
        if (channels_ >= 2) audio->get_sample_data(right_, 1);
        else if (channels_ == 1 && mono == Mono::Duplicate) Avx2Utils::CopyBufferAVX2(right_, left_, n);
    }

    [[nodiscard]] float* L() const noexcept { return left_; }

    [[nodiscard]] float* R() const noexcept { return right_; }

    [[nodiscard]] int32_t samples() const noexcept { return samples_; }

    [[nodiscard]] int32_t channels() const noexcept { return channels_; }

    void CommitFrom(float* l, float* r) const {
        if (channels_ >= 1) audio_->set_sample_data(l, 0);
        if (channels_ >= 2) audio_->set_sample_data(r, 1);
    }

    void Commit() const {
        if (channels_ >= 1) audio_->set_sample_data(left_, 0);
        if (channels_ >= 2) audio_->set_sample_data(right_, 1);
    }

  private:
    FILTER_PROC_AUDIO* audio_;
    int32_t samples_;
    int32_t channels_;
    float* left_ = nullptr;
    float* right_ = nullptr;
};

template <class State>
class StateRegistry {
  public:
    template <class OnDiscontinuity>
    State& Acquire(const FILTER_PROC_AUDIO* audio, OnDiscontinuity&& onDiscontinuity, int64_t tolerance = 0) {
        const std::lock_guard lock(mutex_);
        State& state = states_[audio->object->effect_id];
        if (state.last_sample_index != -1 && std::abs(state.last_sample_index - audio->object->sample_index) > tolerance)
            onDiscontinuity(state);
        state.last_sample_index = audio->object->sample_index + audio->object->sample_num;
        return state;
    }

    State& Acquire(const FILTER_PROC_AUDIO* audio) {
        return Acquire(audio, [](State&) {});
    }

    State& AcquireReset(const FILTER_PROC_AUDIO* audio) {
        return Acquire(audio, [](State& s) {
            const int64_t keep = s.last_sample_index;
            s = State{};
            s.last_sample_index = keep;
        });
    }

    void Clear() {
        const std::lock_guard lock(mutex_);
        states_.clear();
    }

  private:
    std::mutex mutex_;
    std::map<int64_t, State> states_;
};

template <auto Flag = TYPE_AUDIO_FILTER_OBJECT>
[[nodiscard]] inline FILTER_PLUGIN_TABLE MakeAudioFilterTable(std::wstring_view toolName, std::vector<void*>& items, bool (*proc)(FILTER_PROC_AUDIO*)) {
    return { Flag, gen_tool_name(toolName), eap2::label.c_str(), gen_filter_info(toolName), items.data(), nullptr, proc, nullptr, nullptr };
}

} // namespace tool
