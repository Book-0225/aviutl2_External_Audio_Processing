#include "AudioPluginFactory.h"
#include "Eap2Common.h"
#include "Eap2Config.h"
#include "MidiParser.h"
#include "StringUtils.h"

#include <algorithm>
#include <set>
#include <unordered_set>

COMMON_PLUGIN_TABLE common_plugin_table = {
    eap2::filter_name.c_str(),
    eap2::plugin_info.c_str(),
};

static constexpr std::array all_plugins{
    &filter_plugin_table_host,
    &filter_plugin_table_host_media,
    &filter_plugin_table_utility,
    &filter_plugin_table_eq,
    &filter_plugin_table_stereo,
    &filter_plugin_table_dynamics,
    &filter_plugin_table_spatial,
    &filter_plugin_table_modulation,
    &filter_plugin_table_distortion,
    &filter_plugin_table_maximizer,
    &filter_plugin_table_chain_send,
    &filter_plugin_table_chain_comp,
    &filter_plugin_table_chain_gate,
    &filter_plugin_table_chain_dyn_eq,
    &filter_plugin_table_chain_filter,
    &filter_plugin_table_reverb,
    &filter_plugin_table_phaser,
    &filter_plugin_table_generator,
    &filter_plugin_table_pitch_shift,
    &filter_plugin_table_autowah,
    &filter_plugin_table_deesser,
    &filter_plugin_table_spectral_gate,
    &filter_plugin_table_midi_visualizer,
    &filter_plugin_table_notes_send_media,
    &filter_plugin_table_midi_gen,
    &filter_plugin_table_convolution_reverb
};

static constexpr std::array tool_plugins{
    &filter_plugin_table_utility,
    &filter_plugin_table_eq,
    &filter_plugin_table_stereo,
    &filter_plugin_table_dynamics,
    &filter_plugin_table_spatial,
    &filter_plugin_table_modulation,
    &filter_plugin_table_distortion,
    &filter_plugin_table_maximizer,
    &filter_plugin_table_chain_send,
    &filter_plugin_table_chain_comp,
    &filter_plugin_table_chain_gate,
    &filter_plugin_table_chain_dyn_eq,
    &filter_plugin_table_chain_filter,
    &filter_plugin_table_reverb,
    &filter_plugin_table_phaser,
    &filter_plugin_table_generator,
    &filter_plugin_table_pitch_shift,
    &filter_plugin_table_autowah,
    &filter_plugin_table_deesser,
    &filter_plugin_table_spectral_gate,
    &filter_plugin_table_midi_visualizer,
    &filter_plugin_table_notes_send_media,
    &filter_plugin_table_midi_gen,
    &filter_plugin_table_convolution_reverb
};

static constexpr std::array host_plugins{
    &filter_plugin_table_host,
    &filter_plugin_table_host_media
};

static constexpr std::array chain_plugins{
    &filter_plugin_table_chain_send,
    &filter_plugin_table_chain_comp,
    &filter_plugin_table_chain_gate,
    &filter_plugin_table_chain_dyn_eq,
    &filter_plugin_table_chain_filter
};

HINSTANCE g_hinstance = nullptr;
EDIT_HANDLE* g_edit_handle = nullptr;
LOG_HANDLE* g_log_handle = nullptr;
CONFIG_HANDLE* g_config_handle = nullptr;
CACHE_HANDLE* g_cache_handle = nullptr;
HWND g_host_hwnd = nullptr;

std::mutex g_task_queue_mutex;
std::vector<std::function<void()>> g_main_thread_tasks;
std::vector<std::function<void()>> g_execution_queue;

constexpr UINT_PTR g_timer_id = 87655;
HWND g_hMessageWindow = nullptr;
const uint32_t WM_APP_EXECUTE_TASKS = WM_APP + 100;

