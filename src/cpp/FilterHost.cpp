#include "AudioPluginFactory.h"
#include "Avx2Utils.h"
#include "Eap2Common.h"
#include "Eap2Config.h"
#include "FilterItemHelper.h"
#include "IAudioPluginHost.h"
#include "ManualTempoCache.h"
#include "MidiParser.h"
#include "NotesManager.h"
#include "ParamAssignPicker.h"
#include "PluginManager.h"
#include "PluginType.h"
#include "StringUtils.h"
#include "SubPluginPicker.h"
#include "TempoUtils.h"

#include <algorithm>
#include <cstring>
#include <filesystem>
#include <map>
#include <set>
#include <string>
#include <unordered_map>
#include <utility>

constexpr auto FILTER_NAME = L"Host";
constexpr auto FILTER_NAME_MEDIA = L"Host (Media)";

const int32_t MAX_BLOCK_SIZE = 2048;
static const wchar_t* TARGET_FILTER_NAMES[] = { eap2::filter_name.c_str(), eap2::filter_name_media.c_str() };
static std::mutex g_cleanup_mutex;
static std::string g_legacy_id_to_clear;
static std::string g_plugin_path_for_clear;

class DelayLine {
  public:
    void Process(const float* inL, const float* inR, float* outL, float* outR, int32_t n, int32_t latency, int32_t headroom) {
        if (n <= 0) return;
        latency = std::max(latency, 0);
        Reserve(static_cast<size_t>(latency) + static_cast<size_t>(std::max(n, headroom)));

        const int32_t size = static_cast<int32_t>(m_l.size());
        int32_t write = m_writePos;
        Write(m_l, write, inL, n);
        if (inR) {
            int32_t writeR = m_writePos;
            Write(m_r, writeR, inR, n);
        }
        m_writePos = write;

        int32_t read = m_writePos - n - latency;
        while (read < 0) read += size;
        int32_t readL = read;
        Read(m_l, readL, outL, n);
        if (inR && outR) {
            int32_t readR = read;
            Read(m_r, readR, outR, n);
        }
    }

    [[nodiscard]] size_t Capacity() const noexcept { return m_l.size(); }

    void Clear() noexcept {
        m_l.clear();
        m_r.clear();
        m_writePos = 0;
    }

  private:
    void Reserve(size_t required) {
        if (m_l.size() >= required) return;
        const size_t oldSize = m_l.size();
        Grow(m_l, required);
        Grow(m_r, required);
        m_writePos = static_cast<int32_t>(oldSize);
    }

    void Grow(std::vector<float>& buf, size_t newSize) const {
        std::vector<float> next(newSize, 0.0f);
        const size_t oldSize = buf.size();
        if (oldSize > 0) {
            const size_t pos = std::min(static_cast<size_t>(m_writePos), oldSize);
            std::copy(buf.begin() + static_cast<std::ptrdiff_t>(pos), buf.end(), next.begin());
            std::copy(buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(pos), next.begin() + static_cast<std::ptrdiff_t>(oldSize - pos));
        }
        buf = std::move(next);
    }

    static void Write(std::vector<float>& buf, int32_t& pos, const float* src, int32_t count) {
        const int32_t size = static_cast<int32_t>(buf.size());
        while (count > 0) {
            const int32_t chunk = std::min(count, size - pos);
            std::memcpy(buf.data() + pos, src, static_cast<size_t>(chunk) * sizeof(float));
            pos += chunk;
            if (pos >= size) pos = 0;
            src += chunk;
            count -= chunk;
        }
    }

    static void Read(const std::vector<float>& buf, int32_t& pos, float* dst, int32_t count) {
        const int32_t size = static_cast<int32_t>(buf.size());
        while (count > 0) {
            const int32_t chunk = std::min(count, size - pos);
            std::memcpy(dst, buf.data() + pos, static_cast<size_t>(chunk) * sizeof(float));
            pos += chunk;
            if (pos >= size) pos = 0;
            dst += chunk;
            count -= chunk;
        }
    }

    std::vector<float> m_l;
    std::vector<float> m_r;
    int32_t m_writePos = 0;
};

static std::unordered_map<std::string, DelayLine> g_delay_buffers;

static std::mutex g_delay_buffers_mutex;

struct MidiState {
    std::filesystem::path prev_path;
    MidiParser parser;
    std::map<uint8_t, int64_t> last_active_note_owners;
    ManualTempoCache manual_tempo;
};

static std::unordered_map<std::string, MidiState> g_midi_state;
static std::mutex g_midi_state_mutex;
static std::set<std::string> g_force_reload_instances;
static std::mutex g_force_reload_mutex;

wchar_t filter_ext[] =
    L"Audio Plugins (*.vst3;*.clap)\0*.vst3;*.clap\0"
    L"VST3 Plugins (*.vst3)\0*.vst3\0"
    L"CLAP Plugins (*.clap)\0*.clap\0"
    L"All Files (*.*)\0*.*\0\0";

constexpr char AHS_DB[] = "AudioHostStateDB";

FILTER_ITEM_GROUP general_group(L"General Settings", true);
FILTER_ITEM_FILE plugin_path_param(L"プラグイン", L"", filter_ext);
const FilterItemHelper::HideCond HideNoPlugin(plugin_path_param.name, FILTER_ITEM_HIDE_RULE::OPERATOR::EQUAL, 0);
FilterItemHelper::WithHide<FILTER_ITEM_TRACK> track_wet(HideNoPlugin, L"Wet", 100.0, 0.0, 100.0, 0.1);
FilterItemHelper::WithHide<FILTER_ITEM_TRACK> track_volume(HideNoPlugin, L"Gain", 100.0, 0.0, 500.0, 0.1);
FILTER_ITEM_SELECT::ITEM sync_mode[] = {
    { L"同期しない", 0 },
    { L"MIDIにBPMを同期", 1 },
    { L"AviUtlにBPMを同期", 2 },
    { nullptr }
};
FILTER_ITEM_SELECT select_bpm_sync(L"BPMの同期", 0, sync_mode);
const FilterItemHelper::HideCond HideBpmSynced(select_bpm_sync.name, FILTER_ITEM_HIDE_RULE::OPERATOR::NOT_EQUAL, 0);
FilterItemHelper::WithHide<FILTER_ITEM_TRACK> track_bpm(HideBpmSynced, L"BPM", 120.0, 1.0, 999.0, 0.01);
FilterItemHelper::WithHide<FILTER_ITEM_TRACK> track_ts_num(HideBpmSynced, L"分子", 4.0, 1.0, 32.0);
FilterItemHelper::WithHide<FILTER_ITEM_TRACK> track_ts_denom(HideBpmSynced, L"分母", 4.0, 1.0, 32.0);
FILTER_ITEM_CHECK_SECTION checks_apply_l(L"Apply to L (Each section)", true, false);
FILTER_ITEM_CHECK_SECTION checks_apply_r(L"Apply to R (Each section)", true, false);

struct InstanceID {
    char uuid[40] = { 0 };
};

