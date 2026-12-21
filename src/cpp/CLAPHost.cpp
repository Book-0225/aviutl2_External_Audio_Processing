#include "ClapHost.h"

#include "Eap2Common.h"
#include "Eap2Config.h"
#include "HostCommon.h"
#include "StringUtils.h"
#include "clap/all.h" // IWYU pragma: keep

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstring>
#include <filesystem>
#include <memory>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>
#include <windows.h>

static void ClapLog(LOG_TYPE log_type) {
    std::wstring message = L"CLAP ";
    switch (log_type) {
        case LOG_NONE:
        case LOG_VERBOSE:
        case LOG_INFO:
            return;
        case LOG_WARN:
            message += L"Warn";
            break;
        case LOG_ERROR:
            message += L"Error";
            break;
        default:
            return;
    }
    DbgPrint(message, log_type);
}

struct ClapHost::Impl {
    Impl(HINSTANCE hInst);
    ~Impl();

    bool LoadPlugin(const std::filesystem::path& path, double sampleRate, int32_t blockSize);
    void ProcessAudio(const float* inL, const float* inR, float* outL, float* outR, int32_t numSamples, int32_t numChannels, const std::vector<MidiEvent>& midiEvents);
    void Reset(int64_t currentSampleIndex, double bpm, int32_t timeSigNum, int32_t timeSigDenom) const;
    void ShowGui();
    void HideGui();
    std::string GetState() const;
    bool SetState(const std::string& state_b64) const;
    void ReleasePlugin();
    void Cleanup();
    bool GuiResize(uint32_t width, uint32_t height) const;
    int32_t GetParameterCount() const;
    bool GetParameterInfo(int32_t index, IAudioPluginHost::ParameterInfo& info) const;
    uint32_t GetParameterID(int32_t index) const;
    int32_t GetLatencySamples() const;
    int32_t GetLastTouchedParamID();
    void SetParameter(uint32_t paramId, float value);
    std::filesystem::path m_pluginPath;
    bool m_isGuiVisible = false;

    clap_host host = {};
    HINSTANCE hInstance;
    HMODULE hModule = nullptr;
    const clap_plugin_entry* entry = nullptr;
    const clap_plugin* plugin = nullptr;
    const clap_plugin_state* extState = nullptr;
    const clap_plugin_gui* extGui = nullptr;
    const clap_plugin_params* extParams = nullptr;
    const clap_plugin_latency* extLatency = nullptr;
    bool isReady = false;
    bool entryInited = false;
    bool activated = false;
    bool processing = false;
    bool guiCreated = false;
    int64_t steadyTime = 0;
    uint32_t processErrors = 0;
    mutable std::recursive_mutex mtx;
    std::atomic<int32_t> lastTouchedParamID{ -1 };

    struct ParamMeta {
        double minValue = 0.0;
        double maxValue = 1.0;
        bool stepped = false;
        void* cookie = nullptr;
    };

    std::mutex paramMutex;
    std::unordered_map<uint32_t, ParamMeta> paramMeta;
    host::LatestParamQueue<uint32_t, double> pendingParams;
    uint32_t noteDialects = 0;

    union ClapEvent {
        clap_event_header_t header;
        clap_event_note_t note;
        clap_event_midi_t midi;
        clap_event_param_value_t param;
    };

    std::vector<ClapEvent> inEvents;
    clap_input_events_t inList = {};
    clap_output_events_t outList = {};
    void RebuildParamMeta();
    void QueryNoteDialects();
    void AppendEvent(const ClapEvent& e);
    void AppendMidiEvent(const MidiEvent& me, int32_t numSamples);

    HWND guiWindow = nullptr;
    double currentSampleRate = 44100.0;
    int32_t currentBlockSize = 1024;

    void SetSampleRate(double newRate) {
        std::lock_guard<std::recursive_mutex> lock(mtx);
        if (std::abs(currentSampleRate - newRate) < 0.1) return;
        currentSampleRate = newRate;
        if (!isReady || !plugin) return;

        if (processing && plugin->stop_processing) plugin->stop_processing(plugin);
        processing = false;
        if (activated) plugin->deactivate(plugin);
        activated = false;
        steadyTime = 0;
        if (plugin->activate(plugin, currentSampleRate, currentBlockSize, currentBlockSize)) {
            activated = true;
            if (plugin->start_processing) processing = plugin->start_processing(plugin);
        } else {
            ClapLog(LOG_WARN);
            DbgPrint(L"[CLAP] re-activate failed after sample-rate change; bypassing", LOG_VERBOSE);
            isReady = false;
        }
    }
};

