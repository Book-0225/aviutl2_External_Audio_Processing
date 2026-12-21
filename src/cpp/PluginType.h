#pragma once
#include <string_view>

enum class PluginType {
    Unknown,
    VST3,
    CLAP
};

namespace plugin_type_detail {

[[nodiscard]] constexpr wchar_t ToLowerAscii(wchar_t c) noexcept {
    return (c >= L'A' && c <= L'Z') ? static_cast<wchar_t>(c - L'A' + L'a') : c;
}

[[nodiscard]] constexpr bool EqualsIgnoreCaseAscii(std::wstring_view a, std::wstring_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (ToLowerAscii(a[i]) != ToLowerAscii(b[i])) return false;
    return true;
}

} // namespace plugin_type_detail

[[nodiscard]] constexpr PluginType GetPluginTypeFromPath(std::wstring_view path) noexcept {
    const size_t pos = path.rfind(L'.');
    if (pos == std::wstring_view::npos) return PluginType::Unknown;

    const std::wstring_view ext = path.substr(pos);
    if (plugin_type_detail::EqualsIgnoreCaseAscii(ext, L".vst3")) return PluginType::VST3;
    if (plugin_type_detail::EqualsIgnoreCaseAscii(ext, L".clap")) return PluginType::CLAP;
    return PluginType::Unknown;
}