FILTER_ITEM_DATA<InstanceID> instance_data_param(L"INSTANCE_ID");

static std::string GetInstanceUuid(EDIT_SECTION* edit, OBJECT_HANDLE object, LPCWSTR effect) {
    if (!edit || !object || !effect) return std::string();
    LPCSTR hex_id = edit->get_object_item_value(object, effect, instance_data_param.name);
    if (!hex_id || hex_id[0] == '\0') return std::string();
    return StringUtils::HexToString(hex_id);
}

static void RequestAudioRender(EDIT_SECTION* edit, OBJECT_HANDLE object, LPCWSTR reason) {
    if (!edit || !object || !g_edit_handle) return;
    OBJECT_LAYER_FRAME lf = edit->get_object_layer_frame(object);
    int32_t target_frame = (edit->info) ? edit->info->frame : lf.start;
    if (target_frame < lf.start) target_frame = lf.start;
    if (target_frame > lf.end) target_frame = lf.end;
    bool queued = g_edit_handle->rendering_object_audio(object, target_frame, true, nullptr, [](void*, int32_t, const float*, const float*, int32_t) {});
    if (!queued)
        DbgPrint(std::format(L"rendering_object_audio failed to queue for {}", reason), LOG_WARN);
}

FILTER_ITEM_BUTTON button_change_subplugin(L"サブプラグインを再選択", [](EDIT_SECTION* edit, OBJECT_HANDLE object, LPCWSTR effect, LPCWSTR) {
    if (!edit || !object || !effect) return;
    std::string uuid = GetInstanceUuid(edit, object, effect);
    if (uuid.empty()) {
        DbgMessage(TrText(L"プラグインが読み込まれていません。\n「プラグインを読み込む」ボタンを押してから再試行してください。"), LOG_WARN);
        return;
    }
    {
        std::lock_guard<std::mutex> lock(g_force_reload_mutex);
        g_force_reload_instances.insert(uuid);
    }
    DbgPrint(L"Force reload (sub-plugin reselect) requested via button for " + StringUtils::Utf8ToWide(uuid), LOG_VERBOSE);
    RequestAudioRender(edit, object, L"force reload");
});
FILTER_ITEM_BUTTON button_load_plugin(L"プラグインを読み込む", [](EDIT_SECTION* edit, OBJECT_HANDLE object, LPCWSTR effect, LPCWSTR) {
    if (!edit || !object || !effect) return;
    RequestAudioRender(edit, object, L"plugin load");
});
FILTER_ITEM_BUTTON toggle_gui_button(L"プラグインGUIを表示/非表示", [](EDIT_SECTION* edit, OBJECT_HANDLE object, LPCWSTR effect, LPCWSTR) {
    if (!edit || !object || !effect) return;
    std::string uuid = GetInstanceUuid(edit, object, effect);
    if (uuid.empty()) {
        DbgMessage(TrText(L"プラグインが読み込まれていません。\n「プラグインを読み込む」ボタンを押してから再試行してください。"), LOG_WARN);
        return;
    }
    std::lock_guard<std::mutex> task_lock(g_task_queue_mutex);
    g_main_thread_tasks.push_back([uuid]() {
        auto host = PluginManager::GetInstance().GetHostByInstanceId(uuid);
        if (!host) {
            DbgMessage(TrText(L"プラグインが読み込まれていません。\n「プラグインを読み込む」ボタンを押してから再試行してください。"), LOG_WARN);
            return;
        }
        if (host->IsGuiVisible()) {
            host->HideGui();
            std::string state = host->GetState();
            DbgPrint(std::format(L"Plugin GUI hidden via button, saving state for {}, (Size: {:d})", StringUtils::Utf8ToWide(uuid), std::size(state)), LOG_VERBOSE);
            if (!state.empty()) PluginManager::GetInstance().SaveState(uuid, state);
        } else {
            host->ShowGui();
        }
    });
});

constexpr int32_t BaseMapSlots = 4;
constexpr int32_t MapSlotCount = 8;

struct MapSlot {
    MapSlot(int32_t n)
        : n_sep(L"割り当て {}", n),
          n_map(L"Map {}", n),
          n_param(L"Param {}", n),
          sep(n_sep.s.c_str()),
          sep_hide(MakeHideRule(n_sep.s.c_str(), HideNoPlugin)),
          map(n_map.s.c_str(), 0.0, 0.0, 1000.0, 1.0, L"無効"),
          map_hide(MakeHideRule(n_map.s.c_str(), HideNoPlugin)),
          param(n_param.s.c_str(), 0.0, 0.0, 100.0, 0.1),
          param_hide(MakeHideRule(n_param.s.c_str(), HideNoPlugin)) {}

    MapSlot(const MapSlot&) = delete;
    MapSlot& operator=(const MapSlot&) = delete;

    void AddTo(FilterItemHelper::ItemList& l) {
        l.Add(sep);
        l.Add(sep_hide);
        l.Add(map);
        l.Add(map_hide);
        l.Add(param);
        l.Add(param_hide);
    }

    FilterItemHelper::NumberedName n_sep;
    FilterItemHelper::NumberedName n_map;
    FilterItemHelper::NumberedName n_param;
    FILTER_ITEM_SEPARATOR sep;
    FILTER_ITEM_HIDE_RULE sep_hide;
    FILTER_ITEM_TRACK map;
    FILTER_ITEM_HIDE_RULE map_hide;
    FILTER_ITEM_TRACK param;
    FILTER_ITEM_HIDE_RULE param_hide;
};

static MapSlot map_slots[MapSlotCount] = { 1, 2, 3, 4, 5, 6, 7, 8 };
FilterItemHelper::WithHide<FILTER_ITEM_GROUP> param_group(HideNoPlugin, L"パラメータ紐づけ設定", false);
FilterItemHelper::WithHide<FILTER_ITEM_GROUP> param_ex_group(HideNoPlugin, L"パラメータ紐づけ設定(追加)", false);

void HandleAssignParamMenu(EDIT_SECTION* edit, OBJECT_HANDLE object, LPCWSTR effect, LPCWSTR item) {
    if (!edit || !object || !item) return;
    int32_t slot = -1;
    for (int32_t i = 0; i < MapSlotCount; ++i) {
        if (wcscmp(item, map_slots[i].map.name) == 0) {
            slot = i;
            break;
        }
    }
    if (slot < 0) return;

    std::string uuid = GetInstanceUuid(edit, object, effect);
    if (uuid.empty()) return;

    std::shared_ptr<IAudioPluginHost> host = PluginManager::GetInstance().GetHostByInstanceId(uuid);
    if (!host) {
        DbgMessage(TrText(L"プラグインが読み込まれていません。\n「プラグインを読み込む」ボタンを押してから選択してください。"), LOG_WARN);
        return;
    }

    int32_t count = host->GetParameterCount();
    std::vector<ParamAssignCandidate> candidates;
    candidates.reserve(count);
    for (int32_t i = 0; i < count; ++i) {
        IAudioPluginHost::ParameterInfo info{};
        if (host->GetParameterInfo(i, info)) {
            candidates.push_back({ i, StringUtils::Utf8ToWide(info.name) });
        }
    }
    if (candidates.empty()) {
        DbgMessage(TrText(L"割り当て可能なパラメータがありません。"), LOG_WARN);
        return;
    }

    std::wstring title = std::format(L"パラメータの選択 ({})", item);
    int32_t selectedIndex = ShowParamAssignPicker(g_hinstance, g_host_hwnd, title, candidates);
    if (selectedIndex < 0) return;
    std::string value = std::to_string(selectedIndex + 1);
    if (!edit->set_object_item_value(object, effect, item, value.c_str()))
        DbgPrint(std::format(L"set_object_item_value failed for {}", item), LOG_WARN);
}

