#pragma once
#include <algorithm>
#include <bit>
#include <cstdint>
#include <cstring>
#include <expected>
#include <filesystem>
#include <fstream>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <vector>

namespace WavLoader {

struct WavData {
    bool valid = false;
    int32_t sample_rate = 0;
    int32_t channels = 0;
    std::vector<float> left;
    std::vector<float> right;
    std::string error;
};

struct WavDataMulti {
    bool valid = false;
    int32_t sample_rate = 0;
    int32_t channels = 0;
    std::vector<std::vector<float>> ch;
    std::string error;
};

enum class WavError : uint8_t {
    CannotOpen,
    TooSmall,
    ReadFailed,
    BadRiffHeader,
    MissingChunks,
    BadChannelCount,
    BadSampleRate,
    UnsupportedFormat,
    UnsupportedBitDepth,
    BadBlockSize,
    NoSamples,
};

[[nodiscard]] constexpr std::string_view to_string(WavError e) noexcept {
    switch (e) {
        case WavError::CannotOpen:
            return "ファイルを開けませんでした";
        case WavError::TooSmall:
            return "ファイルが小さすぎます";
        case WavError::ReadFailed:
            return "読み込みに失敗しました";
        case WavError::BadRiffHeader:
            return "RIFF/WAVEヘッダが不正です";
        case WavError::MissingChunks:
            return "fmt/dataチャンクが見つかりません";
        case WavError::BadChannelCount:
            return "チャンネル数が不正です";
        case WavError::BadSampleRate:
            return "サンプルレートが不正です";
        case WavError::UnsupportedFormat:
            return "非対応のフォーマットです(PCM/IEEE Float以外のフォーマットです。ADPCM等の圧縮WAVは非対応です)";
        case WavError::UnsupportedBitDepth:
            return "非対応のビット深度です";
        case WavError::BadBlockSize:
            return "ブロックサイズが不正です";
        case WavError::NoSamples:
            return "サンプルデータが空です";
    }
    return "不明なエラー";
}

namespace detail {

struct ParsedWav {
    int32_t sample_rate = 0;
    int32_t channels = 0;
    std::vector<std::vector<float>> ch;
};

enum class SampleFormat : uint8_t { U8,
                                    S16,
                                    S24,
                                    S32,
                                    F32,
                                    F64 };

inline constexpr uint16_t kFormatPcm = 1;
inline constexpr uint16_t kFormatFloat = 3;
inline constexpr uint16_t kFormatExtensible = 0xFFFE;

[[nodiscard]] constexpr uint32_t ReadU16LE(const uint8_t* p) noexcept {
    return static_cast<uint32_t>(p[0]) | (static_cast<uint32_t>(p[1]) << 8);
}

[[nodiscard]] constexpr uint32_t ReadU32LE(const uint8_t* p) noexcept {
    return ReadU16LE(p) | (ReadU16LE(p + 2) << 16);
}

[[nodiscard]] constexpr uint64_t ReadU64LE(const uint8_t* p) noexcept {
    return static_cast<uint64_t>(ReadU32LE(p)) | (static_cast<uint64_t>(ReadU32LE(p + 4)) << 32);
}

[[nodiscard]] constexpr float DecodeU8(const uint8_t* p) noexcept {
    return (static_cast<float>(p[0]) - 128.0f) / 128.0f;
}

[[nodiscard]] constexpr float DecodeS16(const uint8_t* p) noexcept {
    return static_cast<float>(static_cast<int16_t>(ReadU16LE(p))) / 32768.0f;
}

[[nodiscard]] constexpr float DecodeS24(const uint8_t* p) noexcept {
    const int32_t v = static_cast<int32_t>(ReadU16LE(p) | (static_cast<uint32_t>(p[2]) << 16));
    return static_cast<float>((v ^ 0x800000) - 0x800000) / 8388608.0f;
}

[[nodiscard]] constexpr float DecodeS32(const uint8_t* p) noexcept {
    return static_cast<float>(static_cast<int32_t>(ReadU32LE(p))) / 2147483648.0f;
}

[[nodiscard]] constexpr float DecodeF32(const uint8_t* p) noexcept {
    return std::bit_cast<float>(ReadU32LE(p));
}

[[nodiscard]] constexpr float DecodeF64(const uint8_t* p) noexcept {
    return static_cast<float>(std::bit_cast<double>(ReadU64LE(p)));
}

[[nodiscard]] constexpr std::optional<SampleFormat> ResolveFormat(uint32_t format_tag, uint32_t bits) noexcept {
    if (format_tag == kFormatPcm) {
        switch (bits) {
            case 8:
                return SampleFormat::U8;
            case 16:
                return SampleFormat::S16;
            case 24:
                return SampleFormat::S24;
            case 32:
                return SampleFormat::S32;
            default:
                return std::nullopt;
        }
    }
    if (format_tag == kFormatFloat) {
        if (bits == 32) return SampleFormat::F32;
        if (bits == 64) return SampleFormat::F64;
    }
    return std::nullopt;
}

template <class Decode>
constexpr void DecodeFrames(const uint8_t* data, size_t frames, size_t channels, size_t bytes_per_sample, std::vector<std::vector<float>>& ch, Decode decode) {
    const size_t block_align = bytes_per_sample * channels;
    for (size_t i = 0; i < frames; ++i) {
        const uint8_t* frame = data + i * block_align;
        for (size_t c = 0; c < channels; ++c)
            ch[c][i] = decode(frame + c * bytes_per_sample);
    }
}

[[nodiscard]] constexpr bool TagIs(std::span<const uint8_t> bytes, size_t pos, std::string_view tag) noexcept {
    for (size_t i = 0; i < tag.size(); ++i)
        if (bytes[pos + i] != static_cast<uint8_t>(tag[i])) return false;
    return true;
}

} // namespace detail

[[nodiscard]] constexpr std::expected<detail::ParsedWav, WavError> ParseWav(std::span<const uint8_t> buf) {
    using namespace detail;

    if (buf.size() <= 44) return std::unexpected(WavError::TooSmall);
    if (!TagIs(buf, 0, "RIFF") || !TagIs(buf, 8, "WAVE")) return std::unexpected(WavError::BadRiffHeader);

    uint32_t fmt_tag = 0, fmt_channels = 0, fmt_rate = 0, fmt_bits = 0;
    bool fmt_found = false;
    std::span<const uint8_t> data;
    bool data_found = false;

    size_t pos = 12;
    while (pos + 8 <= buf.size()) {
        const size_t body = pos + 8;
        const size_t size = std::min<size_t>(ReadU32LE(buf.data() + pos + 4), buf.size() - body);

        if (TagIs(buf, pos, "fmt ") && size >= 16) {
            const uint8_t* f = buf.data() + body;
            fmt_tag = ReadU16LE(f);
            fmt_channels = ReadU16LE(f + 2);
            fmt_rate = ReadU32LE(f + 4);
            fmt_bits = ReadU16LE(f + 14);
            if (fmt_tag == kFormatExtensible && size >= 40) fmt_tag = ReadU16LE(f + 24);
            fmt_found = true;
        } else if (TagIs(buf, pos, "data")) {
            data = buf.subspan(body, size);
            data_found = true;
        }

        pos = body + size + (size & 1);
    }

    if (!fmt_found || !data_found || data.empty()) return std::unexpected(WavError::MissingChunks);
    if (fmt_channels == 0) return std::unexpected(WavError::BadChannelCount);
    if (fmt_rate == 0 || fmt_rate > static_cast<uint32_t>(INT32_MAX)) return std::unexpected(WavError::BadSampleRate);
    if (fmt_tag != kFormatPcm && fmt_tag != kFormatFloat) return std::unexpected(WavError::UnsupportedFormat);
    const auto format = ResolveFormat(fmt_tag, fmt_bits);
    if (!format) return std::unexpected(WavError::UnsupportedBitDepth);

    const size_t bytes_per_sample = fmt_bits / 8;
    const size_t block_align = bytes_per_sample * fmt_channels;
    if (block_align == 0) return std::unexpected(WavError::BadBlockSize);
    const size_t frames = data.size() / block_align;
    if (frames == 0) return std::unexpected(WavError::NoSamples);

    ParsedWav out;
    out.sample_rate = static_cast<int32_t>(fmt_rate);
    out.channels = static_cast<int32_t>(fmt_channels);
    out.ch.assign(fmt_channels, std::vector<float>(frames));

    auto run = [&](auto decode) { DecodeFrames(data.data(), frames, fmt_channels, bytes_per_sample, out.ch, decode); };
    switch (*format) {
        case SampleFormat::U8:
            run(DecodeU8);
            break;
        case SampleFormat::S16:
            run(DecodeS16);
            break;
        case SampleFormat::S24:
            run(DecodeS24);
            break;
        case SampleFormat::S32:
            run(DecodeS32);
            break;
        case SampleFormat::F32:
            run(DecodeF32);
            break;
        case SampleFormat::F64:
            run(DecodeF64);
            break;
    }
    return out;
}

namespace detail {

[[nodiscard]] inline std::expected<std::vector<uint8_t>, WavError> ReadWholeFile(const std::filesystem::path& path) {
    std::ifstream f(path, std::ios::binary | std::ios::ate);
    if (!f) return std::unexpected(WavError::CannotOpen);

    const std::streamoff size = f.tellg();
    if (size <= 44) return std::unexpected(WavError::TooSmall);

    std::vector<uint8_t> bytes(static_cast<size_t>(size));
    f.seekg(0, std::ios::beg);
    if (!f.read(reinterpret_cast<char*>(bytes.data()), size)) return std::unexpected(WavError::ReadFailed);
    return bytes;
}

[[nodiscard]] inline std::expected<ParsedWav, WavError> ParseFile(const std::filesystem::path& path) {
    auto bytes = ReadWholeFile(path);
    if (!bytes) return std::unexpected(bytes.error());
    return ParseWav(*bytes);
}

} // namespace detail

[[nodiscard]] inline WavData Load(const std::filesystem::path& path) {
    WavData out;
    auto parsed = detail::ParseFile(path);
    if (!parsed) {
        out.error = to_string(parsed.error());
        return out;
    }
    out.valid = true;
    out.sample_rate = parsed->sample_rate;
    out.channels = parsed->channels;
    out.left = std::move(parsed->ch[0]);
    out.right = (parsed->channels >= 2) ? std::move(parsed->ch[1]) : out.left;
    return out;
}

[[nodiscard]] inline WavDataMulti LoadMulti(const std::filesystem::path& path) {
    WavDataMulti out;
    auto parsed = detail::ParseFile(path);
    if (!parsed) {
        out.error = to_string(parsed.error());
        return out;
    }
    out.valid = true;
    out.sample_rate = parsed->sample_rate;
    out.channels = parsed->channels;
    out.ch = std::move(parsed->ch);
    return out;
}

[[nodiscard]] constexpr std::vector<float> ResampleLinear(std::span<const float> in, int32_t src_rate, int32_t dst_rate) {
    if (src_rate <= 0 || dst_rate <= 0 || src_rate == dst_rate || in.empty()) return std::vector<float>(in.begin(), in.end());
    const double ratio = static_cast<double>(src_rate) / static_cast<double>(dst_rate);
    const size_t out_len = static_cast<size_t>(static_cast<double>(in.size()) / ratio);
    std::vector<float> out(out_len);
    for (size_t i = 0; i < out_len; ++i) {
        const double src_pos = static_cast<double>(i) * ratio;
        const size_t idx = static_cast<size_t>(src_pos);
        const double frac = src_pos - static_cast<double>(idx);
        const float a = in[idx];
        const float b = (idx + 1 < in.size()) ? in[idx + 1] : in[idx];
        out[i] = static_cast<float>(a + (b - a) * frac);
    }
    return out;
}

} // namespace WavLoader
