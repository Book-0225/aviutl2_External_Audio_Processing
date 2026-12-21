#include "PluginManager.h"

#include "Eap2Common.h"
#include "StringUtils.h"

#include <charconv>
#include <cstring>

PluginManager& PluginManager::GetInstance() {
    static PluginManager instance;
    return instance;
}

static bool IsValidStateData(const std::string& state) {
    constexpr int64_t kMaxSerializedStateBytes = 200LL * 1024 * 1024;
    constexpr size_t kMaxSerializedVstStatePayloadBytes = static_cast<size_t>(kMaxSerializedStateBytes) * 2 + sizeof(int64_t) * 2;

    if (state.empty()) return false;
    bool is_vst3 = (state.rfind("VST3_DUAL:", 0) == 0 || state.rfind("VST3_DUALZ:", 0) == 0);
    bool is_clap = (state.rfind("CLAP:", 0) == 0 || state.rfind("CLAPZ:", 0) == 0);
    if (!is_vst3 && !is_clap) return false;

    std::vector<BYTE> data;
    bool decoded = is_vst3
                       ? StringUtils::DecodeStatePayload(state, "VST3_DUAL:", "VST3_DUALZ:", data, kMaxSerializedVstStatePayloadBytes)
                       : StringUtils::DecodeStatePayload(state, "CLAP:", "CLAPZ:", data, static_cast<size_t>(kMaxSerializedStateBytes));
    if (!decoded) return false;

    if (is_vst3) {
        if (data.size() < sizeof(int64_t) * 2) return false;

        int64_t compSize = 0;
        int64_t controllerSize = 0;
        std::memcpy(&compSize, data.data(), sizeof(compSize));

        size_t offset = sizeof(compSize);
        if (compSize < 0 || compSize > kMaxSerializedStateBytes) return false;
        if (offset + static_cast<size_t>(compSize) + sizeof(controllerSize) > data.size()) return false;

        offset += static_cast<size_t>(compSize);
        std::memcpy(&controllerSize, data.data() + offset, sizeof(controllerSize));
        offset += sizeof(controllerSize);

        if (controllerSize < 0 || controllerSize > kMaxSerializedStateBytes) return false;
        if (offset + static_cast<size_t>(controllerSize) > data.size()) return false;
    }

    return true;
}

void PluginManager::CleanupResources() {
    {
        std::lock_guard<std::mutex> lock(m_states_mutex);
        m_hosts.clear();
        m_plugin_state_database.clear();
        m_pending_reinitialization.clear();
        m_sub_plugin_ids.clear();
    }
    {
        std::lock_guard<std::mutex> lock(m_instance_ownership_mutex);
        m_instance_id_to_effect_id_map.clear();
    }
    {
        std::lock_guard<std::mutex> lock(m_last_audio_state_mutex);
        m_last_audio_states.clear();
    }
}

std::string PluginManager::PrepareProjectState(const std::set<std::string>& active_ids) {
    std::scoped_lock lock(m_states_mutex, m_instance_ownership_mutex);
    for (auto it = m_plugin_state_database.begin(); it != m_plugin_state_database.end();) {
        if (active_ids.find(it->first) == active_ids.end()) it = m_plugin_state_database.erase(it);
        else ++it;
    }
    for (auto it = m_sub_plugin_ids.begin(); it != m_sub_plugin_ids.end();) {
        if (active_ids.find(it->first) == active_ids.end()) it = m_sub_plugin_ids.erase(it);
        else ++it;
    }
    for (auto it = m_instance_id_to_effect_id_map.begin(); it != m_instance_id_to_effect_id_map.end();) {
        if (active_ids.find(it->first) == active_ids.end()) it = m_instance_id_to_effect_id_map.erase(it);
        else ++it;
    }
    for (const auto& instance_id : active_ids) {
        auto ownership_it = m_instance_id_to_effect_id_map.find(instance_id);
        if (ownership_it == m_instance_id_to_effect_id_map.end()) continue;
        int64_t effect_id = ownership_it->second;
        auto host_it = m_hosts.find(effect_id);
        if (host_it == m_hosts.end()) continue;
        if (!host_it->second) continue;
        try {
            std::string live_state = host_it->second->GetState();
            if (!live_state.empty())
                m_plugin_state_database[instance_id] = live_state;
            std::string live_sub_id = host_it->second->GetLoadedSubPluginId();
            if (!live_sub_id.empty())
                m_sub_plugin_ids[instance_id] = live_sub_id;
        } catch (...) {
            DbgPrint(std::format(L"{}: {}", TrText(L"インスタンスの状態の保存に失敗しました。"), StringUtils::Utf8ToWide(instance_id)), LOG_WARN);
        }
    }

    std::string all_data_str;
    for (const auto& [id, state] : m_plugin_state_database) {
        all_data_str += std::format("{}:{}", id, state);

        std::string extra_segment;
        if (m_param_mappings.count(id)) {
            const auto& mapping = m_param_mappings[id];
            for (int32_t i = 0; i < 4; ++i)
                if (mapping[i] != -1)
                    extra_segment += std::format("{:d}={:d},", i, mapping[i]);
        }
        auto sub_id_it = m_sub_plugin_ids.find(id);
        if (sub_id_it != m_sub_plugin_ids.end() && !sub_id_it->second.empty())
            extra_segment += std::format("S={},", sub_id_it->second);
        if (!extra_segment.empty())
            all_data_str += "|" + extra_segment;
        all_data_str += ';';
    }
    return all_data_str;
}

