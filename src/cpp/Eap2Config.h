#pragma once
#include "AnalyzerColor.h"
#include "Eap2Common.h"

#include <algorithm>
#include <array>
#include <charconv>
#include <cmath>
#include <functional>
#include <ranges>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace eap2 {
inline constexpr auto config_version = L"1";
}

namespace cfg {

enum class ParseError : uint8_t {
    Empty,
    Invalid,
    OutOfRange,
};

[[nodiscard]] constexpr bool IsSpace(wchar_t c) noexcept {
    return c == L' ' || (c >= L'\t' && c <= L'\r') || c == 0x3000;
}

[[nodiscard]] constexpr std::wstring_view Trim(std::wstring_view s) noexcept {
    while (!s.empty() && IsSpace(s.front())) s.remove_prefix(1);
    while (!s.empty() && IsSpace(s.back())) s.remove_suffix(1);
    return s;
}

namespace detail {

[[nodiscard]] constexpr wchar_t ToLowerAscii(wchar_t c) noexcept {
    return (c >= L'A' && c <= L'Z') ? static_cast<wchar_t>(c - L'A' + L'a') : c;
}

[[nodiscard]] constexpr bool EqualsIgnoreCase(std::wstring_view a, std::wstring_view b) noexcept {
    if (a.size() != b.size()) return false;
    for (size_t i = 0; i < a.size(); ++i)
        if (ToLowerAscii(a[i]) != ToLowerAscii(b[i])) return false;
    return true;
}

[[nodiscard]] inline std::optional<std::string> ToAscii(std::wstring_view s) {
    if (s.size() > 1 && s.front() == L'+' && s[1] != L'+' && s[1] != L'-') s.remove_prefix(1);
    std::string out;
    out.reserve(s.size());
    for (const wchar_t c : s) {
        if (c <= 0 || c > 127) return std::nullopt;
        out.push_back(static_cast<char>(c));
    }
    return out;
}

} // namespace detail

[[nodiscard]] constexpr std::optional<bool> ParseBool(std::wstring_view raw) noexcept {
    const std::wstring_view s = Trim(raw);
    constexpr std::array<std::wstring_view, 4> truthy{ L"1", L"true", L"on", L"yes" };
    constexpr std::array<std::wstring_view, 4> falsy{ L"0", L"false", L"off", L"no" };
    for (const auto t : truthy)
        if (detail::EqualsIgnoreCase(s, t)) return true;
    for (const auto f : falsy)
        if (detail::EqualsIgnoreCase(s, f)) return false;
    return std::nullopt;
}

[[nodiscard]] inline std::expected<int32_t, ParseError> ParseInt32(std::wstring_view raw, int32_t minValue = (std::numeric_limits<int32_t>::min)(), int32_t maxValue = (std::numeric_limits<int32_t>::max)()) {
    const std::wstring_view t = Trim(raw);
    if (t.empty()) return std::unexpected(ParseError::Empty);
    const auto ascii = detail::ToAscii(t);
    if (!ascii) return std::unexpected(ParseError::Invalid);

    int64_t value = 0;
    const char* const first = ascii->data();
    const char* const last = first + ascii->size();
    const auto [ptr, ec] = std::from_chars(first, last, value, 10);
    if (ec == std::errc::result_out_of_range) return std::unexpected(ParseError::OutOfRange);
    if (ec != std::errc{} || ptr != last) return std::unexpected(ParseError::Invalid);
    if (value < minValue || value > maxValue) return std::unexpected(ParseError::OutOfRange);
    return static_cast<int32_t>(value);
}

[[nodiscard]] inline std::expected<double, ParseError> ParseDouble(std::wstring_view raw, double minValue = std::numeric_limits<double>::lowest(), double maxValue = (std::numeric_limits<double>::max)()) {
    const std::wstring_view t = Trim(raw);
    if (t.empty()) return std::unexpected(ParseError::Empty);
    const auto ascii = detail::ToAscii(t);
    if (!ascii) return std::unexpected(ParseError::Invalid);

    double value = 0.0;
    const char* const first = ascii->data();
    const char* const last = first + ascii->size();
    for (const char c : *ascii)
        if (!((c >= '0' && c <= '9') || c == '+' || c == '-' || c == '.' || c == 'e' || c == 'E')) return std::unexpected(ParseError::Invalid);
    char* end = nullptr;
    errno = 0;
    value = std::strtod(first, &end);
    if (errno == ERANGE) return std::unexpected(ParseError::OutOfRange);
    if (end != last || !std::isfinite(value)) return std::unexpected(ParseError::Invalid);
    if (value < minValue || value > maxValue) return std::unexpected(ParseError::OutOfRange);
    return value;
}

template <class T>
concept ConfigValue = std::same_as<T, bool> || std::same_as<T, int32_t> || std::same_as<T, double> || std::same_as<T, std::wstring> || std::same_as<T, Version>;

template <ConfigValue T>
[[nodiscard]] std::optional<T> ParseValue(std::wstring_view s) {
    if constexpr (std::same_as<T, bool>) {
        return ParseBool(s);
    } else if constexpr (std::same_as<T, int32_t>) {
        if (const auto v = ParseInt32(s)) return *v;
        return std::nullopt;
    } else if constexpr (std::same_as<T, double>) {
        if (const auto v = ParseDouble(s)) return *v;
        return std::nullopt;
    } else if constexpr (std::same_as<T, std::wstring>) {
        return std::wstring(s);
    } else {
        if (Trim(s).empty()) return Version{};
        return Version::from_hex(Trim(s));
    }
}

template <ConfigValue T>
[[nodiscard]] std::wstring FormatValue(const T& v) {
    if constexpr (std::same_as<T, bool>) return v ? L"1" : L"0";
    else if constexpr (std::same_as<T, std::wstring>) return v;
    else if constexpr (std::same_as<T, Version>) return v.to_hex_wstring();
    else return std::format(L"{}", v);
}

} // namespace cfg

