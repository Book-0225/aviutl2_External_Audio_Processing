#pragma once

// clang-format off
#include <windows.h>
#include <cstdint>
// clang-format on
#include "Eap2Info.h"
#include "cache2.h"
#include "config2.h"
#include "filter2.h"
#include "logger2.h"
#include "module2.h"
#include "plugin2.h"

#include <filesystem>
#include <functional>
#include <map>
#include <mutex>
#include <optional>
#include <regex>
#include <string>
#include <string_view>
#include <tuple>
#include <unordered_set>
#include <vector>

inline constexpr std::wstring& cached_regex_replace(std::wstring_view src, std::wstring_view pattern, std::wstring_view replacement) {
    using Key = std::tuple<std::wstring, std::wstring, std::wstring>;
    static std::mutex mtx;
    static std::map<Key, std::wstring> cache;
    Key key{ std::wstring(src), std::wstring(pattern), std::wstring(replacement) };
    std::lock_guard lock(mtx);
    if (auto it = cache.find(key); it != cache.end())
        return it->second;
    std::wstring out = std::regex_replace(std::wstring(src), std::wregex(std::wstring(pattern)), std::wstring(replacement));
    return cache.emplace(std::move(key), std::move(out)).first->second;
}

inline const wchar_t* gen_tool_name(std::wstring_view name) {
    return cached_regex_replace(eap2::tool_name, eap2::regex_tool_name, name).c_str();
}

inline const wchar_t* gen_filter_info(std::wstring_view name) {
    return cached_regex_replace(eap2::filter_info, eap2::regex_info_name, name).c_str();
}

extern HINSTANCE g_hinstance;
extern LOG_HANDLE* g_log_handle;
extern EDIT_HANDLE* g_edit_handle;
extern CONFIG_HANDLE* g_config_handle;
extern CACHE_HANDLE* g_cache_handle;
extern HWND g_host_hwnd;

enum LOG_TYPE : uint8_t {
    LOG_NONE,
    LOG_VERBOSE,
    LOG_INFO,
    LOG_WARN,
    LOG_ERROR
};

inline constexpr void DbgPrint(const std::wstring& message, std::optional<LOG_TYPE> log_type = std::nullopt) {
#ifdef _DEBUG
    std::wstring debug_string_type = L"";
    switch (log_type.value_or(LOG_INFO)) {
        case LOG_NONE:
            debug_string_type = L"[Log] ";
            break;
        case LOG_VERBOSE:
            debug_string_type = L"[Verbose] ";
            break;
        case LOG_INFO:
            debug_string_type = L"[Info] ";
            break;
        case LOG_WARN:
            debug_string_type = L"[Warn] ";
            break;
        case LOG_ERROR:
            debug_string_type = L"[Error] ";
            break;
        default:
            debug_string_type = L"[Info] ";
            break;
    }
    OutputDebugString((L"[External Audio Processing 2] " + debug_string_type + message).c_str());
#endif
    switch (log_type.value_or(LOG_INFO)) {
        case LOG_NONE:
            g_log_handle->log(g_log_handle, message.c_str());
            break;
        case LOG_VERBOSE:
            g_log_handle->verbose(g_log_handle, message.c_str());
            break;
        case LOG_INFO:
            g_log_handle->info(g_log_handle, message.c_str());
            break;
        case LOG_WARN:
            g_log_handle->warn(g_log_handle, message.c_str());
            break;
        case LOG_ERROR:
            g_log_handle->error(g_log_handle, message.c_str());
            break;
        default:
            g_log_handle->info(g_log_handle, message.c_str());
            break;
    }
}

inline constexpr bool DbgMessage(const std::wstring& lpText, std::optional<LOG_TYPE> log_type = std::nullopt) {
    std::wstring lpCaption = L"EAP2";
    UINT uType = MB_OK;
    LOG_TYPE type = log_type.value_or(LOG_INFO);
    switch (type) {
        case LOG_NONE:
        case LOG_VERBOSE:
            break;
        case LOG_INFO:
            lpCaption += L" Info";
            uType |= MB_ICONINFORMATION;
            break;
        case LOG_WARN:
            lpCaption += L" Warn";
            uType |= MB_ICONWARNING;
            break;
        case LOG_ERROR:
            lpCaption += L" Error";
            uType |= MB_ICONERROR;
            break;
        default:
            break;
    }
    DbgPrint(lpText, type);
    bool res = MessageBoxW(nullptr, lpText.c_str(), lpCaption.c_str(), uType);
    return res;
}

inline LPCWSTR TrText(LPCWSTR text) {
    if (!text || !g_config_handle || !g_config_handle->translate)
        return text;
    LPCWSTR translated = g_config_handle->translate(g_config_handle, text);
    return translated ? translated : text;
}

inline LPCWSTR TrTextPersist(LPCWSTR text) {
    if (!text)
        return nullptr;
    static std::mutex mtx;
    static std::unordered_set<std::wstring> pool;
    LPCWSTR translated = TrText(text);
    std::lock_guard<std::mutex> lock(mtx);
    return pool.emplace(translated ? translated : text).first->c_str();
}

