#pragma once
#include "Eap2Common.h"
#include "IAudioPluginHost.h"

#include <array>
#include <map>
#include <memory>
#include <mutex>
#include <set>
#include <string>

class PluginManager {
  public:
    static PluginManager& GetInstance();

    void CleanupResources();
    std::string PrepareProjectState(const std::set<std::string>& active_ids);
    void LoadProjectState(const std::string& data);
    void RegisterOrUpdateInstance(std::string& instance_id, int64_t effect_id, bool& is_copy);
    std::shared_ptr<IAudioPluginHost> GetHost(int64_t effect_id);
    std::shared_ptr<IAudioPluginHost> GetHostByInstanceId(const std::string& instance_id);
    void SetHost(int64_t effect_id, const std::shared_ptr<IAudioPluginHost>& host);
    void RemoveHost(int64_t effect_id);
    std::string GetSavedState(const std::string& instance_id);
    void SaveState(const std::string& instance_id, const std::string& state);
    bool IsPendingReinitialization(int64_t effect_id);
    void SetPendingReinitialization(int64_t effect_id, bool pending);
    bool ShouldReset(int64_t effect_id, int64_t current_sample_index, int32_t current_sample_num);
    void UpdateLastAudioState(int64_t effect_id, int64_t current_sample_index, int32_t current_sample_num);
    void UpdateMapping(const std::string& instance_id, int32_t sliderInfoIndex, int32_t vstParamID);
    int32_t GetMappedParamID(const std::string& instance_id, int32_t sliderInfoIndex);
    void ClearMapping(const std::string& instance_id);

    std::string GetSubPluginId(const std::string& instance_id);
    void SetSubPluginId(const std::string& instance_id, const std::string& sub_plugin_id);

  private:
    PluginManager() = default;
    ~PluginManager() = default;
    PluginManager(const PluginManager&) = delete;
    PluginManager& operator=(const PluginManager&) = delete;

    struct LastAudioState {
        int64_t sample_end;
    };

    std::mutex m_states_mutex;
    std::map<int64_t, std::shared_ptr<IAudioPluginHost>> m_hosts;
    std::map<std::string, std::string> m_plugin_state_database;
    std::map<int64_t, bool> m_pending_reinitialization;
    std::map<std::string, std::string> m_sub_plugin_ids;

    std::mutex m_last_audio_state_mutex;
    std::map<int64_t, LastAudioState> m_last_audio_states;

    std::mutex m_instance_ownership_mutex;
    std::map<std::string, int64_t> m_instance_id_to_effect_id_map;

    using ParamMapping = std::array<int32_t, 4>;
    std::map<std::string, ParamMapping> m_param_mappings;
};
