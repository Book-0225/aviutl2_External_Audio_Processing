#pragma once
#include "Avx2Utils.h"
#include "FftUtils.h"

#include <algorithm>
#include <array>
#include <bit>
#include <complex>
#include <cstdint>
#include <memory>
#include <span>
#include <vector>

namespace ConvReverb {

class IrSpectrum;

namespace detail {

class SampleFifo {
  public:
    void Reset(size_t zeros, size_t capacity_hint) {
        size_t cap = std::bit_ceil(std::max<size_t>({ capacity_hint, zeros + 1, 16 }));
        if (buf_.size() < cap) buf_.assign(cap, 0.0f);
        head_ = 0;
        size_ = 0;
        PushZeros(zeros);
    }

    void Push(std::span<const float> data) {
        Reserve(size_ + data.size());
        const size_t tail = (head_ + size_) & mask();
        const size_t first = std::min(data.size(), buf_.size() - tail);
        std::copy_n(data.begin(), first, buf_.begin() + static_cast<std::ptrdiff_t>(tail));
        std::copy(data.begin() + static_cast<std::ptrdiff_t>(first), data.end(), buf_.begin());
        size_ += data.size();
    }

    size_t Pop(float* out, size_t n) {
        const size_t give = std::min(n, size_);
        const size_t first = std::min(give, buf_.size() - head_);
        std::copy_n(buf_.begin() + static_cast<std::ptrdiff_t>(head_), first, out);
        std::copy_n(buf_.begin(), give - first, out + first);
        head_ = (head_ + give) & mask();
        size_ -= give;
        return give;
    }

    [[nodiscard]] size_t size() const { return size_; }

  private:
    [[nodiscard]] size_t mask() const { return buf_.size() - 1; }

    void PushZeros(size_t n) {
        Reserve(size_ + n);
        for (size_t i = 0; i < n; ++i) buf_[(head_ + size_ + i) & mask()] = 0.0f;
        size_ += n;
    }

    void Reserve(size_t needed) {
        if (needed <= buf_.size()) return;
        std::vector<float> grown(std::bit_ceil(needed));
        for (size_t i = 0; i < size_; ++i) grown[i] = buf_[(head_ + i) & mask()];
        buf_ = std::move(grown);
        head_ = 0;
    }

    std::vector<float> buf_;
    size_t head_ = 0;
    size_t size_ = 0;
};

struct AccumTerm {
    std::complex<float>* y;
    const std::complex<float>* x_hist;
    const IrSpectrum* h;
};

inline constexpr size_t kAccumChunk = 1024;

} // namespace detail

class IrSpectrum {
  public:
    bool Build(std::span<const float> ir, int32_t block_size) {
        built_ = false;
        if (!FftUtils::IsPow2(block_size) || block_size > (1 << 24)) return false;
        block_size_ = block_size;
        fft_size_ = block_size * 2;

        const int64_t partitions = (static_cast<int64_t>(ir.size()) + block_size - 1) / block_size;
        num_partitions_ = static_cast<int32_t>(std::max<int64_t>(partitions, 1));

        const auto fft = static_cast<size_t>(fft_size_);
        h_freq_.assign(static_cast<size_t>(num_partitions_) * fft, std::complex<float>(0.0f, 0.0f));
        for (int32_t k = 0; k < num_partitions_; ++k) {
            const std::span<std::complex<float>> part(h_freq_.data() + static_cast<size_t>(k) * fft, fft);
            const size_t base = static_cast<size_t>(k) * static_cast<size_t>(block_size_);
            for (size_t i = 0; i < static_cast<size_t>(block_size_) && base + i < ir.size(); ++i)
                part[i] = std::complex<float>(ir[base + i], 0.0f);
            FftUtils::FftInplace(part, false);
        }
        built_ = true;
        return true;
    }

    [[nodiscard]] bool IsBuilt() const { return built_; }

    [[nodiscard]] int32_t BlockSize() const { return block_size_; }

    [[nodiscard]] int32_t FftSize() const { return fft_size_; }

    [[nodiscard]] int32_t NumPartitions() const { return num_partitions_; }

    [[nodiscard]] std::span<const std::complex<float>> Partition(int32_t k) const {
        const auto fft = static_cast<size_t>(fft_size_);
        return { h_freq_.data() + static_cast<size_t>(k) * fft, fft };
    }

