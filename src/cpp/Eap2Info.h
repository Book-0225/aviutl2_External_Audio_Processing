#pragma once
#include "Eap2Version.h"

#include <algorithm>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <stdexcept>
#include <string>
#include <string_view>

struct Version {
    uint16_t major = 0;
    uint16_t minor = 0;
    uint16_t patch = 0;
    uint16_t letter = 0;

    [[nodiscard]] constexpr auto operator<=>(const Version&) const = default;

    [[nodiscard]] constexpr uint64_t pack() const noexcept {
        return (static_cast<uint64_t>(major) << 48) |
               (static_cast<uint64_t>(minor) << 32) |
               (static_cast<uint64_t>(patch) << 16) |
               (static_cast<uint64_t>(letter));
    }

    [[nodiscard]] static constexpr Version from_packed(uint64_t v) noexcept {
        return Version{
            static_cast<uint16_t>(v >> 48),
            static_cast<uint16_t>(v >> 32),
            static_cast<uint16_t>(v >> 16),
            static_cast<uint16_t>(v & 0xFFFF),
        };
    }

    template <class CharT>
    [[nodiscard]] constexpr std::basic_string<CharT> to_hex() const {
        constexpr std::string_view digits = "0123456789abcdef";
        std::basic_string<CharT> s(16, static_cast<CharT>('0'));
        uint64_t v = pack();
        for (int32_t i = 15; i >= 0; --i, v >>= 4)
            s[static_cast<size_t>(i)] = static_cast<CharT>(digits[v & 0xF]);
        return s;
    }

    template <class CharT>
    [[nodiscard]] static constexpr std::optional<Version> from_hex(std::basic_string_view<CharT> hex) noexcept {
        if (hex.empty() || hex.size() > 16) return std::nullopt;
        uint64_t v = 0;
        for (const CharT ch : hex) {
            const auto c = static_cast<char32_t>(ch);
            uint64_t d = 0;
            if (c >= U'0' && c <= U'9') d = c - U'0';
            else if (c >= U'a' && c <= U'f') d = c - U'a' + 10;
            else if (c >= U'A' && c <= U'F') d = c - U'A' + 10;
            else return std::nullopt;
            v = (v << 4) | d;
        }
        return from_packed(v);
    }

    [[nodiscard]] constexpr std::string to_hex_string() const { return to_hex<char>(); }

    [[nodiscard]] constexpr std::wstring to_hex_wstring() const { return to_hex<wchar_t>(); }

    constexpr void from_hex_string(const std::string& hex) noexcept {
        if (const auto v = from_hex(std::string_view{ hex })) *this = *v;
    }

    constexpr void from_hex_wstring(const std::wstring& hex) noexcept {
        if (const auto v = from_hex(std::wstring_view{ hex })) *this = *v;
    }
};

enum class VersionParseError : uint8_t {
    ExpectedDigit,
    ExpectedSeparator,
    Overflow,
    TrailingCharacters,
};

[[nodiscard]] constexpr std::string_view to_string(VersionParseError e) noexcept {
    switch (e) {
        case VersionParseError::ExpectedDigit:
            return "Version: expected digit";
        case VersionParseError::ExpectedSeparator:
            return "Version: expected separator";
        case VersionParseError::Overflow:
            return "Version: number out of range";
        case VersionParseError::TrailingCharacters:
            return "Version: trailing characters";
    }
    return "Version: unknown error";
}

namespace version_detail {

[[nodiscard]] constexpr std::optional<VersionParseError> ReadField(std::wstring_view s, size_t& pos, uint16_t& out, bool needSeparator) noexcept {
    uint32_t value = 0;
    bool any_digit = false;
    for (; pos < s.size() && s[pos] >= L'0' && s[pos] <= L'9'; ++pos) {
        value = value * 10 + static_cast<uint32_t>(s[pos] - L'0');
        if (value > 0xFFFF) return VersionParseError::Overflow;
        any_digit = true;
    }
    if (!any_digit) return VersionParseError::ExpectedDigit;
    out = static_cast<uint16_t>(value);

    if (needSeparator) {
        if (pos >= s.size() || s[pos] != L'.') return VersionParseError::ExpectedSeparator;
        ++pos;
    }
    return std::nullopt;
}
} // namespace version_detail