[[nodiscard]] inline std::wstring TrimCopy(std::wstring_view s) {
    return std::wstring(cfg::Trim(s));
}

inline bool TryParseBool(std::wstring_view raw, bool& out) {
    const auto v = cfg::ParseBool(raw);
    if (v) out = *v;
    return v.has_value();
}

inline bool TryParseInt32(std::wstring_view raw, int32_t& out, int32_t minValue, int32_t maxValue) {
    const auto v = cfg::ParseInt32(raw, minValue, maxValue);
    if (v) out = *v;
    return v.has_value();
}

inline bool TryParseDouble(std::wstring_view raw, double& out, double minValue, double maxValue) {
    const auto v = cfg::ParseDouble(raw, minValue, maxValue);
    if (v) out = *v;
    return v.has_value();
}

struct ConfigEntry {
    std::wstring key;
    std::wstring defaultValue;
    bool reload;
    std::function<bool(const std::wstring&)> load;
    std::function<std::wstring()> save;

    template <cfg::ConfigValue T>
    static ConfigEntry Create(std::wstring key, std::wstring def, T* target, bool canReload) {
        return ConfigEntry{
            std::move(key), std::move(def), canReload,
            [target](const std::wstring& s) {
                auto value = cfg::ParseValue<T>(s);
                if (!value) return false;
                *target = std::move(*value);
                return true;
            },
            [target]() { return cfg::FormatValue(*target); }
        };
    }
};

struct BreakingChangeEntry {
    Version version;
    std::wstring_view message;
};

inline constexpr std::array kBreakingChanges = std::to_array<BreakingChangeEntry>({ { L"0.0.37"_ver, L"VST関連の機能を多数変更\nパラメータリストの廃止\nGUIの表示非表示をボタンに変更\nパラメータ紐づけ設定の大幅変更\n全体適用チェックボックスの廃止" },
                                                                                    { L"0.0.41"_ver, L"スペクトルゲートの本実装による挙動の変化" } });
static_assert(std::ranges::is_sorted(kBreakingChanges, {}, &BreakingChangeEntry::version), "kBreakingChanges は version の昇順で並べること");

[[nodiscard]] inline std::span<const BreakingChangeEntry> GetBreakingChanges() noexcept {
    return kBreakingChanges;
}

struct ConfigInfo {
    std::wstring categoryName = L"Info";
    std::wstring version;
    std::wstring version_data;
    int32_t config_version = -1;
    Version acked_breaking_version;

    std::vector<ConfigEntry> getEntries() {
        return {
            ConfigEntry::Create(L"Version", eap2::plugin_version, &version, false),
            ConfigEntry::Create(L"VersionData", eap2::current_version.to_hex_wstring(), &version_data, false),
            ConfigEntry::Create(L"ConfigVersion", eap2::config_version, &config_version, false),
            ConfigEntry::Create(L"AckedBreakingVersion", L"0000000000000000", &acked_breaking_version, false)
        };
    }
};

struct GeneralConfig {
    std::wstring categoryName = L"General";
    bool auto_rename_disable = false;
    bool enable_experimental = false;
    bool compress_plugin_state = true;
    bool notify_save_warn = false;
    bool disable_dropin = false;
    bool disable_breaking_change_notices = false;

    std::vector<ConfigEntry> getEntries() {
        return {
            ConfigEntry::Create(L"AutoRenameDisable", L"1", &auto_rename_disable, true),
            ConfigEntry::Create(L"EnableExperimental", L"0", &enable_experimental, false),
            ConfigEntry::Create(L"CompressPluginState", L"1", &compress_plugin_state, true),
            ConfigEntry::Create(L"NotifySaveWarn", L"0", &notify_save_warn, true),
            ConfigEntry::Create(L"DisableDropin", L"0", &disable_dropin, false),
            ConfigEntry::Create(L"DisableBreakingChangeNotices", L"0", &disable_breaking_change_notices, false)
        };
    }
};

