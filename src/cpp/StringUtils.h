#pragma once

#include <bit>
#include <charconv>
#include <climits>
#include <compressapi.h>
#include <cstdint>
#include <cstring>
#include <format>
#include <limits>
#include <mutex>
#include <new>
#include <optional>
#include <span>
#include <string>
#include <string_view>
#include <type_traits>
#include <utility>
#include <vector>
#include <windows.h>

namespace StringUtils {

inline constexpr char kCompressedBlobMagic[8] = { 'E', 'A', 'P', '2', 'C', 'M', 'P', '1' };

struct CompressedBlobHeader {
    char magic[sizeof(kCompressedBlobMagic)];
    uint64_t originalSize;
};

static_assert(sizeof(CompressedBlobHeader) == 16 && std::is_trivially_copyable_v<CompressedBlobHeader>);

namespace detail {

template <class F>
class ScopeExit {
  public:
    explicit ScopeExit(F f) : f_(std::move(f)) {}

    ScopeExit(const ScopeExit&) = delete;
    ScopeExit& operator=(const ScopeExit&) = delete;

    ~ScopeExit() { f_(); }

  private:
    F f_;
};

[[nodiscard]] constexpr int32_t HexDigitValue(char c) noexcept {
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

inline constexpr std::string_view kBase64Alphabet = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";

[[nodiscard]] constexpr int32_t Base64Value(char c) noexcept {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '+') return 62;
    if (c == '/') return 0x3F;
    return -1;
}

[[nodiscard]] constexpr bool IsBase64Space(char c) noexcept {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n';
}

} // namespace detail

[[nodiscard]] inline std::string WideToUtf8(std::wstring_view w) {
    if (w.empty() || w.size() > static_cast<size_t>(INT_MAX)) return {};
    const int32_t len = static_cast<int32_t>(w.size());
    const int32_t size_needed = WideCharToMultiByte(CP_UTF8, 0, w.data(), len, nullptr, 0, nullptr, nullptr);
    if (size_needed <= 0) return {};
    std::string result(static_cast<size_t>(size_needed), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.data(), len, result.data(), size_needed, nullptr, nullptr);
    return result;
}

[[nodiscard]] inline std::wstring Utf8ToWide(std::string_view s) {
    if (s.empty() || s.size() > static_cast<size_t>(INT_MAX)) return {};
    const int32_t len = static_cast<int32_t>(s.size());
    const int32_t size_needed = MultiByteToWideChar(CP_UTF8, 0, s.data(), len, nullptr, 0);
    if (size_needed <= 0) return {};
    std::wstring result(static_cast<size_t>(size_needed), L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), len, result.data(), size_needed);
    return result;
}

[[nodiscard]] inline std::string GenerateUUID() {
    UUID u;
    const RPC_STATUS status = UuidCreate(&u);
    if (status != RPC_S_OK && status != RPC_S_UUID_LOCAL_ONLY) return {};
    RPC_CSTR s = nullptr;
    if (UuidToStringA(&u, &s) != RPC_S_OK) return {};

    std::string r(reinterpret_cast<const char*>(s));
    RpcStringFreeA(&s);
    return r;
}

[[nodiscard]] constexpr std::string HexToString(std::string_view hex) {
    std::string res;
    res.reserve(hex.size() / 2);
    for (size_t i = 0; i + 1 < hex.size(); i += 2) {
        const int32_t hi = detail::HexDigitValue(hex[i]);
        const int32_t lo = detail::HexDigitValue(hex[i + 1]);
        if (hi < 0 || lo < 0) continue;
        res.push_back(static_cast<char>((hi << 4) | lo));
    }
    while (!res.empty() && res.back() == '\0')
        res.pop_back();
    return res;
}

[[nodiscard]] constexpr std::string Base64Encode(std::span<const uint8_t> data) {
    std::string out;
    out.reserve((data.size() + 2) / 3 * 4);
    for (size_t i = 0; i < data.size(); i += 3) {
        const size_t remain = data.size() - i;
        const uint32_t block = (static_cast<uint32_t>(data[i]) << 16) |
                               (remain > 1 ? static_cast<uint32_t>(data[i + 1]) << 8 : 0u) |
                               (remain > 2 ? static_cast<uint32_t>(data[i + 2]) : 0u);
        out.push_back(detail::kBase64Alphabet[(block >> 18) & 0x3F]);
        out.push_back(detail::kBase64Alphabet[(block >> 12) & 0x3F]);
        out.push_back(remain > 1 ? detail::kBase64Alphabet[(block >> 6) & 0x3F] : '=');
        out.push_back(remain > 2 ? detail::kBase64Alphabet[block & 0x3F] : '=');
    }
    return out;
}

[[nodiscard]] constexpr std::optional<std::vector<uint8_t>> Base64Decode(std::string_view in) {
    std::vector<uint8_t> out;
    out.reserve(in.size() / 4 * 3 + 3);

    uint32_t acc = 0;
    int32_t bits = 0;
    size_t data_chars = 0, pad_chars = 0;

    for (const char c : in) {
        if (detail::IsBase64Space(c)) continue;
        if (c == '=') {
            ++pad_chars;
            continue;
        }
        const int32_t v = detail::Base64Value(c);
        if (v < 0 || pad_chars > 0) return std::nullopt;
        acc = (acc << 6) | static_cast<uint32_t>(v);
        bits += 6;
        ++data_chars;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<uint8_t>((acc >> bits) & 0xFF));
        }
    }

    const size_t rem = data_chars % 4;
    if (rem == 1) return std::nullopt;
    if (pad_chars != 0 && (data_chars + pad_chars) % 4 != 0) return std::nullopt;
    if (pad_chars > 2) return std::nullopt;
    return out;
}

