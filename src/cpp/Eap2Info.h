#pragma once
#include "Eap2Version.h"

#include <cstdint>
#include <format>
#include <string>
#include <windows.h>

struct Version {
    uint16_t major = 0;
    uint16_t minor = 0;
    uint16_t patch = 0;
    uint16_t letter = 0;

    constexpr auto to_tuple() const {
        return std::tie(major, minor, patch, letter);
    }

    constexpr bool operator<(const Version& other) const { return to_tuple() < other.to_tuple(); }

    bool operator>(const Version& other) const { return other < *this; }

    bool operator<=(const Version& other) const { return !(*this > other); }

    bool operator>=(const Version& other) const { return !(*this < other); }

    bool operator==(const Version& other) const { return to_tuple() == other.to_tuple(); }

    constexpr uint64_t pack() const {
        return (static_cast<uint64_t>(major) << 48) |
               (static_cast<uint64_t>(minor) << 32) |
               (static_cast<uint64_t>(patch) << 16) |
               (static_cast<uint64_t>(letter));
    }

    constexpr std::string to_hex_string() const {
        return std::format("{:016x}", pack());
    }

    constexpr std::wstring to_hex_wstring() const {
        return std::format(L"{:016x}", pack());
    }

    constexpr void from_hex_string(const std::string& hex) {
        if (hex.empty()) return;
        uint64_t val = std::stoull(hex, nullptr, 16);
        major = static_cast<uint16_t>(val >> 48);
        minor = static_cast<uint16_t>(val >> 32);
        patch = static_cast<uint16_t>(val >> 16);
        letter = static_cast<uint16_t>(val & 0xFFFF);
    }

    constexpr void from_hex_wstring(const std::wstring& hex) {
        if (hex.empty()) return;
        uint64_t val = std::stoull(hex, nullptr, 16);
        major = static_cast<uint16_t>(val >> 48);
        minor = static_cast<uint16_t>(val >> 32);
        patch = static_cast<uint16_t>(val >> 16);
        letter = static_cast<uint16_t>(val & 0xFFFF);
    }
};

namespace version_detail {
constexpr uint16_t ReadDigits(std::wstring_view s, size_t& pos, wchar_t stop_char) {
    uint16_t value = 0;
    bool any_digit = false;
    while (pos < s.size() && s[pos] >= L'0' && s[pos] <= L'9') {
        value = static_cast<uint16_t>(value * 10 + (s[pos] - L'0'));
        ++pos;
        any_digit = true;
    }
    if (!any_digit)
        throw std::invalid_argument("Version: expected digit");
    if (stop_char != L'\0') {
        if (pos >= std::size(s) || s[pos] != stop_char)
            throw std::invalid_argument("Version: expected separator");
        ++pos;
    }
    return value;
}
} // namespace version_detail

constexpr auto ParseVersionStrict(std::wstring_view v) {
    if (size_t dash = v.find(L'-'); dash != std::wstring_view::npos)
        v.remove_prefix(dash + 1);
    else if (!v.empty() && v.front() == L'v')
        v.remove_prefix(1);
    Version res{};
    size_t pos = 0;
    res.major = version_detail::ReadDigits(v, pos, L'.');
    res.minor = version_detail::ReadDigits(v, pos, L'.');
    res.patch = version_detail::ReadDigits(v, pos, L'\0');
    if (pos < v.size())
        res.letter = static_cast<uint16_t>(v[pos++]);
    if (pos != v.size())
        throw std::invalid_argument("Version: trailing characters");
    return res;
}

template <std::size_t N>
struct fstr {
    wchar_t v[N]{};
    constexpr fstr() = default;

    constexpr fstr(const wchar_t (&s)[N]) { std::copy_n(s, N, v); }

    constexpr const wchar_t* c_str() const { return v; }

    constexpr std::wstring_view view() const { return { v, N - 1 }; }

    constexpr std::wstring str() const { return std::wstring(v, N - 1); }

    constexpr operator std::wstring_view() const { return view(); }

    constexpr operator std::wstring() const { return str(); }
};

template <size_t A, size_t B>
consteval fstr<A + B - 1> operator+(const fstr<A>& a, const fstr<B>& b) {
    fstr<A + B - 1> r;
    std::copy_n(a.v, A - 1, r.v);
    std::copy_n(b.v, B, r.v + (A - 1));
    return r;
}

template <fstr S>
consteval auto operator""_fs() {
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
inline constexpr auto label = filter_name_short;
inline constexpr auto filter_name_media = filter_name + L" (Media)"_fs;
inline constexpr auto tool_name = filter_name + L" "_fs + regex_tool_name;
inline constexpr auto filter_info = filter_name + L" "_fs + regex_info_name + L" "_fs + plugin_version + debug_prefix + L" by "_fs + plugin_author;
inline constexpr auto plugin_info = filter_name_short + L" Info: "_fs + vst_attribution;
inline constexpr int minimum_version = 2011700;
inline constexpr wchar_t EAP2_MW_CLASS[] = L"EAP2_MessageWindowClass";
} // namespace eap2
