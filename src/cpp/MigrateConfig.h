#pragma once
#include "Eap2Common.h"
#include "Eap2Config.h"
#include "Migrate0To1.h"

#include <array>
#include <cstdint>
#include <filesystem>
#include <format>
#include <string_view>

namespace migrate_detail {

using MigrationFn = bool (*)(const std::filesystem::path&);

inline constexpr std::array kMigrations = std::to_array<MigrationFn>({
    &Migrate0To1,
});

consteval int32_t ParseConfigVersion(std::wstring_view s) {
    int32_t v = 0;
    for (const wchar_t c : s) {
        if (c < L'0' || c > L'9') throw "config_version must be a decimal integer";
        v = v * 10 + (c - L'0');
    }
    return v;
}

inline constexpr int32_t kTargetVersion = ParseConfigVersion(eap2::config_version);
static_assert(kMigrations.size() == static_cast<size_t>(kTargetVersion), "eap2::config_version と migrate_detail::kMigrations の数が一致していません");

} // namespace migrate_detail

[[nodiscard]] inline int32_t GetConfigVersion(const std::filesystem::path& path) {
    std::array<wchar_t, 32> buf{};
    GetPrivateProfileStringW(L"Info", L"ConfigVersion", L"0", buf.data(), static_cast<DWORD>(buf.size()), path.c_str());

    int32_t version;
    if (!TryParseInt32(buf.data(), version, 0, INT32_MAX))
        return -1;

    return version;
}

inline bool MigrateConfig(const std::filesystem::path& path) {
    using migrate_detail::kMigrations;
    using migrate_detail::kTargetVersion;

    int32_t version = GetConfigVersion(path);

    if (version == kTargetVersion)
        return true;

    if (version < 0 || version > kTargetVersion) {
        DbgMessage(std::format(L"{}: {:d}\nデフォルト設定で読み込まれました。", TrText(L"設定ファイルのバージョン異常"), version), LOG_ERROR);
        return false;
    }

    for (; version < kTargetVersion; ++version) {
        if (!kMigrations[static_cast<size_t>(version)](path))
            return false;
    }

    WritePrivateProfileStringW(L"Info", L"ConfigVersion", eap2::config_version, path.c_str());
    return true;
}