struct ModuleConfig {
    std::wstring categoryName = L"Module";
    bool all_tool_disable = false;
    bool host_disable = false;
    bool chain_tool_disable = false;
    bool host_filter_disable = false;
    bool host_media_disable = false;
    bool auto_wah_disable = false;
    bool chain_comp_disable = false;
    bool chain_dynamic_eq_disable = false;
    bool chain_filter_disable = false;
    bool chain_gate_disable = false;
    bool chain_send_disable = false;
    bool deesser_disable = false;
    bool distortion_disable = false;
    bool dynamics_disable = false;
    bool eq_disable = false;
    bool generator_disable = false;
    bool maximizer_disable = false;
    bool modulation_disable = false;
    bool notes_send_disable = false;
    bool phaser_disable = false;
    bool pitch_shift_disable = false;
    bool reverb_disable = false;
    bool spatial_disable = false;
    bool spectral_gate_disable = false;
    bool stereo_disable = false;
    bool utility_disable = false;
    bool midi_gen_disable = false;
    bool convolution_reverb_disable = false;
    bool analyzer_disable = false;

    std::vector<ConfigEntry> getEntries() {
        return {
            ConfigEntry::Create(L"AllToolDisable", L"0", &all_tool_disable, false),
            ConfigEntry::Create(L"HostDisable", L"0", &host_disable, false),
            ConfigEntry::Create(L"ChainToolDisable", L"0", &chain_tool_disable, false),
            ConfigEntry::Create(L"HostFilterDisable", L"0", &host_filter_disable, false),
            ConfigEntry::Create(L"HostMediaDisable", L"0", &host_media_disable, false),
            ConfigEntry::Create(L"AutoWahDisable", L"0", &auto_wah_disable, false),
            ConfigEntry::Create(L"ChainCompDisable", L"0", &chain_comp_disable, false),
            ConfigEntry::Create(L"ChainDynamicEQDisable", L"0", &chain_dynamic_eq_disable, false),
            ConfigEntry::Create(L"ChainFilterDisable", L"0", &chain_filter_disable, false),
            ConfigEntry::Create(L"ChainGateDisable", L"0", &chain_gate_disable, false),
            ConfigEntry::Create(L"ChainSendDisable", L"0", &chain_send_disable, false),
            ConfigEntry::Create(L"DeEsserDisable", L"0", &deesser_disable, false),
            ConfigEntry::Create(L"DistortionDisable", L"0", &distortion_disable, false),
            ConfigEntry::Create(L"DynamicsDisable", L"0", &dynamics_disable, false),
            ConfigEntry::Create(L"EQDisable", L"0", &eq_disable, false),
            ConfigEntry::Create(L"GeneratorDisable", L"0", &generator_disable, false),
            ConfigEntry::Create(L"MaximizerDisable", L"0", &maximizer_disable, false),
            ConfigEntry::Create(L"ModulationDisable", L"0", &modulation_disable, false),
            ConfigEntry::Create(L"NotesSendDisable", L"0", &notes_send_disable, false),
            ConfigEntry::Create(L"PhaserDisable", L"0", &phaser_disable, false),
            ConfigEntry::Create(L"PitchShiftDisable", L"0", &pitch_shift_disable, false),
            ConfigEntry::Create(L"ReverbDisable", L"0", &reverb_disable, false),
            ConfigEntry::Create(L"SpatialDisable", L"0", &spatial_disable, false),
            ConfigEntry::Create(L"SpectralGateDisable", L"0", &spectral_gate_disable, false),
            ConfigEntry::Create(L"StereoDisable", L"0", &stereo_disable, false),
            ConfigEntry::Create(L"UtilityDisable", L"0", &utility_disable, false),
            ConfigEntry::Create(L"MIDIGeneratorDisable", L"0", &midi_gen_disable, false),
            ConfigEntry::Create(L"ConvolutionReverbDisable", L"0", &convolution_reverb_disable, false),
            ConfigEntry::Create(L"AnalyzerDisable", L"0", &analyzer_disable, false)
        };
    }
};

struct CompatConfig {
    std::wstring categoryName = L"Compat";
    bool use_new_reverb = false;
    bool use_new_generator = false;
    bool check_save_scene = true;
    bool disable_compatibility_issue_notify = false;