FILTER_ITEM_GROUP midi_group(L"MIDI Settings", false);
FILTER_ITEM_FILE midi_path_param(L"MIDI File", L"", L"MIDI Files (*.mid;*.midi)\0*.mid;*.midi\0All Files (*.*)\0*.*\0\0");
const FilterItemHelper::HideCond HideNoMidi(midi_path_param.name, FILTER_ITEM_HIDE_RULE::OPERATOR::NOT_EQUAL, 0);
FilterItemHelper::WithHide<FILTER_ITEM_TRACK> track_recv_id(HideNoMidi, L"Recv ID", 0.0, 0.0, NotesManager::MAX_ID, 1.0, L"無効");

struct InstanceLastRecvData {
    int32_t last_recv_id = -1;
};

FILTER_ITEM_DATA<InstanceLastRecvData> last_recv_data(L"LAST_RECV_DATA");

struct InstanceLastPluginData {
    wchar_t last_plugin_path[512] = { 0 };
};

FILTER_ITEM_DATA<InstanceLastPluginData> last_plugin_data(L"LAST_PLUGIN_DATA");

struct InstanceLastMidiData {
    wchar_t last_midi_path[512] = { 0 };
};

FILTER_ITEM_DATA<InstanceLastMidiData> last_midi_data(L"LAST_MIDI_DATA");

static std::vector<void*> BuildHostItems(bool media, bool param_ex) {
    FilterItemHelper::ItemList l;
    l.Add(general_group, plugin_path_param, button_change_subplugin);
    if (!media) l.Add(track_wet, track_volume);
    l.Add(select_bpm_sync, track_bpm, track_ts_num, track_ts_denom, button_load_plugin, toggle_gui_button);
    if (!media) l.Add(checks_apply_l, checks_apply_r);
    l.Add(param_group);
    for (int32_t i = 0; i < BaseMapSlots; ++i) map_slots[i].AddTo(l);
    if (param_ex) {
        l.Add(param_ex_group);
        for (int32_t i = BaseMapSlots; i < MapSlotCount; ++i) map_slots[i].AddTo(l);
    }
    l.Add(midi_group, track_recv_id, midi_path_param, instance_data_param, last_recv_data, last_plugin_data, last_midi_data);
    return l.Build();
}

static std::vector<void*> items_host = BuildHostItems(false, false);
static std::vector<void*> items_host_media = BuildHostItems(true, false);
static std::vector<void*> items_host_param_ex = BuildHostItems(false, true);
static std::vector<void*> items_host_media_param_ex = BuildHostItems(true, true);

struct NotesState {
    std::array<uint32_t, NotesManager::MAX_PER_ID> last_update_count = { 0 };
    std::array<int32_t, NotesManager::MAX_PER_ID> missed_count = { 0 };
    std::array<bool, NotesManager::MAX_PER_ID> waiting_for_update;

    NotesState() {
        waiting_for_update.fill(true);
    }
};

static std::set<std::string>* g_active_ids_collector = nullptr;
static std::mutex g_notes_state_mutex;
static std::unordered_map<int64_t, NotesState> g_notes_states;

void CleanupMainFilterResources() {
    PluginManager::GetInstance().CleanupResources();
    {
        std::lock_guard<std::mutex> lock(g_notes_state_mutex);
        g_notes_states.clear();
    }
    {
        std::lock_guard<std::mutex> lock(g_midi_state_mutex);
        g_midi_state.clear();
    }
    {
        std::lock_guard<std::mutex> lock(g_delay_buffers_mutex);
        g_delay_buffers.clear();
    }
    ToolCleanupResources();
}

void collect_active_ids_proc(EDIT_SECTION* edit) {
    if (!g_active_ids_collector) return;

    int32_t max_layer = edit->info->layer_max;
    for (int32_t layer = 0; layer <= max_layer; ++layer) {
        OBJECT_HANDLE obj = edit->find_object(layer, 0);
        while (obj != nullptr) {
            for (const WCHAR* current_filter_name : TARGET_FILTER_NAMES) {
                int32_t effect_count = edit->count_object_effect(obj, current_filter_name);

                for (int32_t i = 0; i < effect_count; ++i) {
                    std::wstring indexed_filter_name = current_filter_name;
                    if (i > 0) indexed_filter_name += std::format(L":{:d}", i);
                    LPCSTR hex_encoded_id_str = edit->get_object_item_value(obj, indexed_filter_name.c_str(), instance_data_param.name);
                    if (hex_encoded_id_str && hex_encoded_id_str[0] != '\0')
                        g_active_ids_collector->insert(StringUtils::HexToString(hex_encoded_id_str));
                }
            }
            int32_t end_frame = edit->get_object_layer_frame(obj).end;
            obj = edit->find_object(layer, end_frame + 1);
        }
    }
}

void func_project_save_impl(PROJECT_FILE* pf) {
    pf->set_param_string("EAP2Version", StringUtils::WideToUtf8(eap2::plugin_version).c_str());
    std::set<std::string> active_ids_in_project;
    g_active_ids_collector = &active_ids_in_project;
    if (g_edit_handle) {
        if (settings.compat.check_save_scene) {
            EDIT_INFO info;
            g_edit_handle->get_edit_info(&info, sizeof(info));
            if (info.scene_id != 0) {
                if (settings.general.notify_save_warn)
                    DbgMessage(TrText(L"恐らくルートシーン以外から保存されたため\nEAP2の一部状態データの保存をスキップしました。"), LOG_WARN);
                g_active_ids_collector = nullptr;
                return;
            }
        }
        try {
            g_edit_handle->call_edit_section(collect_active_ids_proc);
        } catch (...) {
            DbgPrint(TrText(L"有効なIDの収集処理で例外が発生しました。"), LOG_ERROR);
        }
    }
    g_active_ids_collector = nullptr;

    std::string all_data_str = PluginManager::GetInstance().PrepareProjectState(active_ids_in_project);

    if (!all_data_str.empty()) {
        if (all_data_str.size() > 32 * 1024 * 1024) {
            DbgPrint(TrText(L"状態データが大きすぎます。"), LOG_ERROR);
            pf->set_param_string(AHS_DB, "");
        } else {
            pf->set_param_string(AHS_DB, all_data_str.c_str());
            DbgPrint(std::format(L"{} size: {:d}", TrText(L"プロジェクトの状態を保存しました。"), std::size(all_data_str)), LOG_INFO);
        }
    } else {
        pf->set_param_string(AHS_DB, "");
    }
}