LRESULT CALLBACK MessageWndProc(HWND hWnd, uint32_t msg, WPARAM wParam, LPARAM lParam) {
    if (msg == WM_APP_EXECUTE_TASKS) {
        std::vector<std::function<void()>> tasks_to_run;
        {
            std::lock_guard<std::mutex> lock(g_task_queue_mutex);
            if (!g_execution_queue.empty()) tasks_to_run.swap(g_execution_queue);
        }
        for (const auto& task : tasks_to_run) task();
        return 0;
    }
    return DefWindowProc(hWnd, msg, wParam, lParam);
}

void CALLBACK TimerProc(HWND, UINT, UINT_PTR, DWORD) {
    std::lock_guard<std::mutex> lock(g_task_queue_mutex);
    if (g_main_thread_tasks.empty()) return;

    g_execution_queue.insert(
        g_execution_queue.end(),
        std::make_move_iterator(g_main_thread_tasks.begin()),
        std::make_move_iterator(g_main_thread_tasks.end()));
    g_main_thread_tasks.clear();

    if (g_hMessageWindow) PostMessage(g_hMessageWindow, WM_APP_EXECUTE_TASKS, 0, 0);
}

template <typename T, size_t N>
std::vector<T> GetModule(const std::array<T, N>& plugins, const AppSettings& setting) {
    std::unordered_set<T> disable_set;
    auto add_if = [&](bool condition, auto target) {
        if (condition) {
            if constexpr (std::is_pointer_v<decltype(target)>) disable_set.insert(target);
            else disable_set.insert(std::begin(target), std::end(target));
        }
    };
    add_if(setting.module.all_tool_disable, tool_plugins);
    add_if(setting.module.host_disable, host_plugins);
    add_if(setting.module.chain_tool_disable, chain_plugins);
    add_if(setting.module.host_filter_disable, &filter_plugin_table_host);
    add_if(setting.module.host_media_disable, &filter_plugin_table_host_media);
    add_if(setting.module.auto_wah_disable, &filter_plugin_table_autowah);
    add_if(setting.module.chain_comp_disable, &filter_plugin_table_chain_comp);
    add_if(setting.module.chain_dynamic_eq_disable, &filter_plugin_table_chain_dyn_eq);
    add_if(setting.module.chain_filter_disable, &filter_plugin_table_chain_filter);
    add_if(setting.module.chain_gate_disable, &filter_plugin_table_chain_gate);
    add_if(setting.module.chain_send_disable, &filter_plugin_table_chain_send);
    add_if(setting.module.deesser_disable, &filter_plugin_table_deesser);
    add_if(setting.module.distortion_disable, &filter_plugin_table_distortion);
    add_if(setting.module.dynamics_disable, &filter_plugin_table_dynamics);
    add_if(setting.module.eq_disable, &filter_plugin_table_eq);
    add_if(setting.module.generator_disable, &filter_plugin_table_generator);
    add_if(setting.module.maximizer_disable, &filter_plugin_table_maximizer);
    add_if(setting.module.modulation_disable, &filter_plugin_table_modulation);
    add_if(setting.module.notes_send_disable, &filter_plugin_table_notes_send_media);
    add_if(setting.module.phaser_disable, &filter_plugin_table_phaser);
    add_if(setting.module.pitch_shift_disable, &filter_plugin_table_pitch_shift);
    add_if(setting.module.reverb_disable, &filter_plugin_table_reverb);
    add_if(setting.module.spatial_disable, &filter_plugin_table_spatial);
    add_if(setting.module.spectral_gate_disable, &filter_plugin_table_spectral_gate);
    add_if(setting.module.stereo_disable, &filter_plugin_table_stereo);
    add_if(setting.module.utility_disable, &filter_plugin_table_utility);
    add_if(setting.module.midi_gen_disable, &filter_plugin_table_midi_gen);
    std::vector<T> registry;
    registry.reserve(std::size(plugins));
    for (const auto& p : plugins)
        if (disable_set.find(p) == disable_set.end()) registry.push_back(p);
    if (setting.compat.use_new_generator) std::ranges::replace(registry, &filter_plugin_table_generator, &filter_plugin_table_generator2);
    if (setting.compat.use_new_reverb) std::ranges::replace(registry, &filter_plugin_table_reverb, &filter_plugin_table_reverb2);
    if (setting.vst.host_param_ex) {
        std::ranges::replace(registry, &filter_plugin_table_host, &filter_plugin_table_host_param_ex);
        std::ranges::replace(registry, &filter_plugin_table_host_media, &filter_plugin_table_host_media_param_ex);
    }
    if (setting.general.enable_experimental) {
        // expのやつをここで置き換え反映する
    }
    return registry;
}