inline constexpr Version parseVersion(std::wstring_view v) {
    try {
        return ParseVersionStrict(v);
    } catch (...) {
        DbgPrint(TrText(L"バージョンの解析に失敗しました。"), LOG_ERROR);
        return Version{};
    }
}

inline std::filesystem::path GetDllPath() {
    HMODULE hModule = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, reinterpret_cast<LPCWSTR>(&GetDllPath), &hModule);
    wchar_t path[MAX_PATH];
    GetModuleFileNameW(hModule, path, MAX_PATH);
    std::filesystem::path dllPath(path);
    return dllPath;
}

static constexpr auto TYPE_AUDIO_FILTER_OBJECT = FILTER_PLUGIN_TABLE::FLAG_AUDIO | FILTER_PLUGIN_TABLE::FLAG_FILTER;
static constexpr auto TYPE_VIDEO_MEDIA = FILTER_PLUGIN_TABLE::FLAG_VIDEO | FILTER_PLUGIN_TABLE::FLAG_INPUT;
static constexpr auto TYPE_AUDIO_MEDIA = FILTER_PLUGIN_TABLE::FLAG_AUDIO | FILTER_PLUGIN_TABLE::FLAG_INPUT;

extern std::mutex g_task_queue_mutex;
extern std::vector<std::function<void()>> g_main_thread_tasks;

extern FILTER_PLUGIN_TABLE filter_plugin_table_host;
extern FILTER_PLUGIN_TABLE filter_plugin_table_host_media;
extern FILTER_PLUGIN_TABLE filter_plugin_table_host_param_ex;
extern FILTER_PLUGIN_TABLE filter_plugin_table_host_media_param_ex;
extern FILTER_PLUGIN_TABLE filter_plugin_table_utility;
extern FILTER_PLUGIN_TABLE filter_plugin_table_eq;
extern FILTER_PLUGIN_TABLE filter_plugin_table_stereo;
extern FILTER_PLUGIN_TABLE filter_plugin_table_dynamics;
extern FILTER_PLUGIN_TABLE filter_plugin_table_spatial;
extern FILTER_PLUGIN_TABLE filter_plugin_table_modulation;
extern FILTER_PLUGIN_TABLE filter_plugin_table_distortion;
extern FILTER_PLUGIN_TABLE filter_plugin_table_maximizer;
extern FILTER_PLUGIN_TABLE filter_plugin_table_chain_send;
extern FILTER_PLUGIN_TABLE filter_plugin_table_chain_comp;
extern FILTER_PLUGIN_TABLE filter_plugin_table_chain_gate;
extern FILTER_PLUGIN_TABLE filter_plugin_table_chain_dyn_eq;
extern FILTER_PLUGIN_TABLE filter_plugin_table_chain_filter;
extern FILTER_PLUGIN_TABLE filter_plugin_table_reverb;
extern FILTER_PLUGIN_TABLE filter_plugin_table_phaser;
extern FILTER_PLUGIN_TABLE filter_plugin_table_generator;
extern FILTER_PLUGIN_TABLE filter_plugin_table_generator2;
extern FILTER_PLUGIN_TABLE filter_plugin_table_pitch_shift;
extern FILTER_PLUGIN_TABLE filter_plugin_table_autowah;
extern FILTER_PLUGIN_TABLE filter_plugin_table_deesser;
extern FILTER_PLUGIN_TABLE filter_plugin_table_spectral_gate;
extern FILTER_PLUGIN_TABLE filter_plugin_table_midi_visualizer;
extern FILTER_PLUGIN_TABLE filter_plugin_table_notes_send_media;
extern FILTER_PLUGIN_TABLE filter_plugin_table_midi_gen;
extern FILTER_PLUGIN_TABLE filter_plugin_table_reverb2;
extern FILTER_PLUGIN_TABLE filter_plugin_table_convolution_reverb;
extern FILTER_PLUGIN_TABLE filter_plugin_table_volume;

void LoadConfig();
void ReloadConfig();
void SaveConfig();
void ResetConfig();
void OpenConfig();

void CleanupSpectralGateResources();
void CleanupSpatialResources();
void CleanupReverbResources();
void CleanupReverbResources2();
void CleanupPitchShiftResources();
void CleanupPhaserResources();
void CleanupModulationResources();
void CleanupGeneratorResources();
void CleanupMaximizerResources();
void CleanupEQResources();
void CleanupDistortionResources();
void CleanupDeEsserResources();
void CleanupDynamicsResources();
void CleanupChainGateResources();
void CleanupChainFilterResources();
void CleanupChainDynEQResources();
void CleanupChainCompResources();
void CleanupAutoWahResources();
void CleanupMidiVisualizerResources();
void CleanupGeneratorResources2();
void CleanupMidiGeneratorResources();
void CleanupConvolutionReverbResources();

void ToolCleanupResources();
void CleanupMainFilterResources();
void func_project_save(PROJECT_FILE* pf);
void func_project_load(PROJECT_FILE* pf);

void Register_Analyzer(HOST_APP_TABLE* host);
void HandleAssignParamMenu(EDIT_SECTION* edit, OBJECT_HANDLE object, LPCWSTR effect, LPCWSTR item);