  private:
    int32_t block_size_ = 0;
    int32_t fft_size_ = 0;
    int32_t num_partitions_ = 0;
    bool built_ = false;
    std::vector<std::complex<float>> h_freq_;
};

namespace detail {

inline void AccumulatePartitions(std::span<const AccumTerm> terms, int32_t hist_write, int32_t p, size_t fft_size) {
    for (size_t off = 0; off < fft_size; off += kAccumChunk) {
        const size_t len = std::min(kAccumChunk, fft_size - off);
        for (int32_t k = 0; k < p; ++k) {
            int32_t idx = hist_write - k;
            if (idx < 0) idx += p;
            for (const AccumTerm& t : terms)
                Avx2Utils::ComplexMulAccumulateAVX2(t.y + off, t.x_hist + static_cast<size_t>(idx) * fft_size + off, t.h->Partition(k).data() + off, len);
        }
    }
}

inline void ForwardBlock(std::vector<float>& sliding, const float* in, int32_t block_size, std::span<std::complex<float>> out) {
    std::copy_n(sliding.begin() + block_size, block_size, sliding.begin());
    std::copy_n(in, block_size, sliding.begin() + block_size);
    for (size_t i = 0; i < out.size(); ++i) out[i] = std::complex<float>(sliding[i], 0.0f);
    FftUtils::FftInplace(out, false);
}

} // namespace detail

class PartitionedConvolver {
  public:
    void Init(std::shared_ptr<const IrSpectrum> spectrum) {
        spectrum_ = std::move(spectrum);
        if (!spectrum_ || !spectrum_->IsBuilt()) {
            ready_ = false;
            return;
        }
        const int32_t p = spectrum_->NumPartitions();
        const auto fft_size = static_cast<size_t>(spectrum_->FftSize());
        block_size_ = spectrum_->BlockSize();

        FftUtils::Prepare(spectrum_->FftSize());
        x_hist_.assign(static_cast<size_t>(p) * fft_size, std::complex<float>(0.0f, 0.0f));
        sliding_.assign(fft_size, 0.0f);
        y_scratch_.assign(fft_size, std::complex<float>(0.0f, 0.0f));
        hist_write_ = 0;
        ready_ = true;
    }

    [[nodiscard]] bool IsReady() const { return ready_; }

    [[nodiscard]] int32_t BlockSize() const { return block_size_; }

    void Process(const float* in, float* out) {
        if (!ready_) {
            std::fill(out, out + block_size_, 0.0f);
            return;
        }
        const int32_t p = spectrum_->NumPartitions();
        const auto fft_size = static_cast<size_t>(spectrum_->FftSize());

        detail::ForwardBlock(sliding_, in, block_size_, { x_hist_.data() + static_cast<size_t>(hist_write_) * fft_size, fft_size });

        std::ranges::fill(y_scratch_, std::complex<float>(0.0f, 0.0f));
        const std::array terms{ detail::AccumTerm{ y_scratch_.data(), x_hist_.data(), spectrum_.get() } };
        detail::AccumulatePartitions(terms, hist_write_, p, fft_size);

        FftUtils::FftInplace(y_scratch_, true);
        for (int32_t i = 0; i < block_size_; ++i) out[i] = y_scratch_[static_cast<size_t>(block_size_ + i)].real();

        hist_write_ = (hist_write_ + 1) % p;
    }

    void Clear() {
        std::ranges::fill(x_hist_, std::complex<float>(0.0f, 0.0f));
        std::ranges::fill(sliding_, 0.0f);
        hist_write_ = 0;
    }

  private:
    std::shared_ptr<const IrSpectrum> spectrum_;
    int32_t block_size_ = 0;
    int32_t hist_write_ = 0;
    bool ready_ = false;

    std::vector<std::complex<float>> x_hist_;
    std::vector<std::complex<float>> y_scratch_;
    std::vector<float> sliding_;
};

class StreamingConvolver {
  public:
    void Init(std::shared_ptr<const IrSpectrum> spectrum) {
        conv_.Init(std::move(spectrum));
        ready_ = conv_.IsReady();
        if (!ready_) return;
        block_size_ = conv_.BlockSize();
        in_buf_.assign(static_cast<size_t>(block_size_), 0.0f);
        block_out_.assign(static_cast<size_t>(block_size_), 0.0f);
        in_fill_ = 0;
        out_fifo_.Reset(static_cast<size_t>(block_size_), static_cast<size_t>(block_size_) * 8);
    }

    [[nodiscard]] bool IsReady() const { return ready_; }