BOOL APIENTRY DllMain(HINSTANCE hinst, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        g_hinstance = hinst;
        DisableThreadLibraryCalls(hinst);
    }
    return true;
}

void ToolCleanupResources() {
    CleanupSpectralGateResources();
    CleanupSpatialResources();
    CleanupReverbResources();
    CleanupReverbResources2();
    CleanupPitchShiftResources();
    CleanupPhaserResources();
    CleanupModulationResources();
    CleanupGeneratorResources();
    CleanupMaximizerResources();
    CleanupEQResources();
    CleanupDistortionResources();
    CleanupDeEsserResources();
    CleanupDynamicsResources();
    CleanupChainGateResources();
    CleanupChainFilterResources();
    CleanupChainDynEQResources();
    CleanupChainCompResources();
    CleanupAutoWahResources();
    CleanupMidiVisualizerResources();
    CleanupGeneratorResources2();
    CleanupMidiGeneratorResources();
    CleanupConvolutionReverbResources();
}

void func_proc_file_drop_plugin(EDIT_SECTION* edit, LPCWSTR file) {
    std::filesystem::path path = file;
    auto u8 = path.u8string();
    std::string utf8_path(u8.begin(), u8.end());
    EDIT_INFO* info = edit->info;
    int32_t layer = info->layer;
    int32_t frame = info->frame;
    int32_t layer_max = info->layer_max;
    std::wstring target_name = filter_plugin_table_host.name;
    int32_t mode = 1;
    edit->get_mouse_layer_frame(&layer, &frame);
    for (; layer <= layer_max; layer++)
        if (!edit->find_object(layer, frame))
            break;
    if (GetAsyncKeyState(VK_SHIFT) & 0x8000)
        mode = 0;
    else if (GetAsyncKeyState(VK_CONTROL) & 0x8000)
        mode = 2;
    if (mode == 1)
        target_name = filter_plugin_table_host_media.name;
    OBJECT_HANDLE obj = edit->create_object(target_name.c_str(), layer, frame, 30);
    if (!obj)
        return;
    if (mode == 0) {
        std::string alias = edit->get_object_alias(obj);
        edit->delete_object(obj);
        std::string target_name_str = StringUtils::WideToUtf8(target_name);
        std::string target = "[Object.0]\r\neffect.name=" + target_name_str;
        std::string replacement = std::format("[Object.0]\r\neffect.name={}\r\n[Object.1]\r\neffect.name={}", StringUtils::WideToUtf8(L"フィルタオブジェクト"), target_name_str);
        size_t pos = alias.find(target);
        if (pos != std::string::npos)
            alias.replace(pos, target.length(), replacement);
        obj = edit->create_object_from_alias(alias.c_str(), layer, frame, 30);
        if (!obj)
            return;
    }
    edit->set_object_item_value(obj, target_name.c_str(), L"プラグイン", utf8_path.c_str());
}