static constexpr clap_host_log s_clap_log = {
    [](const clap_host_t*, clap_log_severity severity, const char* msg) {
        LOG_TYPE type = LOG_VERBOSE;
        switch (severity) {
            case CLAP_LOG_DEBUG:
                type = LOG_VERBOSE;
                break;
            case CLAP_LOG_INFO:
                type = LOG_INFO;
                break;
            case CLAP_LOG_WARNING:
                type = LOG_WARN;
                break;
            case CLAP_LOG_ERROR:
            case CLAP_LOG_FATAL:
                type = LOG_ERROR;
                break;
            default:
                break;
        }
        DbgPrint(L"[CLAP]" + StringUtils::Utf8ToWide(msg ? msg : ""), type);
    }
};

static constexpr clap_host_gui s_clap_gui = {
    [](const clap_host_t*) {},
    [](const clap_host_t* h, uint32_t width, uint32_t height) -> bool {
        auto self = static_cast<ClapHost::Impl*>(h->host_data);
        if (self->guiWindow && IsWindow(self->guiWindow)) {
            RECT rc = { 0, 0, static_cast<LONG>(width), static_cast<LONG>(height) };
            AdjustWindowRect(&rc, GetWindowLong(self->guiWindow, GWL_STYLE), FALSE);
            SetWindowPos(self->guiWindow, nullptr, 0, 0, rc.right - rc.left, rc.bottom - rc.top, SWP_NOMOVE | SWP_NOZORDER);
            return true;
        }
        return false;
    },
    [](const clap_host_t* h) -> bool {
        auto self = static_cast<ClapHost::Impl*>(h->host_data);
        if (!self->guiWindow || !IsWindow(self->guiWindow)) return false;
        ShowWindow(self->guiWindow, SW_SHOW);
        return true;
    },
    [](const clap_host_t* h) -> bool {
        auto self = static_cast<ClapHost::Impl*>(h->host_data);
        if (!self->guiWindow || !IsWindow(self->guiWindow)) return false;
        ShowWindow(self->guiWindow, SW_HIDE);
        return true;
    },
    [](const clap_host_t*, bool) {}
};

static constexpr clap_host_params s_clap_params = {
    [](const clap_host_t*, clap_param_rescan_flags) {},
    [](const clap_host_t*, clap_id, clap_param_clear_flags) {},
    [](const clap_host_t*) {}
};

static const void* ClapHost_GetExtension(const clap_host_t* host, const char* id) {
    if (!id) return nullptr;
    if (strcmp(id, CLAP_EXT_LOG) == 0) return &s_clap_log;
    if (strcmp(id, CLAP_EXT_GUI) == 0) return &s_clap_gui;
    if (strcmp(id, CLAP_EXT_PARAMS) == 0) return &s_clap_params;
    return nullptr;
}

static uint32_t ClapInEventsSize(const clap_input_events_t* list);
static const clap_event_header_t* ClapInEventsGet(const clap_input_events_t* list, uint32_t index);
static bool ClapOutEventsPush(const clap_output_events_t* list, const clap_event_header_t* header);

ClapHost::Impl::Impl(HINSTANCE hInst) : hInstance(hInst), isReady(false) {
    host.clap_version = CLAP_VERSION;
    host.host_data = this;
    host.name = "AviUtl2 CLAP Host";
    host.vendor = "BOOK25";
    host.url = "https://example.com";
    host.version = "1.0.0";
    host.get_extension = ClapHost_GetExtension;
    host.request_restart = [](const clap_host_t*) {};
    host.request_process = [](const clap_host_t*) {};
    host.request_callback = [](const clap_host_t*) {};
    inEvents.reserve(512);
    inList = { this, ClapInEventsSize, ClapInEventsGet };
    outList = { this, ClapOutEventsPush };
}

static uint32_t ClapInEventsSize(const clap_input_events_t* list) {
    return static_cast<uint32_t>(static_cast<const ClapHost::Impl*>(list->ctx)->inEvents.size());
}