void PluginManager::LoadProjectState(const std::string& data) {
    std::lock_guard<std::mutex> lock(m_states_mutex);
    m_plugin_state_database.clear();
    m_param_mappings.clear();
    m_sub_plugin_ids.clear();
    if (data.empty()) return;
    std::string_view sv(data);
    size_t start = 0;
    while (start < sv.length()) {
        size_t end = sv.find(';', start);
        if (end == std::string_view::npos) break;

        std::string_view entry = sv.substr(start, end - start);

        size_t pipe_pos = entry.find('|');

        std::string_view id_state_part = (pipe_pos == std::string_view::npos) ? entry : entry.substr(0, pipe_pos);

        size_t colon_pos = id_state_part.find(':');
        if (colon_pos != std::string_view::npos) {
            std::string key(id_state_part.substr(0, colon_pos));
            std::string val(id_state_part.substr(colon_pos + 1));
            if (IsValidStateData(val)) {
                m_plugin_state_database[key] = val;

                if (pipe_pos != std::string_view::npos) {
                    std::string_view map_part = entry.substr(pipe_pos + 1);
                    ParamMapping mapping = { -1, -1, -1, -1 };

                    size_t map_start = 0;
                    while (map_start < map_part.length()) {
                        size_t map_end = map_part.find(',', map_start);
                        if (map_end == std::string_view::npos) map_end = map_part.length();

                        std::string_view kv = map_part.substr(map_start, map_end - map_start);
                        size_t eq = kv.find('=');
                        if (eq != std::string_view::npos) {
                            std::string_view k = kv.substr(0, eq);
                            std::string_view v = kv.substr(eq + 1);
                            if (k == "S") {
                                if (!v.empty()) m_sub_plugin_ids[key] = std::string(v);
                            } else {
                                int32_t idx = 0;
                                int32_t pid = 0;
                                const auto r1 = std::from_chars(k.data(), k.data() + k.size(), idx);
                                const auto r2 = std::from_chars(v.data(), v.data() + v.size(), pid);
                                if (r1.ec == std::errc{} && r2.ec == std::errc{} && idx >= 0 && idx < 4)
                                    mapping[idx] = pid;
                            }
                        }
                        if (map_end == map_part.length()) break;
                        map_start = map_end + 1;
                    }
                    m_param_mappings[key] = mapping;
                }
            } else {
                DbgPrint(std::format(L"{} ID: {}", TrText(L"破損した状態データが検出され、破棄されました。"), StringUtils::Utf8ToWide(key)), LOG_WARN);
            }
        }
        start = end + 1;
    }
}

void PluginManager::RegisterOrUpdateInstance(std::string& instance_id, int64_t effect_id, bool& is_copy) {
    std::lock_guard<std::mutex> lock(m_instance_ownership_mutex);
    auto it = m_instance_id_to_effect_id_map.find(instance_id);

    is_copy = false;

    if (it == m_instance_id_to_effect_id_map.end()) {
        m_instance_id_to_effect_id_map[instance_id] = effect_id;
    } else if (it->second != effect_id) {
        is_copy = true;
        std::string old_instance_id = instance_id;
        std::string new_instance_id = StringUtils::GenerateUUID();

        {
            std::lock_guard<std::mutex> state_lock(m_states_mutex);
            if (m_plugin_state_database.count(old_instance_id))
                m_plugin_state_database[new_instance_id] = m_plugin_state_database[old_instance_id];
            if (m_sub_plugin_ids.count(old_instance_id))
                m_sub_plugin_ids[new_instance_id] = m_sub_plugin_ids[old_instance_id];
        }

        m_instance_id_to_effect_id_map[new_instance_id] = effect_id;
        instance_id = new_instance_id;
    }
}

std::shared_ptr<IAudioPluginHost> PluginManager::GetHost(int64_t effect_id) {
    std::lock_guard<std::mutex> lock(m_states_mutex);
    auto it = m_hosts.find(effect_id);
    if (it != m_hosts.end())
        return it->second;
    return nullptr;
}