void func_proc_file_drop_midi(EDIT_SECTION* edit, LPCWSTR file) {
    std::filesystem::path path = file;
    auto u8 = path.u8string();
    std::string utf8_path(u8.begin(), u8.end());
    EDIT_INFO* info = edit->info;
    int32_t layer = info->layer;
    int32_t frame = info->frame;
    int32_t layer_max = info->layer_max;
    std::wstring target_name = filter_plugin_table_midi_gen.name;
    bool mode = false;
    edit->get_mouse_layer_frame(&layer, &frame);
    if (GetAsyncKeyState(VK_SHIFT) & 0x8000 || GetAsyncKeyState(VK_CONTROL) & 0x8000) {
        target_name = filter_plugin_table_midi_visualizer.name;
        mode = true;
    }

    int32_t length = 30;
    bool lengthCalculated = false;
    MidiParser parser;
    if (parser.Load(path)) {
        double seconds = parser.GetDurationSeconds();
        if (seconds > 0.0) {
            double fps = static_cast<double>(info->rate) / static_cast<double>(info->scale);
            length = std::max<int32_t>(1, static_cast<int32_t>(std::ceil(seconds * fps)));
            lengthCalculated = true;
        }
    }

    const int32_t lastFrame = frame + length - 1;
    for (; layer <= layer_max; layer++) {
        OBJECT_HANDLE next = edit->find_object(layer, frame);
        if (!next)
            break;
        if (edit->get_object_layer_frame(next).start > lastFrame)
            break;
    }

    OBJECT_HANDLE obj = edit->create_object(target_name.c_str(), layer, frame, length);
    if (!obj)
        return;
    edit->set_object_item_value(obj, target_name.c_str(), mode ? L"MIDI File" : L"MIDIファイル", utf8_path.c_str());
    if (lengthCalculated)
        edit->set_object_item_value(obj, target_name.c_str(), L"BPMの同期", "MIDIにBPMを同期");
    if (mode) {
        edit->set_object_item_value(obj, target_name.c_str(), L"幅", std::to_string(info->width).c_str());
        edit->set_object_item_value(obj, target_name.c_str(), L"高さ", std::to_string(info->height).c_str());
    }
}

std::filesystem::path select_midi_file() {
    OPENFILENAMEW ofn{};
    ofn.lStructSize = sizeof(ofn);
    ofn.hwndOwner = g_host_hwnd;
    ofn.lpstrFilter =
        L"MIDIファイル (*.mid;*.midi)\0*.mid;*.midi\0"
        L"すべてのファイル (*.*)\0*.*\0";
    ofn.lpstrTitle = L"MIDIファイルを選択";
    ofn.Flags = OFN_FILEMUSTEXIST | OFN_PATHMUSTEXIST | OFN_NOCHANGEDIR;
    std::wstring buf(MAX_PATH, L'\0');
    for (;;) {
        ofn.lpstrFile = buf.data();
        ofn.nMaxFile = static_cast<DWORD>(buf.size());
        if (GetOpenFileNameW(&ofn))
            return buf.data();
        const DWORD error = CommDlgExtendedError();
        if (error != FNERR_BUFFERTOOSMALL)
            return {};
        buf.resize(*reinterpret_cast<const WORD*>(buf.data()));
    }
}

bool process_object(EDIT_SECTION* edit, OBJECT_HANDLE obj, const std::filesystem::path& path, std::set<std::wstring>& errors) {
    if (!std::filesystem::is_regular_file(path)) {
        errors.emplace(TrText(L"有効なMIDIファイルが設定されていません"));
        return false;
    }
    MidiParser parser;
    if (!parser.Load(path)) {
        errors.emplace(TrText(L"MIDIファイルの読み込みに失敗しました"));
        return false;
    }
    const double seconds = parser.GetDurationSeconds();
    if (seconds <= 0.0) {
        errors.emplace(TrText(L"MIDIファイルの解析に失敗しました"));
        return false;
    }
    const int32_t length = std::max<int32_t>(1, static_cast<int32_t>(std::ceil(seconds * edit->info->rate / edit->info->scale)));
    const OBJECT_LAYER_FRAME lf = edit->get_object_layer_frame(obj);
    int32_t lastFrame = lf.start + length - 1;
    bool collision = false;
    const OBJECT_HANDLE next = edit->find_object(lf.layer, lf.end + 1);
    if (next && edit->get_object_layer_frame(next).start <= lastFrame) {
        collision = true;
        lastFrame = edit->get_object_layer_frame(next).start - 1;
    }
    if (!edit->move_object_section(obj, edit->get_object_section_num(obj), lastFrame)) {
        errors.emplace(TrText(L"長さ変更の適用に失敗しました"));
        return false;
    }
    if (collision) {
        errors.emplace(TrText(L"後ろのオブジェクトと衝突しました"));
        return false;
    }
    return true;
}