[[nodiscard]] constexpr std::expected<Version, VersionParseError> TryParseVersion(std::wstring_view v) noexcept {
    if (const size_t dash = v.find(L'-'); dash != std::wstring_view::npos)
        v.remove_prefix(dash + 1);
    else if (!v.empty() && v.front() == L'v')
        v.remove_prefix(1);
    Version res{};
    size_t pos = 0;
    if (auto e = version_detail::ReadField(v, pos, res.major, true)) return std::unexpected(*e);
    if (auto e = version_detail::ReadField(v, pos, res.minor, true)) return std::unexpected(*e);
    if (auto e = version_detail::ReadField(v, pos, res.patch, false)) return std::unexpected(*e);
    if (pos < v.size()) res.letter = static_cast<uint16_t>(v[pos++]);
    if (pos != v.size()) return std::unexpected(VersionParseError::TrailingCharacters);
    return res;
}

[[nodiscard]] constexpr Version ParseVersionStrict(std::wstring_view v) {
    const auto r = TryParseVersion(v);
    if (!r) throw std::invalid_argument(std::string(to_string(r.error())));
    return *r;
}

[[nodiscard]] consteval Version operator""_ver(const wchar_t* s, size_t n) {
    return ParseVersionStrict(std::wstring_view{ s, n });
}

template <size_t N>
struct fstr {
    wchar_t v[N]{};
    constexpr fstr() = default;

    constexpr fstr(const wchar_t (&s)[N]) { std::copy_n(s, N, v); }

    [[nodiscard]] constexpr const wchar_t* c_str() const noexcept { return v; }

    [[nodiscard]] constexpr std::wstring_view view() const noexcept { return { v, N - 1 }; }

    [[nodiscard]] constexpr std::wstring str() const { return std::wstring(v, N - 1); }

    constexpr operator std::wstring_view() const noexcept { return view(); }

    constexpr operator std::wstring() const { return str(); }

    template <size_t M>
    [[nodiscard]] friend constexpr bool operator==(const fstr& a, const fstr<M>& b) noexcept { return a.view() == b.view(); }
};

template <size_t A, size_t B>
[[nodiscard]] consteval fstr<A + B - 1> operator+(const fstr<A>& a, const fstr<B>& b) {
    fstr<A + B - 1> r;
    std::copy_n(a.v, A - 1, r.v);
    std::copy_n(b.v, B, r.v + (A - 1));
    return r;
}

template <fstr S>
[[nodiscard]] consteval auto operator""_fs() {
    return S;
}

namespace eap2 {
inline constexpr auto vst_attribution = L"VST is a registered trademark of Steinberg Media Technologies GmbH."_fs;
#ifdef _DEBUG
inline constexpr auto debug_prefix = L"-dev"_fs;
#else
inline constexpr auto debug_prefix = L""_fs;
#endif
inline constexpr auto plugin_author = L"BOOK25"_fs;
inline constexpr auto filter_name = L"External Audio Processing 2"_fs;
inline constexpr auto filter_name_short = L"EAP2"_fs;
inline constexpr auto regex_info_name = L"filter_name"_fs;
inline constexpr auto regex_tool_name = L"tool_name"_fs;
inline constexpr auto plugin_version = fstr(PLUGIN_VERSION);
inline constexpr Version current_version = ParseVersionStrict(plugin_version.view());
inline constexpr auto label = filter_name_short;
inline constexpr auto filter_name_media = filter_name + L" (Media)"_fs;
inline constexpr auto tool_name = filter_name + L" "_fs + regex_tool_name;
inline constexpr auto filter_info = filter_name + L" "_fs + regex_info_name + L" "_fs + plugin_version + debug_prefix + L" by "_fs + plugin_author;
inline constexpr auto plugin_info = filter_name_short + L" Info: "_fs + vst_attribution;
inline constexpr int32_t minimum_version = 2012300;
inline constexpr wchar_t EAP2_MW_CLASS[] = L"EAP2_MessageWindowClass";
} // namespace eap2