std::shared_ptr<IAudioPluginHost> PluginManager::GetHostByInstanceId(const std::string& instance_id) {
    int64_t effect_id = -1;
    {
        std::lock_guard<std::mutex> lock(m_instance_ownership_mutex);
        auto it = m_instance_id_to_effect_id_map.find(instance_id);
        if (it == m_instance_id_to_effect_id_map.end())
            return nullptr;
        effect_id = it->second;
    }
    return GetHost(effect_id);
}

void PluginManager::SetHost(int64_t effect_id, const std::shared_ptr<IAudioPluginHost>& host) {
    std::lock_guard<std::mutex> lock(m_states_mutex);
    if (host)
        m_hosts[effect_id] = host;
    else
        m_hosts.erase(effect_id);
}

void PluginManager::RemoveHost(int64_t effect_id) {
    std::lock_guard<std::mutex> lock(m_states_mutex);
    m_hosts.erase(effect_id);
}

std::string PluginManager::GetSavedState(const std::string& instance_id) {
    std::lock_guard<std::mutex> lock(m_states_mutex);
    auto it = m_plugin_state_database.find(instance_id);
    if (it != m_plugin_state_database.end())
        return it->second;
    return "";
}

void PluginManager::SaveState(const std::string& instance_id, const std::string& state) {
    std::lock_guard<std::mutex> lock(m_states_mutex);
    m_plugin_state_database[instance_id] = state;
}

bool PluginManager::IsPendingReinitialization(int64_t effect_id) {
    std::lock_guard<std::mutex> lock(m_states_mutex);
    if (m_pending_reinitialization.count(effect_id))
        return m_pending_reinitialization[effect_id];
    return false;
}

void PluginManager::SetPendingReinitialization(int64_t effect_id, bool pending) {
    std::lock_guard<std::mutex> lock(m_states_mutex);
    m_pending_reinitialization[effect_id] = pending;
}

bool PluginManager::ShouldReset(int64_t effect_id, int64_t current_sample_index, int32_t current_sample_num) {
    std::lock_guard<std::mutex> lock(m_last_audio_state_mutex);
    auto it = m_last_audio_states.find(effect_id);
    bool needs_reset = false;
    DbgPrint(std::format(L"ShouldReset: {:d} {:d} {:d}", effect_id, current_sample_index, current_sample_num), LOG_VERBOSE);
    if (it != m_last_audio_states.end()) {
        if (current_sample_index != it->second.sample_end)
            needs_reset = true;
    } else {
        needs_reset = true;
    }
    DbgPrint(std::format(L"ShouldReset result: {}", needs_reset ? L"True" : L"False"), LOG_VERBOSE);
    return needs_reset;
}

void PluginManager::UpdateLastAudioState(int64_t effect_id, int64_t current_sample_index, int32_t current_sample_num) {
    std::lock_guard<std::mutex> lock(m_last_audio_state_mutex);
    m_last_audio_states[effect_id] = { current_sample_index + current_sample_num };
}

void PluginManager::UpdateMapping(const std::string& instance_id, int32_t sliderInfoIndex, int32_t vstParamID) {
    std::lock_guard<std::mutex> lock(m_states_mutex);
    if (m_param_mappings.find(instance_id) == m_param_mappings.end())
        m_param_mappings[instance_id] = { -1, -1, -1, -1 };
    if (sliderInfoIndex >= 0 && sliderInfoIndex < 4)
        m_param_mappings[instance_id][sliderInfoIndex] = vstParamID;
}

int32_t PluginManager::GetMappedParamID(const std::string& instance_id, int32_t sliderInfoIndex) {
    std::lock_guard<std::mutex> lock(m_states_mutex);
    if (m_param_mappings.count(instance_id))
        if (sliderInfoIndex >= 0 && sliderInfoIndex < 4)
            return m_param_mappings[instance_id][sliderInfoIndex];
    return -1;
}

void PluginManager::ClearMapping(const std::string& instance_id) {
    std::lock_guard<std::mutex> lock(m_states_mutex);
    if (m_param_mappings.count(instance_id))
        m_param_mappings[instance_id] = { -1, -1, -1, -1 };
}

std::string PluginManager::GetSubPluginId(const std::string& instance_id) {
    std::lock_guard<std::mutex> lock(m_states_mutex);
    auto it = m_sub_plugin_ids.find(instance_id);
    if (it != m_sub_plugin_ids.end())
        return it->second;
    return "";
}

void PluginManager::SetSubPluginId(const std::string& instance_id, const std::string& sub_plugin_id) {
    std::lock_guard<std::mutex> lock(m_states_mutex);
    if (sub_plugin_id.empty())
        m_sub_plugin_ids.erase(instance_id);
    else
        m_sub_plugin_ids[instance_id] = sub_plugin_id;
}