int32_t ProjectSaveExceptionFilter(uint32_t code, struct _EXCEPTION_POINTERS* ep) {
    if (code == EXCEPTION_ACCESS_VIOLATION) {
        DbgPrint(std::format(L"{} at {}", TrText(L"アクセス違反が発生しました。"), StringUtils::PointerToWide(ep->ExceptionRecord->ExceptionAddress)), LOG_ERROR);
        return EXCEPTION_EXECUTE_HANDLER;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

void func_project_save_log() {
    DbgPrint(TrText(L"保存が中断されました。プロジェクトデータを消去します。"), LOG_ERROR);
}

void func_project_save(PROJECT_FILE* pf) {
    if (!pf) return;

#ifdef _MSC_VER
    __try {
#else
    try {
#endif
        func_project_save_impl(pf);
#ifdef _MSC_VER
    } __except (ProjectSaveExceptionFilter(GetExceptionCode(), GetExceptionInformation())) {
#else
    } catch (...) {
#endif
        func_project_save_log();
        pf->set_param_string(AHS_DB, "");
    }
}

void func_project_load(PROJECT_FILE* pf) {
    CleanupMainFilterResources();

    if (!pf) return;
    try {
        LPCSTR all_data_str = pf->get_param_string(AHS_DB);
        if (all_data_str) {
            PluginManager::GetInstance().LoadProjectState(all_data_str);
            DbgPrint(std::format(L"{} size: {:d}", TrText(L"プロジェクトの状態を読込ました。"), strlen(all_data_str)), LOG_INFO);
        }
    } catch (...) {
        DbgPrint(TrText(L"プロジェクトの読み込み中に例外が発生しました。"), LOG_ERROR);
    }
}

struct RenameParam {
    std::wstring newName;
    std::wstring oldNameCandidate;
    std::wstring defaultName;
    std::string id;
};

static void func_proc_check_and_rename(void* param, EDIT_SECTION* edit) {
    if (settings.general.auto_rename_disable) return;
    RenameParam* p = reinterpret_cast<RenameParam*>(param);
    OBJECT_HANDLE obj = nullptr;
    int32_t max_layer = edit->info->layer_max;
    for (int32_t layer = 0; layer <= max_layer; ++layer) {
        OBJECT_HANDLE obj_temp = edit->find_object(layer, 0);
        while (!obj) {
            int32_t effect_count = edit->count_object_effect(obj_temp, eap2::filter_name_media.c_str());
            for (int32_t i = 0; i < effect_count; ++i) {
                std::wstring indexed_filter_name = eap2::filter_name_media;
                if (i > 0) indexed_filter_name += std::format(L":{:d}", i);
                LPCSTR hex_encoded_id_str = edit->get_object_item_value(obj_temp, indexed_filter_name.c_str(), instance_data_param.name);
                if (hex_encoded_id_str && hex_encoded_id_str[0] != '\0') {
                    if (StringUtils::HexToString(hex_encoded_id_str) == p->id) {
                        obj = obj_temp;
                        break;
                    }
                }
            }
            int32_t end_frame = edit->get_object_layer_frame(obj_temp).end;
            obj_temp = edit->find_object(layer, end_frame + 1);
            if (!obj_temp) break;
        }
    }
    if (!obj) return;
    LPCWSTR currentNamePtr = edit->get_object_name(obj);
    std::wstring currentName = currentNamePtr ? currentNamePtr : L"";
    bool doRename = false;
    if (currentName.empty()) doRename = true;
    else if (currentName == p->defaultName) doRename = true;
    else if (!p->oldNameCandidate.empty() && currentName == p->oldNameCandidate) doRename = true;
    if (doRename) edit->set_object_name(obj, p->newName.c_str());
}

bool func_proc_audio_host_common(FILTER_PROC_AUDIO* audio, bool is_object) {
    std::string instance_id;
    NotesState* state = nullptr;
    {
        std::lock_guard<std::mutex> lock(g_notes_state_mutex);
        state = &g_notes_states[audio->object->effect_id];
    }

    if (instance_data_param.value->uuid[0] != '\0') {
        instance_id = instance_data_param.value->uuid;
    } else {
        instance_id = StringUtils::GenerateUUID();
        strcpy_s(instance_data_param.value->uuid, sizeof(instance_data_param.value->uuid), instance_id.c_str());
    }

    if (instance_id.empty()) return true;

    int64_t effect_id = audio->object->effect_id;
    bool is_copy = false;
    PluginManager::GetInstance().RegisterOrUpdateInstance(instance_id, effect_id, is_copy);

    if (is_copy) {
        DbgPrint(L"Copy detected! New instance_id: " + StringUtils::Utf8ToWide(instance_id), LOG_VERBOSE);
        strcpy_s(instance_data_param.value->uuid, sizeof(instance_data_param.value->uuid), instance_id.c_str());
        wcscpy_s(last_plugin_data.value->last_plugin_path, sizeof(last_plugin_data.value->last_plugin_path), last_plugin_data.default_value.last_plugin_path);
        wcscpy_s(last_midi_data.value->last_midi_path, sizeof(last_midi_data.value->last_midi_path), last_midi_data.default_value.last_midi_path);
        last_recv_data.value->last_recv_id = last_recv_data.default_value.last_recv_id;
    }

    std::filesystem::path plugin_path = plugin_path_param.value;
    float wet_val = 100.0f;
    float vol_val = 100.0f;
    bool apply_l = true;
    bool apply_r = true;
    if (!is_object) {
        wet_val = static_cast<float>(track_wet.value);
        vol_val = static_cast<float>(track_volume.value);
        apply_l = checks_apply_l.value;
        apply_r = checks_apply_r.value;
    }

    bool effective_bypass = (!apply_l && !apply_r) || (wet_val == 0.0f);
    bool needs_reinitialization = false;
    bool path_changed = false;
    std::filesystem::path current_plugin_path;

    if (PluginManager::GetInstance().IsPendingReinitialization(effect_id)) return true;

    bool force_reload = false;
    {
        std::lock_guard<std::mutex> lock(g_force_reload_mutex);
        if (g_force_reload_instances.erase(instance_id)) {
            force_reload = true;
        }
    }

    std::shared_ptr<IAudioPluginHost> host = PluginManager::GetInstance().GetHost(effect_id);
    if (host && audio->scene->sample_rate > 0) {
        double currentRate = host->GetSampleRate();
        double targetRate = static_cast<double>(audio->scene->sample_rate);
        if (std::abs(currentRate - targetRate) > 0.1) {
            DbgPrint(std::format(L"Sample Rate Change Detected for {:d}: {:.1f} -> {:.1f}", effect_id, currentRate, targetRate), LOG_VERBOSE);
            host->SetSampleRate(targetRate);
        }
    }
    if (plugin_path.empty()) {
        if (host) needs_reinitialization = true;
    } else {
        if (!host || force_reload) {
            needs_reinitialization = true;
        } else {
            current_plugin_path = host->GetPluginPath();
            if (current_plugin_path != plugin_path) {
                needs_reinitialization = true;
                path_changed = true;
            }
        }
    }

    if (effective_bypass && vol_val == 100.0f && !needs_reinitialization) return true;

    if (needs_reinitialization) {
        PluginManager::GetInstance().SetPendingReinitialization(effect_id, true);

        double sampleRate = audio->scene->sample_rate;
        std::filesystem::path current_midi_path = midi_path_param.value;
        int32_t current_recv_id = static_cast<int32_t>(track_recv_id.value);

        if (is_object) {
            if (_wcsicmp(last_plugin_data.value->last_plugin_path, plugin_path.c_str()) != 0) g_main_thread_tasks.push_back([instance_id, current_plugin_path, plugin_path, current_midi_path, current_recv_id] {
                if (g_edit_handle) {
                    RenameParam rp;
                    rp.id = instance_id;
                    rp.defaultName = eap2::filter_name_media;
                    std::wstring plugin_suffix = std::format(L" ({})", plugin_path.filename().wstring());
                    std::wstring midi_suffix = L"";
                    if (!current_midi_path.empty()) midi_suffix = std::format(L" [{}]", current_midi_path.filename().wstring());
                    std::wstring id_suffix = L"";
                    if (current_recv_id >= 1) id_suffix = std::format(L" [ID:{:d}]", current_recv_id);
                    rp.newName = std::format(L"{}{}{}{}", rp.defaultName, plugin_suffix, midi_suffix, id_suffix);
                    if (!current_plugin_path.empty())
                        rp.oldNameCandidate = std::format(L"{}, ({}){}{}", rp.defaultName, current_plugin_path.filename().wstring(), midi_suffix, id_suffix);
                    else
                        rp.oldNameCandidate = L"";
                    if (g_edit_handle->get_edit_state() == g_edit_handle->EDIT_STATE_EDIT)
                        g_edit_handle->call_edit_section_param(&rp, func_proc_check_and_rename);
                }
            });
            wcscpy_s(last_plugin_data.value->last_plugin_path, sizeof(last_plugin_data.value->last_plugin_path), plugin_path.c_str());
        }

        if (path_changed || force_reload) {
            PluginManager::GetInstance().ClearMapping(instance_id);
            DbgPrint(L"Plugin path or sub-plugin changed. Mappings cleared for " + StringUtils::Utf8ToWide(instance_id), LOG_VERBOSE);
        }

        std::lock_guard<std::mutex> task_lock(g_task_queue_mutex);
        g_main_thread_tasks.push_back([effect_id, instance_id, plugin_path, sampleRate, path_changed, force_reload]() {
            std::shared_ptr<IAudioPluginHost> new_host = nullptr;

            if (!plugin_path.empty()) {
                auto plugin_type = GetPluginTypeFromPath(plugin_path.wstring());
                if (plugin_type != PluginType::Unknown) {
                    new_host = AudioPluginFactory::Create(plugin_type, g_hinstance);
                    if (new_host) {
                        if (sampleRate > 0) {
                            std::string sub_plugin_id;
                            std::vector<IAudioPluginHost::SubPluginInfo> candidates = new_host->EnumerateSubPlugins(plugin_path);
                            if (candidates.size() == 1) {
                                sub_plugin_id = candidates[0].id;
                            } else if (candidates.size() > 1) {
                                std::string saved_id = PluginManager::GetInstance().GetSubPluginId(instance_id);
                                bool saved_is_valid = !saved_id.empty() && std::ranges::any_of(candidates, [&](const auto& c) { return c.id == saved_id; });
                                if (saved_is_valid && !path_changed && !force_reload) {
                                    sub_plugin_id = saved_id;
                                } else {
                                    sub_plugin_id = ShowSubPluginPicker(g_hinstance, g_host_hwnd, std::format(L"サブプラグインの選択 ({})", plugin_path.filename().wstring()), candidates);
                                    if (sub_plugin_id.empty()) {
                                        DbgPrint(L"Sub-plugin selection cancelled for " + StringUtils::Utf8ToWide(instance_id), LOG_VERBOSE);
                                        new_host = nullptr;
                                    }
                                    DbgPrint(L"SubPluginID: " + StringUtils::Utf8ToWide(sub_plugin_id));
                                }
                            }

                            if (new_host) {
                                if (new_host->LoadPlugin(plugin_path, sampleRate, MAX_BLOCK_SIZE, sub_plugin_id)) {
                                    PluginManager::GetInstance().SetSubPluginId(instance_id, sub_plugin_id);
                                    std::string state_to_restore;
                                    if (!path_changed && !force_reload) state_to_restore = PluginManager::GetInstance().GetSavedState(instance_id);
                                    if (!state_to_restore.empty()) new_host->SetState(state_to_restore);
                                } else {
                                    new_host = nullptr;
                                }
                            }
                        }
                    }
                }
            }

            PluginManager::GetInstance().SetHost(effect_id, new_host);
            PluginManager::GetInstance().SetPendingReinitialization(effect_id, false);
        });

        return true;
    }

    int32_t ts_num = static_cast<int32_t>(track_ts_num.value);
    int32_t ts_denom = static_cast<int32_t>(track_ts_denom.value);

    if (host) {
        int32_t maxParam = host->GetParameterCount();
        for (int32_t i = 0; i < (settings.vst.host_param_ex ? MapSlotCount : BaseMapSlots); ++i) {
            int32_t mapIndex = static_cast<int32_t>(map_slots[i].map.value) - 1;
            if (mapIndex >= 0 && mapIndex < maxParam) {
                uint32_t paramID = host->GetParameterID(mapIndex);
                PluginManager::GetInstance().UpdateMapping(instance_id, i, paramID);
            }
        }

        for (int32_t i = 0; i < BaseMapSlots; ++i) {
            int32_t mapID = PluginManager::GetInstance().GetMappedParamID(instance_id, i);
            if (mapID != -1) {
                float normalized = static_cast<float>(map_slots[i].param.value) / 100.0f;
                if (normalized < 0.0f) normalized = 0.0f;
                if (normalized > 1.0f) normalized = 1.0f;

                host->SetParameter(mapID, normalized);
            }
        }
    }

    int32_t total_samples = audio->object->sample_num;
    if (total_samples <= 0) return true;
    int32_t channels = std::min(2, audio->object->channel_num);

    thread_local std::vector<float> inL;
    thread_local std::vector<float> inR;
    thread_local std::vector<float> outL;
    thread_local std::vector<float> outR;
    if (std::ssize(inL) < total_samples) {
        inL.resize(total_samples);
        outL.resize(total_samples);
        inR.resize(total_samples);
        outR.resize(total_samples);
    }

    if (!is_object) {
        if (channels >= 1) audio->get_sample_data(inL.data(), 0);
        if (channels >= 2) audio->get_sample_data(inR.data(), 1);
        else if (channels == 1) Avx2Utils::CopyBufferAVX2(inR.data(), inL.data(), total_samples);
    }

    if (effective_bypass) {
        float vol_ratio = vol_val / 100.0f;
        if (vol_ratio == 0.0f) {
            Avx2Utils::FillBufferAVX2(outL.data(), total_samples, 0.0f);
            if (channels >= 2) Avx2Utils::FillBufferAVX2(outR.data(), total_samples, 0.0f);
        } else {
            Avx2Utils::ScaleBufferAVX2(outL.data(), inL.data(), total_samples, vol_ratio);
            if (channels >= 2) Avx2Utils::ScaleBufferAVX2(outR.data(), inR.data(), total_samples, vol_ratio);
        }
        if (channels >= 1) audio->set_sample_data(outL.data(), 0);
        if (channels >= 2) audio->set_sample_data(outR.data(), 1);
        return true;
    }

    int64_t current_pos = std::llround(audio->object->sample_index);
    double bpm = 120.0;
    int32_t sync_bpm = select_bpm_sync.value;
    bool processed_by_host = false;
    bool should_reset = false;

    if (host) {
        should_reset = PluginManager::GetInstance().ShouldReset(effect_id, current_pos, audio->object->sample_num);
        int32_t recv_id_val = static_cast<int32_t>(track_recv_id.value);
        std::lock_guard<std::mutex> midi_lock(g_midi_state_mutex);
        MidiState& ms = g_midi_state[instance_id];
        int32_t current_recv_id = static_cast<int32_t>(track_recv_id.value);
        if (is_object) {
            std::filesystem::path old_midi_path = last_midi_data.value->last_midi_path;
            std::filesystem::path cur_midi_path = midi_path_param.value;
            if (_wcsicmp(last_midi_data.value->last_midi_path, midi_path_param.value) != 0) g_main_thread_tasks.push_back([instance_id, plugin_path, cur_midi_path, old_midi_path, current_recv_id] {
                if (g_edit_handle) {
                    RenameParam rp;
                    rp.id = instance_id;
                    rp.defaultName = eap2::filter_name_media;
                    std::wstring plugin_suffix = L"";
                    if (!plugin_path.empty()) plugin_suffix = std::format(L" ({})", plugin_path.filename().wstring());
                    std::wstring midi_suffix = L"";
                    if (!cur_midi_path.empty()) midi_suffix = std::format(L" [{}]", cur_midi_path.filename().wstring());
                    std::wstring id_suffix = L"";
                    if (current_recv_id >= 1) id_suffix = std::format(L" [ID:{:d}]", current_recv_id);
                    rp.newName = std::format(L"{}{}{}{}", rp.defaultName, plugin_suffix, midi_suffix, id_suffix);
                    std::wstring old_midi_suffix = L"";
                    if (!old_midi_path.empty()) old_midi_suffix = std::format(L" [{}]", old_midi_path.filename().wstring());
                    rp.oldNameCandidate = std::format(L"{}{}{}{}", rp.defaultName, plugin_suffix, old_midi_suffix, id_suffix);
                    if (g_edit_handle->get_edit_state() == g_edit_handle->EDIT_STATE_EDIT)
                        g_edit_handle->call_edit_section_param(&rp, func_proc_check_and_rename);
                }
            });
            wcscpy_s(last_midi_data.value->last_midi_path, sizeof(last_midi_data.value->last_midi_path), midi_path_param.value);
        }

        std::filesystem::path midi_path = midi_path_param.value;

        if (is_object) {
            int32_t old_id = last_recv_data.value->last_recv_id;
            int32_t current_recv_id = static_cast<int32_t>(track_recv_id.value);

            if (last_recv_data.value->last_recv_id != current_recv_id) g_main_thread_tasks.push_back([instance_id, plugin_path, midi_path, old_id, current_recv_id] {
                if (g_edit_handle) {
                    RenameParam rp;
                    rp.id = instance_id;
                    rp.defaultName = eap2::filter_name_media;
                    std::wstring plugin_suffix = L"";
                    if (!plugin_path.empty()) plugin_suffix = std::format(L" ({})", plugin_path.filename().wstring());
                    std::wstring midi_suffix = L"";
                    if (!midi_path.empty()) midi_suffix = std::format(L" [{}]", midi_path.filename().wstring());
                    std::wstring id_suffix = L"";
                    if (current_recv_id >= 1) id_suffix = std::format(L" [ID:{:d}]", current_recv_id);
                    rp.newName = std::format(L"{}{}{}{}", rp.defaultName, plugin_suffix, midi_suffix, id_suffix);
                    std::wstring old_id_suffix = L"";
                    if (old_id >= 1) old_id_suffix = std::format(L" [ID:{:d}]", old_id);
                    rp.oldNameCandidate = std::format(L"{}{}{}{}", rp.defaultName, plugin_suffix, midi_suffix, old_id_suffix);
                    if (g_edit_handle->get_edit_state() == g_edit_handle->EDIT_STATE_EDIT)
                        g_edit_handle->call_edit_section_param(&rp, func_proc_check_and_rename);
                }
            });
            last_recv_data.value->last_recv_id = current_recv_id;
        }

        if (ms.prev_path != midi_path) {
            ms.parser.Load(midi_path);
            ms.prev_path = midi_path;
        }

        double current_time_sec = static_cast<double>(current_pos) / audio->scene->sample_rate;
        std::vector<BPM_INFO> aviutl_bpm_list;
        std::vector<AviUtl_Tempo_Segment> aviutl_segments;
        double aviutl_tick_at_zero = 0.0;
        std::span<const AviUtl_Tempo_Segment> manual_segments;
        OBJECT_HANDLE self_obj = audio->edit ? audio->edit->find_object(audio->object->layer, audio->object->frame_s) : nullptr;
        double frames_per_sec = (audio->scene->scale > 0)
                                    ? static_cast<double>(audio->scene->rate) / audio->scene->scale
                                    : 30.0;
        double time_total = audio->object->time_total;
        LPCWSTR filter_track_name = is_object ? eap2::filter_name_media.c_str() : eap2::filter_name.c_str();

        auto get_track_value_at = [&](LPCWSTR item, double local_sec, double fallback) -> double {
            if (!audio->edit || !self_obj || frames_per_sec <= 0.0) return fallback;
            double clamped = std::max(0.0, std::min(local_sec, time_total));
            double global_frame = static_cast<double>(audio->object->frame_s) + clamped * frames_per_sec;
            double value = fallback;
            if (!audio->edit->get_object_track_value(self_obj, filter_track_name, item, global_frame, &value))
                return fallback;
            return value;
        };

        double manual_tick_rate = (track_bpm.value > 0.0)
                                      ? (track_bpm.value * ms.parser.GetTPQN() / 60.0)
                                      : (120.0 * ms.parser.GetTPQN() / 60.0);
        if (sync_bpm == 2) {
            aviutl_bpm_list = get_all_bpm(audio->edit);
            aviutl_segments = build_aviutl_tempo_segments(aviutl_bpm_list, ms.parser.GetTPQN());
            aviutl_tick_at_zero = aviutl_cumulative_tick(aviutl_segments, 0.0);
        } else if (sync_bpm == 0 && self_obj && frames_per_sec > 0.0) {
            double end_time_sec = static_cast<double>(current_pos + total_samples) / audio->scene->sample_rate;
            if (host)
                end_time_sec += static_cast<double>(host->GetLatencySamples()) / audio->scene->sample_rate;
            double frame_len = 1.0 / frames_per_sec;
            double max_time_sec = std::max(0.0, std::min(end_time_sec + frame_len, time_total));
            const ManualTempoCache::Key tempo_key{
                frames_per_sec, time_total, track_bpm.value, static_cast<int32_t>(ms.parser.GetTPQN()),
                static_cast<int64_t>(audio->object->frame_s), (is_object ? 1 : 0) | (static_cast<int32_t>(audio->object->layer) << 1)
            };
            manual_segments = ms.manual_tempo.Build(tempo_key, max_time_sec, [&](double t) { return get_track_value_at(L"BPM", t, track_bpm.value); });
        }

        auto get_bpm_and_signature_at = [&](double time_sec, double& out_bpm, int32_t& out_num, int32_t& out_denom) {
            if (sync_bpm == 1) {
                out_bpm = ms.parser.GetBpmAtTime(time_sec);
                auto ts_evt = ms.parser.GetTimeSignatureAt(static_cast<uint32_t>(ms.parser.GetTickAtTime(time_sec)));
                if (ts_evt.numerator > 0 && ts_evt.denominator > 0) {
                    out_num = ts_evt.numerator;
                    out_denom = ts_evt.denominator;
                }
            } else if (sync_bpm == 2) {
                const BPM_INFO* bpm_info = get_bpm_info(aviutl_bpm_list, time_sec);
                if (bpm_info && bpm_info->tempo > 0) {
                    out_bpm = bpm_info->tempo;
                    Time_Signature sig = get_time_signature(*bpm_info);
                    out_num = sig.numerator;
                    out_denom = sig.denominator;
                } else {
                    out_bpm = track_bpm.value;
                }
            } else {
                out_bpm = get_track_value_at(L"BPM", time_sec, track_bpm.value);
            }
            if (out_bpm < 0.1) out_bpm = 0.1;
        };

        auto time_to_midi_tick = [&](double time_sec) -> int64_t {
            if (sync_bpm == 1)
                return ms.parser.GetTickAtTime(time_sec);
            if (sync_bpm == 2 && !aviutl_segments.empty())
                return static_cast<int64_t>(std::floor(aviutl_cumulative_tick(aviutl_segments, time_sec) - aviutl_tick_at_zero));
            if (sync_bpm == 0 && !manual_segments.empty())
                return static_cast<int64_t>(std::floor(aviutl_cumulative_tick(manual_segments, time_sec)));
            return static_cast<int64_t>(std::floor(time_sec * manual_tick_rate));
        };

        auto midi_tick_to_time = [&](double tick) -> double {
            if (sync_bpm == 1)
                return ms.parser.GetTimeAtTick(tick);
            if (sync_bpm == 2 && !aviutl_segments.empty())
                return aviutl_time_at_tick(aviutl_segments, tick + aviutl_tick_at_zero);
            if (sync_bpm == 0 && !manual_segments.empty())
                return aviutl_time_at_tick(manual_segments, tick);
            if (manual_tick_rate <= 0.0) return 0.0;
            return tick / manual_tick_rate;
        };

        get_bpm_and_signature_at(current_time_sec, bpm, ts_num, ts_denom);

        if (should_reset) {
            host->Reset(current_pos, bpm, ts_num, ts_denom);
            ms.last_active_note_owners.clear();

            {
                std::lock_guard<std::mutex> lock(g_notes_state_mutex);
                state = &g_notes_states[audio->object->effect_id];

                if (recv_id_val > 0) {
                    int32_t id_idx = std::clamp(recv_id_val - 1, 0, NotesManager::MAX_ID - 1);
                    std::lock_guard<std::mutex> note_lock(NotesManager::notes_mutexes[id_idx]);
                    const auto& note_data = NotesManager::notes[id_idx];

                    for (int32_t i = 0; i < NotesManager::MAX_PER_ID; i++) {
                        state->last_update_count[i] = note_data.update_count[i];
                        state->missed_count[i] = 0;
                        state->waiting_for_update[i] = true;
                    }
                } else {
                    *state = NotesState();
                }
            }
        }
        PluginManager::GetInstance().UpdateLastAudioState(effect_id, current_pos, audio->object->sample_num);

        std::vector<IAudioPluginHost::MidiEvent> realtime_midi_events;

        if (recv_id_val > 0 && !should_reset) {
            int32_t id_idx = std::clamp(recv_id_val - 1, 0, NotesManager::MAX_ID - 1);
            std::map<uint8_t, int64_t> current_note_owners;
            std::set<uint8_t> retrigger_notes;
            const int32_t ACTIVE_THRESHOLD = 2;
            const int32_t REMOVE_THRESHOLD = 4;

            {
                std::lock_guard<std::mutex> lock(NotesManager::notes_mutexes[id_idx]);
                auto& note_data = NotesManager::notes[id_idx];
                for (int32_t i = 0; i < NotesManager::MAX_PER_ID; i++) {
                    if (note_data.effect_id[i] != -1) {
                        bool updated = (note_data.update_count[i] != state->last_update_count[i]);
                        if (updated) {
                            state->last_update_count[i] = note_data.update_count[i];
                            state->missed_count[i] = 0;
                            state->waiting_for_update[i] = false;
                            uint8_t note_num = std::clamp(static_cast<int32_t>(note_data.number[i]), 0, 127);
                            current_note_owners[note_num] = note_data.effect_id[i];
                        } else {
                            if (state->waiting_for_update[i]) continue;
                            if (state->missed_count[i] < INT32_MAX) state->missed_count[i]++;
                            if (state->missed_count[i] >= REMOVE_THRESHOLD) note_data.effect_id[i] = -1;
                            if (state->missed_count[i] <= ACTIVE_THRESHOLD) {
                                uint8_t note_num = std::clamp(static_cast<int32_t>(note_data.number[i]), 0, 127);
                                current_note_owners[note_num] = note_data.effect_id[i];
                            }
                        }
                    } else {
                        state->missed_count[i] = 0;
                        state->waiting_for_update[i] = false;
                    }
                }
            }
            for (auto it = ms.last_active_note_owners.begin(); it != ms.last_active_note_owners.end(); ++it) {
                uint8_t note = it->first;
                int64_t old_id = it->second;
                auto curr_it = current_note_owners.find(note);
                if (curr_it == current_note_owners.end() || curr_it->second != old_id) {
                    realtime_midi_events.push_back({ 0, 0x80, note, 0 });
                    if (curr_it != current_note_owners.end() && curr_it->second != old_id) retrigger_notes.insert(note);
                }
            }
            for (const auto& pair : current_note_owners) {
                uint8_t note = pair.first;
                bool is_fresh = (ms.last_active_note_owners.find(note) == ms.last_active_note_owners.end());
                bool is_retrigger = (retrigger_notes.count(note) > 0);
                if (is_fresh) realtime_midi_events.push_back({ 0, 0x90, note, 100 });
                else if (is_retrigger) realtime_midi_events.push_back({ 1, 0x90, note, 100 });
            }
            ms.last_active_note_owners = current_note_owners;
        }

        int32_t processed = 0;
        bool realtime_events_sent = false;
        thread_local std::vector<IAudioPluginHost::MidiEvent> midi_events_for_block;

        while (processed < total_samples) {
            int32_t block_size = std::min(MAX_BLOCK_SIZE, total_samples - processed);
            int64_t current_block_pos = current_pos + processed;
            if (host) {
                int64_t lat = host->GetLatencySamples();
                current_block_pos += lat;
            }

            double time_start = static_cast<double>(current_block_pos) / audio->scene->sample_rate;
            double time_end = static_cast<double>(current_block_pos + block_size) / audio->scene->sample_rate;

            midi_events_for_block.clear();
            if (!realtime_events_sent && !realtime_midi_events.empty()) {
                for (auto& evt : realtime_midi_events) midi_events_for_block.push_back(evt);
                realtime_events_sent = true;
            }

            int64_t start_tick = 0;
            int64_t end_tick = 0;

            if (ms.parser.GetTPQN() > 0) {
                start_tick = time_to_midi_tick(time_start);
                end_tick = time_to_midi_tick(time_end);
                if (end_tick < start_tick) std::swap(start_tick, end_tick);

                const auto& all_events = ms.parser.GetEvents();
                auto it = std::lower_bound(all_events.begin(), all_events.end(), start_tick, [](const RawMidiEvent& e, int64_t tick) { return e.absoluteTick < tick; });

                for (; it != all_events.end(); ++it) {
                    if (it->absoluteTick >= end_tick) break;

                    int32_t delta_samples = 0;

                    double event_time_sec = midi_tick_to_time(static_cast<double>(it->absoluteTick));
                    double raw_delta = (event_time_sec - time_start) * audio->scene->sample_rate;
                    if (raw_delta > block_size) raw_delta = block_size;
                    delta_samples = static_cast<int32_t>(std::lround(raw_delta));

                    if (delta_samples < 0) delta_samples = 0;
                    if (delta_samples >= block_size) delta_samples = block_size - 1;

                    midi_events_for_block.push_back({ delta_samples, it->status, it->data1, it->data2 });
                }
            }

            double block_bpm = bpm;
            int32_t block_ts_num = ts_num;
            int32_t block_ts_denom = ts_denom;
            get_bpm_and_signature_at(time_start, block_bpm, block_ts_num, block_ts_denom);

            host->ProcessAudio(
                inL.data() + processed,
                inR.data() + processed,
                outL.data() + processed,
                outR.data() + processed,
                block_size,
                channels,
                current_block_pos,
                block_bpm,
                block_ts_num,
                block_ts_denom,
                midi_events_for_block);

            processed += block_size;
        }
        processed_by_host = true;
    }

    int32_t latency = 0;
    if (host) latency = host->GetLatencySamples();

    float* dryL = inL.data();
    float* dryR = inR.data();
    thread_local std::vector<float> delayedL;
    thread_local std::vector<float> delayedR;

    if (latency > 0) {
        if (std::ssize(delayedL) < total_samples) delayedL.resize(total_samples);
        if (channels >= 2 && std::ssize(delayedR) < total_samples) delayedR.resize(total_samples);
        {
            std::lock_guard<std::mutex> lock(g_delay_buffers_mutex);
            g_delay_buffers[instance_id].Process(inL.data(), channels >= 2 ? inR.data() : nullptr, delayedL.data(), delayedR.data(), total_samples, latency, MAX_BLOCK_SIZE * 2);
        }
        dryL = delayedL.data();
        if (channels >= 2) dryR = delayedR.data();
    }

    float wet_ratio = wet_val / 100.0f;
    float dry_ratio = 1.0f - wet_ratio;
    float vol_ratio = vol_val / 100.0f;

    if (processed_by_host) {
        if (apply_l) Avx2Utils::MixAudioAVX2(outL.data(), dryL, total_samples, wet_ratio, dry_ratio, vol_ratio);
        else Avx2Utils::ScaleBufferAVX2(outL.data(), dryL, total_samples, vol_ratio);
        if (channels >= 2) {
            if (apply_r) Avx2Utils::MixAudioAVX2(outR.data(), dryR, total_samples, wet_ratio, dry_ratio, vol_ratio);
            else Avx2Utils::ScaleBufferAVX2(outR.data(), dryR, total_samples, vol_ratio);
        }
    } else {
        float combined_scale = (apply_l ? (wet_ratio + dry_ratio) : 1.0f) * vol_ratio;
        Avx2Utils::ScaleBufferAVX2(outL.data(), dryL, total_samples, combined_scale);
        if (channels >= 2) {
            combined_scale = (apply_r ? (wet_ratio + dry_ratio) : 1.0f) * vol_ratio;
            Avx2Utils::ScaleBufferAVX2(outR.data(), dryR, total_samples, combined_scale);
        }
    }

    if (channels >= 1) audio->set_sample_data(outL.data(), 0);
    if (channels >= 2) audio->set_sample_data(outR.data(), 1);

    return true;
}

bool func_proc_audio_host(FILTER_PROC_AUDIO* audio) {
    return func_proc_audio_host_common(audio, false);
}

bool func_proc_audio_host_media(FILTER_PROC_AUDIO* audio) {
    return func_proc_audio_host_common(audio, true);
}

FILTER_PLUGIN_TABLE filter_plugin_table_host = {
    TYPE_AUDIO_FILTER_OBJECT,
    eap2::filter_name.c_str(),
    eap2::label.c_str(),
    gen_filter_info(FILTER_NAME),
    items_host.data(),
    nullptr,
    func_proc_audio_host,
    nullptr,
    nullptr
};

FILTER_PLUGIN_TABLE filter_plugin_table_host_media = {
    TYPE_AUDIO_MEDIA,
    eap2::filter_name_media.c_str(),
    eap2::label.c_str(),
    gen_filter_info(FILTER_NAME_MEDIA),
    items_host_media.data(),
    nullptr,
    func_proc_audio_host_media,
    nullptr,
    nullptr
};

FILTER_PLUGIN_TABLE filter_plugin_table_host_param_ex = {
    TYPE_AUDIO_FILTER_OBJECT,
    eap2::filter_name.c_str(),
    eap2::label.c_str(),
    gen_filter_info(FILTER_NAME),
    items_host_param_ex.data(),
    nullptr,
    func_proc_audio_host,
    nullptr,
    nullptr
};

FILTER_PLUGIN_TABLE filter_plugin_table_host_media_param_ex = {
    TYPE_AUDIO_MEDIA,
    eap2::filter_name_media.c_str(),
    eap2::label.c_str(),
    gen_filter_info(FILTER_NAME_MEDIA),
    items_host_media_param_ex.data(),
    nullptr,
    func_proc_audio_host_media,
    nullptr,
    nullptr
};