bool parse_and_process_object(EDIT_SECTION* edit, OBJECT_HANDLE obj, std::set<std::wstring>& errors) {
    const EFFECT_HANDLE effect = edit->get_effect_handle(obj, 0);
    if (!effect) {
        errors.emplace(TrText(L"エフェクトの取得に失敗しました"));
        return false;
    }
    const LPCWSTR raw_name = edit->get_effect_name(effect);
    if (!raw_name) {
        errors.emplace(TrText(L"エフェクトの取得に失敗しました"));
        return false;
    }
    const std::wstring_view effect_name = raw_name;
    if (std::ranges::contains(std::array{ std::wstring_view{ filter_plugin_table_host_media.name }, std::wstring_view{ filter_plugin_table_midi_gen.name }, std::wstring_view{ filter_plugin_table_midi_visualizer.name } }, effect_name)) {
        const std::wstring target = effect_name != filter_plugin_table_midi_gen.name ? L"MIDI File" : L"MIDIファイル";
        LPCSTR value = edit->get_effect_item_value(effect, target.c_str());
        const std::filesystem::path path = value ? std::filesystem::path(reinterpret_cast<const char8_t*>(value)) : std::filesystem::path{};
        if (process_object(edit, obj, path, errors))
            return true;
    }
    errors.emplace(TrText(L"対応エフェクトが見つかりません"));
    return false;
}

void show_process_result(int32_t cnt, int32_t total, const std::set<std::wstring>& errors) {
    if (!errors.empty()) {
        std::set<std::wstring>::const_iterator it = errors.begin();
        std::wstring message;
        if (total > 1) message += L"・";
        message += *it;
        it++;
        for (; it != errors.end(); ++it) message += L"\n・" + *it;
        if (total > 1)
            message = std::format(L"{}\n{}\n{} / {}", TrText(L"一部が失敗しました"), message, cnt, total);
        DbgMessage(message.c_str());
    }
}

void set_midi_length_from_effect_multiple(EDIT_SECTION* edit) {
    const int32_t objs = edit->get_selected_object_num();
    std::set<std::wstring> errors;
    int32_t cnt = 0;
    if (objs < 1) {
        errors.emplace(TrText(L"オブジェクトの取得に失敗しました"));
        show_process_result(cnt, 1, errors);
        return;
    }
    for (int32_t i = 0; i < objs; i++) {
        const OBJECT_HANDLE obj = edit->get_selected_object(i);
        if (!obj) continue;
        if (parse_and_process_object(edit, obj, errors))
            cnt++;
    }
    show_process_result(cnt, objs, errors);
}

void set_midi_length_from_file_multiple(EDIT_SECTION* edit) {
    std::set<std::wstring> errors;
    const int32_t objs = edit->get_selected_object_num();
    std::vector<OBJECT_HANDLE> object_handles;
    object_handles.reserve(objs);
    for (int32_t i = 0; i < objs; i++) {
        OBJECT_HANDLE obj = edit->get_selected_object(i);
        if (!obj) continue;
        object_handles.push_back(obj);
    }
    if (object_handles.size() < 1) {
        errors.emplace(TrText(L"オブジェクトの取得に失敗しました"));
        show_process_result(0, 1, errors);
        return;
    }
    std::filesystem::path path = select_midi_file();
    if (path.empty()) {
        errors.emplace(TrText(L"ファイルの取得に失敗しました"));
        show_process_result(0, 1, errors);
        return;
    }
    int32_t cnt = 0;
    for (const OBJECT_HANDLE obj : object_handles) {
        if (!obj) continue;
        if (process_object(edit, obj, path, errors))
            cnt++;
    }
    show_process_result(cnt, objs, errors);
}