[[nodiscard]] inline std::optional<std::vector<BYTE>> CompressBlob(std::span<const BYTE> data) {
    if (data.empty()) return std::nullopt;

    COMPRESSOR_HANDLE compressor = nullptr;
    if (!CreateCompressor(COMPRESS_ALGORITHM_XPRESS_HUFF, nullptr, &compressor)) return std::nullopt;
    detail::ScopeExit close_compressor{ [&] { CloseCompressor(compressor); } };

    void* const src = const_cast<BYTE*>(data.data());

    size_t compressedSize = 0;
    if (!Compress(compressor, src, data.size(), nullptr, 0, &compressedSize) && GetLastError() != ERROR_INSUFFICIENT_BUFFER)
        return std::nullopt;

    std::vector<BYTE> out(sizeof(CompressedBlobHeader) + compressedSize);
    CompressedBlobHeader header{};
    std::memcpy(header.magic, kCompressedBlobMagic, sizeof(kCompressedBlobMagic));
    header.originalSize = static_cast<uint64_t>(data.size());
    std::memcpy(out.data(), &header, sizeof(header));

    size_t writtenSize = compressedSize;
    if (!Compress(compressor, src, data.size(), out.data() + sizeof(CompressedBlobHeader), compressedSize, &writtenSize))
        return std::nullopt;

    out.resize(sizeof(CompressedBlobHeader) + writtenSize);
    return out;
}

[[nodiscard]] inline std::optional<std::vector<BYTE>> DecompressBlob(std::span<const BYTE> data, size_t maxOutputSize = (std::numeric_limits<size_t>::max)()) {
    if (data.size() < sizeof(CompressedBlobHeader)) return std::nullopt;

    CompressedBlobHeader header{};
    std::memcpy(&header, data.data(), sizeof(header));
    if (std::memcmp(header.magic, kCompressedBlobMagic, sizeof(kCompressedBlobMagic)) != 0) return std::nullopt;
    if (header.originalSize == 0 || header.originalSize > maxOutputSize || header.originalSize > (std::numeric_limits<size_t>::max)()) return std::nullopt;

    DECOMPRESSOR_HANDLE decompressor = nullptr;
    if (!CreateDecompressor(COMPRESS_ALGORITHM_XPRESS_HUFF, nullptr, &decompressor)) return std::nullopt;
    detail::ScopeExit close_decompressor{ [&] { CloseDecompressor(decompressor); } };

    std::vector<BYTE> out;
    try {
        out.resize(static_cast<size_t>(header.originalSize));
    } catch (const std::bad_alloc&) {
        return std::nullopt;
    } catch (const std::length_error&) {
        return std::nullopt;
    }

    size_t writtenSize = out.size();
    const auto payload = data.subspan(sizeof(CompressedBlobHeader));
    if (!Decompress(decompressor, const_cast<BYTE*>(payload.data()), payload.size(), out.data(), out.size(), &writtenSize) || writtenSize != out.size())
        return std::nullopt;

    return out;
}

[[nodiscard]] inline std::string EncodeCompressedStatePayload(std::string_view rawPrefix, std::string_view compressedPrefix, const BYTE* data, size_t len, bool enableCompression = true) {
    if (!data || len == 0) return {};
    const std::span<const BYTE> src(data, len);

    if (enableCompression) {
        if (const auto compressed = CompressBlob(src); compressed && compressed->size() < len) {
            std::string result(compressedPrefix);
            result += Base64Encode(*compressed);
            return result;
        }
    }

    std::string result(rawPrefix);
    result += Base64Encode(src);
    return result;
}

[[nodiscard]] inline bool DecodeStatePayload(std::string_view encodedState, std::string_view rawPrefix, std::string_view compressedPrefix, std::vector<BYTE>& decodedPayload, size_t maxDecodedSize = (std::numeric_limits<size_t>::max)()) {
    decodedPayload.clear();

    if (encodedState.starts_with(rawPrefix)) {
        auto payload = Base64Decode(encodedState.substr(rawPrefix.size()));
        if (!payload || payload->empty()) return false;
        decodedPayload = std::move(*payload);
        return true;
    }

    if (encodedState.starts_with(compressedPrefix)) {
        const auto compressed = Base64Decode(encodedState.substr(compressedPrefix.size()));
        if (!compressed || compressed->empty()) return false;
        auto payload = DecompressBlob(*compressed, maxDecodedSize);
        if (!payload) return false;
        decodedPayload = std::move(*payload);
        return true;
    }

    return false;
}

[[nodiscard]] inline std::wstring PointerToWide(const void* pointer) {
    return std::format(L"0x{:0{}x}", std::bit_cast<uintptr_t>(pointer), sizeof(void*) * 2);
}

template <class CharT>
[[nodiscard]] constexpr std::basic_string<CharT> ReplaceAll(std::basic_string_view<CharT> src, std::basic_string_view<CharT> pattern, std::basic_string_view<CharT> replacement) {
    if (pattern.empty()) return std::basic_string<CharT>(src);

    std::basic_string<CharT> out;
    out.reserve(src.size());
    size_t pos = 0;
    for (;;) {
        const size_t hit = src.find(pattern, pos);
        if (hit == std::basic_string_view<CharT>::npos) {
            out.append(src.substr(pos));
            return out;
        }
        out.append(src.substr(pos, hit - pos));
        out.append(replacement);
        pos = hit + pattern.size();
    }
}

[[nodiscard]] constexpr std::wstring ReplaceAll(std::wstring_view src, std::wstring_view pattern, std::wstring_view replacement) {
    return ReplaceAll<wchar_t>(src, pattern, replacement);
}

} // namespace StringUtils