static const clap_event_header_t* ClapInEventsGet(const clap_input_events_t* list, uint32_t index) {
    const auto* self = static_cast<const ClapHost::Impl*>(list->ctx);
    return index < self->inEvents.size() ? &self->inEvents[index].header : nullptr;
}

static bool ClapOutEventsPush(const clap_output_events_t* list, const clap_event_header_t* header) {
    auto* self = static_cast<ClapHost::Impl*>(list->ctx);
    if (!header || header->space_id != CLAP_CORE_EVENT_SPACE_ID) return true;
    clap_id id = CLAP_INVALID_ID;
    if (header->type == CLAP_EVENT_PARAM_GESTURE_BEGIN && header->size >= sizeof(clap_event_param_gesture_t)) {
        id = reinterpret_cast<const clap_event_param_gesture_t*>(header)->param_id;
    } else if (header->type == CLAP_EVENT_PARAM_VALUE && (header->flags & CLAP_EVENT_IS_LIVE) && header->size >= sizeof(clap_event_param_value_t)) {
        id = reinterpret_cast<const clap_event_param_value_t*>(header)->param_id;
    }
    if (id != CLAP_INVALID_ID) self->lastTouchedParamID = static_cast<int32_t>(id);
    return true;
}

static clap_process_status SafeClapProcess(const clap_plugin* plugin, const clap_process* process) {
#ifdef _MSC_VER
    __try {
        return plugin->process(plugin, process);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return CLAP_PROCESS_ERROR;
    }
#else
    try {
        return plugin->process(plugin, process);
    } catch (...) {
        return CLAP_PROCESS_ERROR;
    }
#endif
}

bool ClapHost::Impl::LoadPlugin(const std::filesystem::path& path, double sampleRate, int32_t blockSize) {
    std::lock_guard<std::recursive_mutex> lock(mtx);
    ReleasePlugin();
    currentSampleRate = sampleRate;
    currentBlockSize = blockSize;

    std::wstring wpath = path.wstring();

    hModule = LoadLibraryW(wpath.c_str());
    if (!hModule) return false;

    const clap_plugin_entry_t* entry_proc = reinterpret_cast<const clap_plugin_entry_t*>(GetProcAddress(hModule, "clap_plugin_entry"));
    if (!entry_proc) entry_proc = reinterpret_cast<const clap_plugin_entry_t*>(GetProcAddress(hModule, "clap_entry"));
    if (!entry_proc || !clap_version_is_compatible(entry_proc->clap_version) || !entry_proc->init(path.string().c_str())) {
        ReleasePlugin();
        return false;
    }
    entry = entry_proc;
    entryInited = true;

    const clap_plugin_factory_t* factory = reinterpret_cast<const clap_plugin_factory_t*>(entry->get_factory(CLAP_PLUGIN_FACTORY_ID));
    if (!factory || factory->get_plugin_count(factory) == 0) {
        ReleasePlugin();
        return false;
    }

    const clap_plugin_descriptor_t* desc = factory->get_plugin_descriptor(factory, 0);
    if (!desc || !desc->id) {
        ReleasePlugin();
        return false;
    }
    plugin = factory->create_plugin(factory, &host, desc->id);
    if (!plugin || !plugin->init(plugin)) {
        ReleasePlugin();
        return false;
    }

    extState = reinterpret_cast<const clap_plugin_state*>(plugin->get_extension(plugin, CLAP_EXT_STATE));
    extGui = reinterpret_cast<const clap_plugin_gui*>(plugin->get_extension(plugin, CLAP_EXT_GUI));
    extParams = reinterpret_cast<const clap_plugin_params*>(plugin->get_extension(plugin, CLAP_EXT_PARAMS));
    extLatency = reinterpret_cast<const clap_plugin_latency*>(plugin->get_extension(plugin, CLAP_EXT_LATENCY));

    if (extParams) DbgPrint(L"[CLAP] params extension available", LOG_VERBOSE);
    if (extLatency) DbgPrint(L"[CLAP] latency extension available", LOG_VERBOSE);

    if (!plugin->activate(plugin, sampleRate, blockSize, blockSize)) {
        ReleasePlugin();
        return false;
    }
    activated = true;
    if (plugin->start_processing) {
        processing = plugin->start_processing(plugin);
        if (!processing) {
            ClapLog(LOG_WARN);
            DbgPrint(L"[CLAP] start_processing returned false; continuing", LOG_VERBOSE);
        }
    }
    steadyTime = 0;
    RebuildParamMeta();
    QueryNoteDialects();
    isReady = true;
    m_pluginPath = path;
    return true;
}