void set_midi_length_from_effect_single(EDIT_SECTION* edit, OBJECT_HANDLE obj, LPCWSTR, LPCWSTR) {
    std::set<std::wstring> errors;
    if (!parse_and_process_object(edit, obj, errors))
        show_process_result(0, 1, errors);
}

void set_midi_length_from_file_single(EDIT_SECTION* edit, OBJECT_HANDLE obj, LPCWSTR, LPCWSTR) {
    std::filesystem::path path = select_midi_file();
    std::set<std::wstring> errors;
    if (path.empty()) {
        errors.emplace(TrText(L"ファイルの取得に失敗しました"));
        show_process_result(0, 1, errors);
        return;
    }
    if (!process_object(edit, obj, path, errors))
        show_process_result(0, 1, errors);
}

EXTERN_C __declspec(dllexport) bool InitializePlugin(DWORD version) {
    // RequiredVersion()実装前のバージョン用
    if (version < 2003300) {
        std::wstring message = std::format(L"AviUtl2のバージョンが古すぎます。\n最低バージョン: {:d}", eap2::minimum_version);
        MessageBoxW(nullptr, message.c_str(), L"EAP2 Error", MB_OK | MB_ICONERROR);
        return false;
    }
    if (version < eap2::minimum_version)
        return true;

    LoadConfig();

    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) {
        DbgMessage(TrText(L"COM 初期化に失敗しました。"), LOG_ERROR);
        return false;
    }

    if (!AudioPluginFactory::Initialize(g_hinstance)) {
        CoUninitialize();
        DbgMessage(TrText(L"Audio Plugin Factory の初期化に失敗しました。"), LOG_ERROR);
        return false;
    }

    WNDCLASSW wc = {};
    wc.lpfnWndProc = MessageWndProc;
    wc.hInstance = g_hinstance;
    wc.lpszClassName = eap2::EAP2_MW_CLASS;
    if (!RegisterClassW(&wc)) {
        AudioPluginFactory::Uninitialize();
        CoUninitialize();
        return false;
    }

    g_hMessageWindow = CreateWindowW(wc.lpszClassName, L"EAP2 Message Window", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, g_hinstance, nullptr);
    if (!g_hMessageWindow) {
        UnregisterClassW(eap2::EAP2_MW_CLASS, g_hinstance);
        AudioPluginFactory::Uninitialize();
        CoUninitialize();
        DbgMessage(TrText(L"メッセージウィンドウの作成に失敗しました。"), LOG_ERROR);
        return false;
    }

    SetTimer(nullptr, g_timer_id, 50, TimerProc);
    DbgPrint(TrText(L"EAP2の初期化に成功しました。"), LOG_INFO);
    return true;
}

EXTERN_C __declspec(dllexport) void UninitializePlugin() {
    KillTimer(nullptr, g_timer_id);

    if (g_hMessageWindow) {
        DestroyWindow(g_hMessageWindow);
        g_hMessageWindow = nullptr;
    }
    UnregisterClassW(eap2::EAP2_MW_CLASS, g_hinstance);
    CleanupMainFilterResources();
    AudioPluginFactory::Uninitialize();
    CoUninitialize();

    // SaveConfig(); 将来的にAviUtl内で設定を変更出来るようにした時用

    DbgPrint(TrText(L"EAP2 の終了処理が完了しました。"), LOG_INFO);
}

EXTERN_C __declspec(dllexport) void InitializeLogger(LOG_HANDLE* logger) {
    g_log_handle = logger;
}

EXTERN_C __declspec(dllexport) void InitializeConfig(CONFIG_HANDLE* handle) {
    g_config_handle = handle;
}

EXTERN_C __declspec(dllexport) void InitializeCache(CACHE_HANDLE* cache) {
    g_cache_handle = cache;
}

EXTERN_C __declspec(dllexport) COMMON_PLUGIN_TABLE* GetCommonPluginTable(void) {
    return &common_plugin_table;
}