    std::vector<ConfigEntry> getEntries() {
        return {
            ConfigEntry::Create(L"UseNewReverb", L"0", &use_new_reverb, false),
            ConfigEntry::Create(L"UseNewGenerator", L"0", &use_new_generator, false),
            ConfigEntry::Create(L"CheckSaveScene", L"1", &check_save_scene, true),
            ConfigEntry::Create(L"DisableCompatibilityIssueNotify", L"0", &disable_compatibility_issue_notify, false)
        };
    }
};

struct VstConfig {
    std::wstring categoryName = L"VST";
    bool forceResize = false;
    bool host_param_ex = false;

    std::vector<ConfigEntry> getEntries() {
        return {
            ConfigEntry::Create(L"ForceResize", L"0", &forceResize, true),
            ConfigEntry::Create(L"HostAdditionalParameters", L"0", &host_param_ex, false)
        };
    }
};

struct AnalyzerConfig {
    std::wstring categoryName = L"Analyzer";
    double target_lufs = -14.0;                                         // 目標 Integrated LUFS
    double target_peak = -1.0;                                          // 目標 True Peak [dBTP]
    double sil_db = -60.0;                                              // 無音判定しきい値 [dBFS]
    double sil_min_s = 0.5;                                             // 無音最短継続 [秒]
    double lufs_tol = 1.0;                                              // PASS 判定の許容幅 [LU] (±)
    double lufs_fail = 2.0;                                             // LUFS FAIL判定条件(target + lufs_fail < lufs)
    double lufs_warn = 8.0;                                             // LUFS WARN判定条件(target - lufs_warn >= lufs)
    double peak_fail = 1.0;                                             // TP FAIL判定条件(target + peak_fail < peak)
    int32_t batch_size = 512;                                           // 処理サイズ(大きいほど処理が高速だがUI反映が遅れる)
    bool auto_check = true;                                             // ジャンプした問題箇所に自動でチェックをつける
    bool fuzzy_match_issues = true;                                     // 問題箇所の再測定時に曖昧一致を利用する
    int32_t fuzzy_match_dist = 30;                                      // 上記機能で利用する許容範囲を設定する
    bool use_obj_param = true;                                          // オブジェクトパラメータからの推定を実行する
    bool use_host_color = false;                                        // ホストの style.conf の配色を参照する
    int32_t font_L = 24;                                                // 大きい文字のフォントサイズ(1未満でstyle.confのControlフォントサイズ*1.5)
    int32_t font_S = 16;                                                // 小さい文字のフォントサイズ(1未満でstyle.confのControlフォントサイズ)
    std::array<std::wstring, AnalyzerColorId::AC_COUNT> color_override; // 配色を個別で上書きする

    std::vector<ConfigEntry> getEntries() {
        std::vector<ConfigEntry> v = {
            ConfigEntry::Create(L"TargetLUFS", L"-14.0", &target_lufs, true),
            ConfigEntry::Create(L"TargetPeak", L"-1.0", &target_peak, true),
            ConfigEntry::Create(L"Silentdb", L"-60.0", &sil_db, true),
            ConfigEntry::Create(L"SilentMinSec", L"0.5", &sil_min_s, true),
            ConfigEntry::Create(L"LUFSTolerance", L"1.0", &lufs_tol, true),
            ConfigEntry::Create(L"LUFSFAIL", L"2.0", &lufs_fail, false),
            ConfigEntry::Create(L"LUFSWARN", L"8.0", &lufs_warn, false),
            ConfigEntry::Create(L"PEAKFAIL", L"1.0", &peak_fail, false),
            ConfigEntry::Create(L"BatchSize", L"512", &batch_size, false),
            ConfigEntry::Create(L"AutoCheck", L"1", &auto_check, true),
            ConfigEntry::Create(L"FuzzyMatchIssues", L"1", &fuzzy_match_issues, true),
            ConfigEntry::Create(L"FuzzyMatchDist", L"30", &fuzzy_match_dist, true),
            ConfigEntry::Create(L"UseObjectParam", L"1", &use_obj_param, true),
            ConfigEntry::Create(L"FontL", L"24", &font_L, false),
            ConfigEntry::Create(L"FontS", L"16", &font_S, false),
            ConfigEntry::Create(L"UseHostColor", L"0", &use_host_color, false)
        };
        for (size_t i = 0; i < kAnalyzerColorSlots.size(); ++i)
            v.push_back(ConfigEntry::Create(kAnalyzerColorSlots[i].cfg_key, L"", &color_override[i], false));
        return v;
    }
};

struct ExperimentalConfig {
    std::wstring categoryName = L"Experimental";

    std::vector<ConfigEntry> getEntries() {
        return {};
    }
};

struct AppSettings {
    ConfigInfo info;
    GeneralConfig general;
    ModuleConfig module;
    CompatConfig compat;
    VstConfig vst;
    AnalyzerConfig analyzer;
    ExperimentalConfig exp;
};

extern AppSettings settings;