void ClapHost::Impl::ReleasePlugin() {
    std::lock_guard<std::recursive_mutex> lock(mtx);
    HideGui();
    if (plugin) {
        if (processing && plugin->stop_processing) plugin->stop_processing(plugin);
        if (activated) plugin->deactivate(plugin);
        plugin->destroy(plugin);
    }
    plugin = nullptr;
    processing = false;
    activated = false;
    extState = nullptr;
    extGui = nullptr;
    extParams = nullptr;
    extLatency = nullptr;
    if (entry && entryInited) entry->deinit();
    entry = nullptr;
    entryInited = false;
    if (hModule) FreeLibrary(hModule);
    hModule = nullptr;
    isReady = false;
    m_pluginPath.clear();
    m_isGuiVisible = false;
    guiCreated = false;
    lastTouchedParamID = -1;
    steadyTime = 0;
    processErrors = 0;
    noteDialects = 0;
    {
        std::lock_guard<std::mutex> plock(paramMutex);
        paramMeta.clear();
        pendingParams.Clear();
    }
    inEvents.clear();
}

void ClapHost::Impl::ProcessAudio(const float* inL, const float* inR, float* outL, float* outR, int32_t numSamples, int32_t numChannels, const std::vector<MidiEvent>& midiEvents) {
    std::lock_guard<std::recursive_mutex> lock(mtx);

    auto passthrough = [&] {
        if (numSamples <= 0) return;
        const size_t bytes = static_cast<size_t>(numSamples) * sizeof(float);
        if (inL && outL && outL != inL) memmove(outL, inL, bytes);
        if (numChannels > 1 && inR && outR && outR != inR) memmove(outR, inR, bytes);
    };

    if (!isReady || !plugin || numSamples <= 0 || numChannels <= 0) {
        passthrough();
        return;
    }

    clap_process process = {};
    process.steady_time = steadyTime;
    steadyTime += numSamples;
    process.frames_count = static_cast<uint32_t>(numSamples);
    inEvents.clear();
    {
        std::lock_guard<std::mutex> plock(paramMutex);
        for (const auto& pc : pendingParams.Entries()) {
            const auto it = paramMeta.find(pc.id);
            ClapEvent e = {};
            e.param.header = { sizeof(clap_event_param_value_t), 0, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_PARAM_VALUE, 0 };
            e.param.param_id = pc.id;
            e.param.cookie = (it != paramMeta.end()) ? it->second.cookie : nullptr;
            e.param.note_id = -1;
            e.param.port_index = -1;
            e.param.channel = -1;
            e.param.key = -1;
            e.param.value = pc.value;
            inEvents.push_back(e);
        }
        pendingParams.Clear();
    }
    if (noteDialects != 0)
        for (const auto& me : midiEvents) AppendMidiEvent(me, numSamples);
    process.in_events = &inList;
    process.out_events = &outList;

    const float* inputs[2] = { inL, inR };
    float* outputs[2] = { outL, outR };

    clap_audio_buffer in_buf = {};
    in_buf.data32 = const_cast<float**>(inputs);
    in_buf.channel_count = static_cast<uint32_t>(std::min(numChannels, 2));

    clap_audio_buffer out_buf = {};
    out_buf.data32 = outputs;
    out_buf.channel_count = static_cast<uint32_t>(std::min(numChannels, 2));

    process.audio_inputs_count = 1;
    process.audio_outputs_count = 1;
    process.audio_inputs = &in_buf;
    process.audio_outputs = &out_buf;

    if (SafeClapProcess(plugin, &process) == CLAP_PROCESS_ERROR) {
        passthrough();
        if (processErrors++ % 1000 == 0) {
            ClapLog(LOG_ERROR);
            DbgPrint(L"[CLAP] process() failed (exception / access violation / CLAP_PROCESS_ERROR); passing the input through", LOG_VERBOSE);
        }
    }
}

void ClapHost::Impl::Reset(int64_t currentSampleIndex, double bpm, int32_t timeSigNum, int32_t timeSigDenom) const {
    std::lock_guard<std::recursive_mutex> lock(mtx);
    if (isReady && plugin && plugin->reset) plugin->reset(plugin);
}