    void Process(const float* in, float* out, int32_t n) {
        if (!ready_) {
            std::fill(out, out + n, 0.0f);
            return;
        }
        int32_t i = 0;
        while (i < n) {
            const int32_t take = std::min(block_size_ - in_fill_, n - i);
            std::copy_n(in + i, take, in_buf_.begin() + in_fill_);
            in_fill_ += take;
            i += take;
            if (in_fill_ == block_size_) {
                conv_.Process(in_buf_.data(), block_out_.data());
                out_fifo_.Push(block_out_);
                in_fill_ = 0;
            }
        }

        const auto give = static_cast<int32_t>(out_fifo_.Pop(out, static_cast<size_t>(n)));
        std::fill(out + give, out + n, 0.0f);
    }

    void Clear() {
        conv_.Clear();
        std::ranges::fill(in_buf_, 0.0f);
        in_fill_ = 0;
        out_fifo_.Reset(static_cast<size_t>(block_size_), static_cast<size_t>(block_size_) * 8);
    }

  private:
    PartitionedConvolver conv_;
    int32_t block_size_ = 0;
    int32_t in_fill_ = 0;
    bool ready_ = false;
    std::vector<float> in_buf_;
    std::vector<float> block_out_;
    detail::SampleFifo out_fifo_;
};

class TrueStereoSpectrum {
  public:
    bool Build(std::span<const float> ir_ll, std::span<const float> ir_lr, std::span<const float> ir_rl, std::span<const float> ir_rr, int32_t block_size) {
        built_ = false;
        const size_t max_len = std::max({ ir_ll.size(), ir_lr.size(), ir_rl.size(), ir_rr.size() });
        auto pad = [&](std::span<const float> v) {
            std::vector<float> out(v.begin(), v.end());
            out.resize(max_len, 0.0f);
            return out;
        };
        built_ = h_ll_.Build(pad(ir_ll), block_size) && h_lr_.Build(pad(ir_lr), block_size) &&
                 h_rl_.Build(pad(ir_rl), block_size) && h_rr_.Build(pad(ir_rr), block_size);
        return built_;
    }

    [[nodiscard]] bool IsBuilt() const { return built_; }

    [[nodiscard]] int32_t BlockSize() const { return h_ll_.BlockSize(); }

    [[nodiscard]] int32_t FftSize() const { return h_ll_.FftSize(); }

    [[nodiscard]] int32_t NumPartitions() const { return h_ll_.NumPartitions(); }

    [[nodiscard]] const IrSpectrum& LL() const { return h_ll_; }

    [[nodiscard]] const IrSpectrum& LR() const { return h_lr_; }

    [[nodiscard]] const IrSpectrum& RL() const { return h_rl_; }

    [[nodiscard]] const IrSpectrum& RR() const { return h_rr_; }

  private:
    IrSpectrum h_ll_;
    IrSpectrum h_lr_;
    IrSpectrum h_rl_;
    IrSpectrum h_rr_;
    bool built_ = false;
};

class TrueStereoConvolver {
  public:
    void Init(std::shared_ptr<const TrueStereoSpectrum> spectrum) {
        spectrum_ = std::move(spectrum);
        if (!spectrum_ || !spectrum_->IsBuilt()) {
            ready_ = false;
            return;
        }
        block_size_ = spectrum_->BlockSize();
        const auto fft_size = static_cast<size_t>(spectrum_->FftSize());
        const auto p = static_cast<size_t>(spectrum_->NumPartitions());

        FftUtils::Prepare(spectrum_->FftSize());
        x_hist_l_.assign(p * fft_size, std::complex<float>(0.0f, 0.0f));
        x_hist_r_.assign(p * fft_size, std::complex<float>(0.0f, 0.0f));
        sliding_l_.assign(fft_size, 0.0f);
        sliding_r_.assign(fft_size, 0.0f);
        y_l_.assign(fft_size, std::complex<float>(0.0f, 0.0f));
        y_r_.assign(fft_size, std::complex<float>(0.0f, 0.0f));
        hist_write_ = 0;
        ready_ = true;
    }

    [[nodiscard]] bool IsReady() const { return ready_; }

    [[nodiscard]] int32_t BlockSize() const { return block_size_; }