EXTERN_C __declspec(dllexport) void RegisterPlugin(HOST_APP_TABLE* host) {
    if (!settings.general.disable_dropin) {
        host->register_file_drop_handler(TrTextPersist(L"EAP2でVST3/CLAPファイルをフィルタオブジェクトとして追加(Ctrlでフィルタ効果, Shiftでメディアオブジェクト)"), L"Audio Plugins (*.vst3;*.clap)\0*.vst3;*.clap\0", &func_proc_file_drop_plugin);
        host->register_file_drop_handler(TrTextPersist(L"EAP2でMIDIファイルを再生用オブジェクトとして追加(CtrlまたはShiftで表示用オブジェクト)"), L"MIDI File (*.mid)\0*.mid;*.midi\0", &func_proc_file_drop_midi);
    }
    if (!settings.general.disable_object_menu) {
        host->register_object_menu(L"EAP2\\MIDIに長さを合わせる(EAP2の対応エフェクトから)", set_midi_length_from_effect_multiple);
        host->register_object_menu(L"EAP2\\MIDIに長さを合わせる(MIDIファイルを指定)", set_midi_length_from_file_multiple);
        host->register_object_item_menu(L"EAP2\\MIDIに長さを合わせる(EAP2の対応エフェクトから)", true, set_midi_length_from_effect_single);
        host->register_object_item_menu(L"EAP2\\MIDIに長さを合わせる(MIDIファイルを指定)", true, set_midi_length_from_file_single);
    }
    host->register_config_menu(L"EAP2の設定を再読込", [](HWND hwnd, HINSTANCE dllhinst) {
        if (MessageBoxW(hwnd, TrText(L"EAP2の設定を再読込しますか？(一部は再起動後に反映)"), TrText(L"EAP2 設定再読込"), MB_OKCANCEL | MB_ICONINFORMATION | MB_DEFBUTTON2) == IDOK) ReloadConfig();
    });
    host->register_config_menu(L"EAP2の設定をリセット", [](HWND hwnd, HINSTANCE dllhinst) {
        if (MessageBoxW(hwnd, TrText(L"EAP2の設定をリセットしますか？(再起動後に反映)"), TrText(L"EAP2 設定リセット"), MB_OKCANCEL | MB_ICONWARNING | MB_DEFBUTTON2) == IDOK) ResetConfig();
    });
    host->register_config_menu(L"EAP2の設定を開く", [](HWND hwnd, HINSTANCE dllhinst) { OpenConfig(); });
    for (auto& plugin : GetModule(all_plugins, settings)) host->register_filter_plugin(plugin);
    host->register_project_save_handler(func_project_save);
    host->register_project_load_handler(func_project_load);
    host->register_clear_cache_handler([](EDIT_SECTION* edit) { CleanupMainFilterResources(); });
    g_edit_handle = host->create_edit_handle();
    g_host_hwnd = g_edit_handle->get_host_app_window();
    if (!(settings.module.host_disable || (settings.module.host_filter_disable && settings.module.host_media_disable)))
        host->register_object_item_menu(L"EAP2\\パラメータを選択して割り当て", false, HandleAssignParamMenu);
    if (!settings.module.all_tool_disable && !settings.module.analyzer_disable)
        Register_Analyzer(host);
    std::filesystem::path base_path = GetDllPath().parent_path();
    std::filesystem::path file_path = std::filesystem::path("GCMZDrops/GCMZScript/midi2EAP2.lua");
    if (!settings.compat.disable_compatibility_issue_notify && !settings.general.disable_dropin && (std::filesystem::is_regular_file(base_path / file_path) || std::filesystem::is_regular_file(base_path.parent_path() / file_path)))
        DbgMessage(TrText(L"midi2EAP2はEAP2の標準投込機能と干渉する場合があります。\nmidi2EAP2を削除し、EAP2標準投込機能を利用することをお勧めします。\nこの表示はEAP2の設定で無効化出来ます。"), LOG_INFO);
}

EXTERN_C __declspec(dllexport) DWORD RequiredVersion() {
    return eap2::minimum_version;
}