static LRESULT CALLBACK ClapHostGuiProc(HWND hWnd, uint32_t msg, WPARAM wp, LPARAM lp) {
    ClapHost::Impl* self = reinterpret_cast<ClapHost::Impl*>(GetWindowLongPtr(hWnd, GWLP_USERDATA));
    if (msg == WM_CREATE) {
        self = reinterpret_cast<ClapHost::Impl*>((reinterpret_cast<CREATESTRUCT*>(lp))->lpCreateParams);
        SetWindowLongPtr(hWnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
    }
    switch (msg) {
        case WM_CLOSE:
            return 0;

        case WM_DESTROY:
            if (self) {
                if (self->guiCreated && self->plugin && self->extGui) self->extGui->destroy(self->plugin);
                self->guiCreated = false;
                self->guiWindow = nullptr;
                self->m_isGuiVisible = false;
            }
            break;
        default:
            break;
    }
    return DefWindowProc(hWnd, msg, wp, lp);
}

void ClapHost::Impl::ShowGui() {
    std::lock_guard<std::recursive_mutex> lock(mtx);
    if (guiWindow && IsWindow(guiWindow)) {
        ShowWindow(guiWindow, SW_SHOW);
        SetForegroundWindow(guiWindow);
        m_isGuiVisible = true;
        return;
    }
    if (!plugin || !extGui || !extGui->is_api_supported(plugin, CLAP_WINDOW_API_WIN32, false)) return;

    WNDCLASSW wc = {};
    wc.lpfnWndProc = ClapHostGuiProc;
    wc.hInstance = hInstance;
    wc.lpszClassName = L"ClapHostGuiWindowClass";
    WNDCLASSW existingClass;
    if (!GetClassInfoW(hInstance, wc.lpszClassName, &existingClass) && !RegisterClassW(&wc)) {
        ClapLog(LOG_WARN);
        DbgPrint(L"[CLAP GUI] Failed to register window class", LOG_VERBOSE);
        return;
    }

    std::wstring pluginName = L"CLAP Plugin";
    if (!m_pluginPath.empty()) {
        std::wstring wPath = m_pluginPath.wstring();
        size_t lastSlash = wPath.find_last_of(L"\\/");
        if (lastSlash != std::wstring::npos) {
            pluginName = wPath.substr(lastSlash + 1);
            size_t lastDot = pluginName.find_last_of(L'.');
            if (lastDot != std::wstring::npos) pluginName = pluginName.substr(0, lastDot);
        }
    }

    guiWindow = CreateWindowExW(0, wc.lpszClassName, pluginName.c_str(), WS_OVERLAPPED | WS_CAPTION,
                                CW_USEDEFAULT, CW_USEDEFAULT, 800, 600, nullptr, nullptr, hInstance, this);
    if (!guiWindow) return;

    if (!extGui->create(plugin, CLAP_WINDOW_API_WIN32, false)) {
        DestroyWindow(guiWindow);
        guiWindow = nullptr;
        return;
    }
    guiCreated = true;

    uint32_t w = 800, h = 600;
    extGui->get_size(plugin, &w, &h);
    RECT rc = { 0, 0, static_cast<long>(w), static_cast<long>(h) };
    AdjustWindowRect(&rc, GetWindowLong(guiWindow, GWL_STYLE), FALSE);
    SetWindowPos(guiWindow, nullptr, 0, 0, rc.right - rc.left, rc.bottom - rc.top, SWP_NOMOVE | SWP_NOZORDER);

    clap_window win = {};
    win.api = CLAP_WINDOW_API_WIN32;
    win.win32 = guiWindow;
    if (!extGui->set_parent(plugin, &win)) {
        ClapLog(LOG_WARN);
        DbgPrint(L"[CLAP GUI] set_parent failed", LOG_VERBOSE);
        DestroyWindow(guiWindow);
        return;
    }
    extGui->show(plugin);
    ShowWindow(guiWindow, SW_SHOW);
    m_isGuiVisible = true;
}

void ClapHost::Impl::HideGui() {
    std::lock_guard<std::recursive_mutex> lock(mtx);
    if (guiWindow) {
        if (!DestroyWindow(guiWindow) && IsWindow(guiWindow)) {
            SetWindowLongPtr(guiWindow, GWLP_USERDATA, 0);
            guiWindow = nullptr;
            guiCreated = false;
        }
    }
    m_isGuiVisible = false;
}

bool ClapHost::Impl::GuiResize(uint32_t width, uint32_t height) const {
    if (!guiWindow || !IsWindow(guiWindow)) return false;
    RECT rc = { 0, 0, static_cast<long>(width), static_cast<long>(height) };
    AdjustWindowRect(&rc, GetWindowLong(guiWindow, GWL_STYLE), FALSE);
    SetWindowPos(guiWindow, nullptr, 0, 0, rc.right - rc.left, rc.bottom - rc.top, SWP_NOMOVE | SWP_NOZORDER);
    return true;
}

namespace {
constexpr size_t kMaxClapStateBytes = static_cast<size_t>(200) * 1024 * 1024;
} // namespace

std::string ClapHost::Impl::GetState() const {
    std::lock_guard<std::recursive_mutex> lock(mtx);
    if (!plugin || !extState) return "";

    struct Ctx {
        std::vector<BYTE> data;
    };

    Ctx ctx;
    clap_ostream stream = { &ctx, [](const clap_ostream* s, const void* buf, uint64_t size) -> int64_t {
                               auto c = reinterpret_cast<Ctx*>(s->ctx);
                               if (size == 0) return 0;
                               if (!buf || size > kMaxClapStateBytes || c->data.size() + size > kMaxClapStateBytes) return -1;
                               c->data.insert(c->data.end(), reinterpret_cast<const BYTE*>(buf), reinterpret_cast<const BYTE*>(buf) + size);
                               return static_cast<int64_t>(size);
                           } };
    if (extState->save(plugin, &stream))
        return StringUtils::EncodeCompressedStatePayload("CLAP:", "CLAPZ:", ctx.data.data(), std::size(ctx.data), settings.general.compress_plugin_state);
    return "";
}

bool ClapHost::Impl::SetState(const std::string& state_b64) const {
    std::lock_guard<std::recursive_mutex> lock(mtx);
    if (!plugin || !extState) return false;
    std::vector<BYTE> data;
    if (!StringUtils::DecodeStatePayload(state_b64, "CLAP:", "CLAPZ:", data, kMaxClapStateBytes)) return false;

    struct Ctx {
        const std::vector<BYTE>* d;
        size_t pos = 0;
    };

    Ctx ctx{ &data };
    clap_istream stream = { &ctx, [](const clap_istream* s, void* buf, uint64_t size) -> int64_t {
                               Ctx* c = reinterpret_cast<Ctx*>(s->ctx);
                               size_t to_read = std::min(size, c->d->size() - c->pos);
                               if (to_read == 0) return 0;
                               memcpy(buf, c->d->data() + c->pos, to_read);
                               c->pos += to_read;
                               return static_cast<int64_t>(to_read);
                           } };
    if (!extState->load(plugin, &stream)) return false;
    return true;
}

void ClapHost::Impl::Cleanup() {
    ReleasePlugin();
}

int32_t ClapHost::Impl::GetParameterCount() const {
    std::lock_guard<std::recursive_mutex> lock(mtx);
    if (!extParams || !plugin) {
        DbgPrint(L"[CLAP] params extension not available", LOG_VERBOSE);
        return 0;
    }
    return static_cast<int32_t>(extParams->count(plugin));
}

bool ClapHost::Impl::GetParameterInfo(int32_t index, IAudioPluginHost::ParameterInfo& info) const {
    std::lock_guard<std::recursive_mutex> lock(mtx);
    if (!extParams || !plugin || index < 0) {
        DbgPrint(L"[CLAP] params extension not available", LOG_VERBOSE);
        return false;
    }

    clap_param_info_t clapInfo = {};
    if (!extParams->get_info(plugin, static_cast<uint32_t>(index), &clapInfo)) {
        DbgPrint(std::format(L"[CLAP] failed to get parameter info for index {:d}", index), LOG_VERBOSE);
        return false;
    }
    strncpy_s(info.name, clapInfo.name, sizeof(info.name) - 1);
    info.name[sizeof(info.name) - 1] = '\0';
    strncpy_s(info.unit, clapInfo.module, sizeof(info.unit) - 1);
    info.unit[sizeof(info.unit) - 1] = '\0';
    if (clapInfo.flags & CLAP_PARAM_IS_STEPPED) info.step = static_cast<uint32_t>(clapInfo.max_value - clapInfo.min_value);
    else info.step = 0;

    return true;
}

uint32_t ClapHost::Impl::GetParameterID(int32_t index) const {
    std::lock_guard<std::recursive_mutex> lock(mtx);
    if (!extParams || !plugin || index < 0) {
        DbgPrint(L"[CLAP] params extension not available", LOG_VERBOSE);
        return 0;
    }

    clap_param_info_t clapInfo = {};
    if (!extParams->get_info(plugin, static_cast<uint32_t>(index), &clapInfo)) {
        DbgPrint(std::format(L"[CLAP] failed to get parameter info for index {:d}", index), LOG_VERBOSE);
        return 0;
    }

    return static_cast<uint32_t>(clapInfo.id);
}

int32_t ClapHost::Impl::GetLatencySamples() const {
    std::lock_guard<std::recursive_mutex> lock(mtx);
    if (!extLatency) {
        DbgPrint(L"[CLAP] latency extension not available", LOG_VERBOSE);
        return 0;
    }

    if (!isReady || !plugin) {
        ClapLog(LOG_WARN);
        DbgPrint(L"[CLAP] plugin not ready", LOG_VERBOSE);
        return 0;
    }

    return static_cast<int32_t>(extLatency->get(plugin));
}

int32_t ClapHost::Impl::GetLastTouchedParamID() {
    return lastTouchedParamID.exchange(-1);
}

void ClapHost::Impl::RebuildParamMeta() {
    std::lock_guard<std::mutex> lock(paramMutex);
    paramMeta.clear();
    pendingParams.Clear();
    if (!extParams || !plugin) return;
    const uint32_t count = extParams->count(plugin);
    for (uint32_t i = 0; i < count; ++i) {
        clap_param_info_t info = {};
        if (!extParams->get_info(plugin, i, &info)) continue;
        if (info.flags & (CLAP_PARAM_IS_READONLY | CLAP_PARAM_IS_HIDDEN)) continue;
        paramMeta[info.id] = { info.min_value, info.max_value, (info.flags & CLAP_PARAM_IS_STEPPED) != 0, info.cookie };
    }
}

void ClapHost::Impl::QueryNoteDialects() {
    noteDialects = 0;
    if (!plugin) return;
    const auto* ports = reinterpret_cast<const clap_plugin_note_ports_t*>(plugin->get_extension(plugin, CLAP_EXT_NOTE_PORTS));
    if (!ports || !ports->count || !ports->get || ports->count(plugin, true) == 0) return;
    clap_note_port_info_t info = {};
    if (ports->get(plugin, 0, true, &info)) noteDialects = info.supported_dialects;
}

void ClapHost::Impl::AppendEvent(const ClapEvent& e) {
    inEvents.push_back(e);
    for (size_t i = inEvents.size() - 1; i > 0 && inEvents[i - 1].header.time > inEvents[i].header.time; --i) std::swap(inEvents[i - 1], inEvents[i]);
}

void ClapHost::Impl::AppendMidiEvent(const MidiEvent& me, int32_t numSamples) {
    if ((me.status & 0x80) == 0 || me.status >= 0xF0 || me.data1 >= 128 || me.data2 >= 128) return;
    const uint32_t time = static_cast<uint32_t>(host::ClampSampleOffset(me.deltaFrames, numSamples));
    const uint8_t kind = me.status & 0xF0;
    const bool isNoteOn = kind == 0x90 && me.data2 > 0;
    const bool isNoteOff = kind == 0x80 || (kind == 0x90 && me.data2 == 0);
    ClapEvent e = {};
    if ((isNoteOn || isNoteOff) && (noteDialects & CLAP_NOTE_DIALECT_CLAP)) {
        e.note.header = { sizeof(clap_event_note_t), time, CLAP_CORE_EVENT_SPACE_ID, static_cast<uint16_t>(isNoteOn ? CLAP_EVENT_NOTE_ON : CLAP_EVENT_NOTE_OFF), CLAP_EVENT_IS_LIVE };
        e.note.note_id = -1;
        e.note.port_index = 0;
        e.note.channel = static_cast<int16_t>(me.status & 0x0F);
        e.note.key = me.data1;
        e.note.velocity = me.data2 / 127.0;
    } else if (noteDialects & CLAP_NOTE_DIALECT_MIDI) {
        e.midi.header = { sizeof(clap_event_midi_t), time, CLAP_CORE_EVENT_SPACE_ID, CLAP_EVENT_MIDI, CLAP_EVENT_IS_LIVE };
        e.midi.port_index = 0;
        e.midi.data[0] = me.status;
        e.midi.data[1] = me.data1;
        e.midi.data[2] = me.data2;
    } else {
        return;
    }
    AppendEvent(e);
}

void ClapHost::Impl::SetParameter(uint32_t paramId, float value) {
    std::lock_guard<std::mutex> lock(paramMutex);
    const auto it = paramMeta.find(paramId);
    if (it == paramMeta.end()) {
        DbgPrint(std::format(L"[CLAP] SetParameter: unknown or read-only parameter id={:d}", paramId), LOG_VERBOSE);
        return;
    }
    const ParamMeta& m = it->second;
    pendingParams.Push(paramId, host::NormalizedToPlain(value, m.minValue, m.maxValue, m.stepped));
}

ClapHost::Impl::~Impl() {
    Cleanup();
}

ClapHost::ClapHost(HINSTANCE hInstance)
    : m_impl(std::make_unique<Impl>(hInstance)) {}

ClapHost::~ClapHost() = default;

std::vector<IAudioPluginHost::SubPluginInfo> ClapHost::EnumerateSubPlugins(const std::filesystem::path& path) {
    return {};
}

bool ClapHost::LoadPlugin(const std::filesystem::path& path, double sampleRate, int32_t blockSize, const std::string& subPluginId) {
    return m_impl->LoadPlugin(path, sampleRate, blockSize);
}

std::string ClapHost::GetLoadedSubPluginId() const {
    return "";
}

void ClapHost::SetSampleRate(double sampleRate) {
    m_impl->SetSampleRate(sampleRate);
}

double ClapHost::GetSampleRate() const {
    std::lock_guard<std::recursive_mutex> lock(m_impl->mtx);
    return m_impl->currentSampleRate;
}

void ClapHost::ProcessAudio(const float* inL, const float* inR, float* outL, float* outR, int32_t numSamples, int32_t numChannels, int64_t currentSampleIndex, double bpm, int32_t tsNum, int32_t tsDenom, const std::vector<MidiEvent>& midiEvents) {
    m_impl->ProcessAudio(inL, inR, outL, outR, numSamples, numChannels, midiEvents);
}

void ClapHost::Reset(int64_t currentSampleIndex, double bpm, int32_t timeSigNum, int32_t timeSigDenom) {
    m_impl->Reset(currentSampleIndex, bpm, timeSigNum, timeSigDenom);
}

void ClapHost::ShowGui() {
    m_impl->ShowGui();
}

void ClapHost::HideGui() {
    m_impl->HideGui();
}

std::string ClapHost::GetState() {
    return m_impl->GetState();
}

bool ClapHost::SetState(const std::string& state_b64) {
    return m_impl->SetState(state_b64);
}

void ClapHost::Cleanup() {
    m_impl->Cleanup();
}

bool ClapHost::IsGuiVisible() const {
    std::lock_guard<std::recursive_mutex> lock(m_impl->mtx);
    return m_impl->m_isGuiVisible;
}

std::filesystem::path ClapHost::GetPluginPath() const {
    std::lock_guard<std::recursive_mutex> lock(m_impl->mtx);
    return m_impl->m_pluginPath;
}

void ClapHost::SetParameter(uint32_t paramId, float value) {
    m_impl->SetParameter(paramId, value);
}

int32_t ClapHost::GetLastTouchedParamID() {
    return m_impl->GetLastTouchedParamID();
}

int32_t ClapHost::GetLatencySamples() {
    return m_impl->GetLatencySamples();
}

int32_t ClapHost::GetParameterCount() {
    return m_impl->GetParameterCount();
}

bool ClapHost::GetParameterInfo(int32_t index, ParameterInfo& info) {
    return m_impl->GetParameterInfo(index, info);
}

uint32_t ClapHost::GetParameterID(int32_t index) {
    return m_impl->GetParameterID(index);
}