    void Process(const float* in_l, const float* in_r, float* out_l, float* out_r) {
        if (!ready_) {
            std::fill(out_l, out_l + block_size_, 0.0f);
            std::fill(out_r, out_r + block_size_, 0.0f);
            return;
        }
        const int32_t p = spectrum_->NumPartitions();
        const auto fft_size = static_cast<size_t>(spectrum_->FftSize());
        const size_t slot = static_cast<size_t>(hist_write_) * fft_size;

        detail::ForwardBlock(sliding_l_, in_l, block_size_, { x_hist_l_.data() + slot, fft_size });
        detail::ForwardBlock(sliding_r_, in_r, block_size_, { x_hist_r_.data() + slot, fft_size });

        std::ranges::fill(y_l_, std::complex<float>(0.0f, 0.0f));
        std::ranges::fill(y_r_, std::complex<float>(0.0f, 0.0f));
        const std::array terms{
            detail::AccumTerm{ y_l_.data(), x_hist_l_.data(), &spectrum_->LL() },
            detail::AccumTerm{ y_l_.data(), x_hist_r_.data(), &spectrum_->RL() },
            detail::AccumTerm{ y_r_.data(), x_hist_l_.data(), &spectrum_->LR() },
            detail::AccumTerm{ y_r_.data(), x_hist_r_.data(), &spectrum_->RR() },
        };
        detail::AccumulatePartitions(terms, hist_write_, p, fft_size);

        FftUtils::FftInplace(y_l_, true);
        FftUtils::FftInplace(y_r_, true);
        for (int32_t i = 0; i < block_size_; ++i) {
            out_l[i] = y_l_[static_cast<size_t>(block_size_ + i)].real();
            out_r[i] = y_r_[static_cast<size_t>(block_size_ + i)].real();
        }

        hist_write_ = (hist_write_ + 1) % p;
    }

    void Clear() {
        std::ranges::fill(x_hist_l_, std::complex<float>(0.0f, 0.0f));
        std::ranges::fill(x_hist_r_, std::complex<float>(0.0f, 0.0f));
        std::ranges::fill(sliding_l_, 0.0f);
        std::ranges::fill(sliding_r_, 0.0f);
        hist_write_ = 0;
    }

  private:
    std::shared_ptr<const TrueStereoSpectrum> spectrum_;
    int32_t block_size_ = 0;
    int32_t hist_write_ = 0;
    bool ready_ = false;

    std::vector<std::complex<float>> x_hist_l_;
    std::vector<std::complex<float>> x_hist_r_;
    std::vector<std::complex<float>> y_l_;
    std::vector<std::complex<float>> y_r_;
    std::vector<float> sliding_l_;
    std::vector<float> sliding_r_;
};

class TrueStereoStreamingConvolver {
  public:
    void Init(std::shared_ptr<const TrueStereoSpectrum> spectrum) {
        conv_.Init(std::move(spectrum));
        ready_ = conv_.IsReady();
        if (!ready_) return;
        block_size_ = conv_.BlockSize();
        const auto b = static_cast<size_t>(block_size_);
        in_l_.assign(b, 0.0f);
        in_r_.assign(b, 0.0f);
        block_l_.assign(b, 0.0f);
        block_r_.assign(b, 0.0f);
        in_fill_ = 0;
        out_l_.Reset(b, b * 8);
        out_r_.Reset(b, b * 8);
    }

    [[nodiscard]] bool IsReady() const { return ready_; }

    void Process(const float* in_l, const float* in_r, float* out_l, float* out_r, int32_t n) {
        if (!ready_) {
            std::fill(out_l, out_l + n, 0.0f);
            std::fill(out_r, out_r + n, 0.0f);
            return;
        }
        int32_t i = 0;
        while (i < n) {
            const int32_t take = std::min(block_size_ - in_fill_, n - i);
            std::copy_n(in_l + i, take, in_l_.begin() + in_fill_);
            std::copy_n(in_r + i, take, in_r_.begin() + in_fill_);
            in_fill_ += take;
            i += take;
            if (in_fill_ == block_size_) {
                conv_.Process(in_l_.data(), in_r_.data(), block_l_.data(), block_r_.data());
                out_l_.Push(block_l_);
                out_r_.Push(block_r_);
                in_fill_ = 0;
            }
        }

        const auto give = static_cast<int32_t>(out_l_.Pop(out_l, static_cast<size_t>(n)));
        out_r_.Pop(out_r, static_cast<size_t>(n));
        std::fill(out_l + give, out_l + n, 0.0f);
        std::fill(out_r + give, out_r + n, 0.0f);
    }

    void Clear() {
        conv_.Clear();
        std::ranges::fill(in_l_, 0.0f);
        std::ranges::fill(in_r_, 0.0f);
        in_fill_ = 0;
        const auto b = static_cast<size_t>(block_size_);
        out_l_.Reset(b, b * 8);
        out_r_.Reset(b, b * 8);
    }

  private:
    TrueStereoConvolver conv_;
    int32_t block_size_ = 0;
    int32_t in_fill_ = 0;
    bool ready_ = false;
    std::vector<float> in_l_;
    std::vector<float> in_r_;
    std::vector<float> block_l_;
    std::vector<float> block_r_;
    detail::SampleFifo out_l_;
    detail::SampleFifo out_r_;
};

} // namespace ConvReverb
