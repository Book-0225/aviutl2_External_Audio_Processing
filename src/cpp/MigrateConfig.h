#pragma once
#include "Eap2Common.h"
#include "Eap2Config.h"
#include "Migrate0To1.h"

int32_t GetConfigVersion(const std::filesystem::path& path) {
    wchar_t buf[32];
    GetPrivateProfileStringW(L"Info", L"ConfigVersion", L"0", buf, _countof(buf), path.c_str());

    int32_t version;
    if (!TryParseInt32(buf, version, 0, INT32_MAX))
        return -1;

    return version;
}

inline bool MigrateConfig(const std::filesystem::path& path) {
    int32_t version = GetConfigVersion(path);

    if (version == _wtoi(eap2::config_version))
        return true;

    if (version < 0 || version > _wtoi(eap2::config_version)) {
        DbgMessage(std::format(L"{}: {:d}\nデフォルト設定で読み込まれました。", TrText(L"設定ファイルのバージョン異常"), version), LOG_ERROR);
        return false;
    }

    while (version < _wtoi(eap2::config_version)) {
        switch (version) {
            case 0:
                if (!Migrate0To1(path))
                    return false;
                ++version;
                break;

            default:
                return false;
        }
    }

    WritePrivateProfileStringW(L"Info", L"ConfigVersion", eap2::config_version, path.c_str());
    return true;
}
