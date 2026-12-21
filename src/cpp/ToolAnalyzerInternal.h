#pragma once
#include "AnalyzerColor.h"
#include "Eap2Common.h"
#include "Eap2Config.h"
#include "LoudnessCore.h"
#include "VolumeFix.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdlib>
#include <format>
#include <memory>
#include <mutex>
#include <numeric>
#include <optional>
#include <span>
#include <string>
#include <unordered_set>
#include <vector>
#include <windowsx.h>

namespace eap2_analyzer {

inline constexpr const wchar_t* APP_NAME = L"EAP2 Analyzer";
inline constexpr const wchar_t* APP_CLASS = L"EAP2_Analyzer";

inline constexpr UINT WM_PROGRESS = WM_USER + 1;
inline constexpr UINT WM_DONE = WM_USER + 2;
inline constexpr UINT WM_FRAME_CHANGE = WM_USER + 3;
inline constexpr UINT_PTR ANALYSIS_TIMER_ID = 1;

inline constexpr int32_t ID_BTN_RANGE = 1;
inline constexpr int32_t ID_BTN_SCENE = 2;
inline constexpr int32_t ID_BTN_ABORT = 3;
inline constexpr int32_t ID_BTN_OBJECT = 4;
inline constexpr int32_t ID_COMBO_PRESET = 10;
inline constexpr int32_t ID_EDIT_LUFS = 11;
inline constexpr int32_t ID_EDIT_PEAK = 12;
inline constexpr int32_t ID_EDIT_SILENCE = 13;
inline constexpr int32_t ID_VOLFIX_EDIT = 200;
inline constexpr int32_t ID_VOLFIX_APPLY = 201;
inline constexpr int32_t ID_VOLFIX_RESET = 202;

inline constexpr double SILENT_LUFS = loudness::kSilentLufs;
inline constexpr double CHANNEL_COUNT = 2.0;

inline constexpr int32_t MOM_BLOCKS = 4;
inline constexpr int32_t ST_BLOCKS = 30;

inline constexpr UINT TXT_LEFT = DT_LEFT | DT_VCENTER | DT_SINGLELINE;
inline constexpr UINT TXT_RIGHT = DT_RIGHT | DT_VCENTER | DT_SINGLELINE;
inline constexpr UINT TXT_CENTER = DT_CENTER | DT_VCENTER | DT_SINGLELINE;

struct Preset {
    const wchar_t* name;
    double lufs;
    double peak;
};

inline constexpr std::array PRESETS{
    Preset{ L"YouTube / Spotify", -14.0, -1.0 },
    Preset{ L"Apple Music", -16.0, -1.0 },
    Preset{ L"Amazon Music", -14.0, -2.0 },
    Preset{ L"Netflix", -27.0, -2.0 },
    Preset{ L"Broadcast", -23.0, -1.0 },
    Preset{ L"CD", -9.0, -0.1 },
    Preset{ L"Custom", -14.0, -1.0 },
};
inline constexpr int32_t PRESET_CUSTOM = static_cast<int32_t>(PRESETS.size()) - 1;

inline int32_t find_preset_index() {
    for (int32_t i = 0; i < PRESET_CUSTOM; i++)
        if (std::abs(PRESETS[i].lufs - settings.analyzer.target_lufs) < 0.05 &&
            std::abs(PRESETS[i].peak - settings.analyzer.target_peak) < 0.05)
            return i;
    return PRESET_CUSTOM;
}

struct Issue {
    enum class Type : uint8_t {
        CLIP,
        SILENCE
    };

    Type type;
    int32_t f_start;
    int32_t f_end;
};

using IssueId = int64_t;

[[nodiscard]] constexpr IssueId issue_seen_id(const Issue& iss) noexcept {
    return static_cast<IssueId>((static_cast<uint64_t>(static_cast<uint32_t>(iss.f_start)) << 33) |
                                (static_cast<uint64_t>(static_cast<uint32_t>(iss.f_end)) << 2) |
                                static_cast<uint64_t>(iss.type));
}

struct UnpackedIssueId {
    Issue::Type type;
    int32_t f_start;
    int32_t f_end;
};

[[nodiscard]] constexpr UnpackedIssueId unpack_issue_id(IssueId id) noexcept {
    return { static_cast<Issue::Type>(id & 0x3),
             static_cast<int32_t>((id >> 33) & 0x7FFFFFFF),
             static_cast<int32_t>((id >> 2) & 0x7FFFFFFF) };
}

enum class JudgeStatus : uint8_t {
    NONE,
    PASS,
    WARN,
    FAIL
};

struct AnalyzeResult {
    bool valid = false;
    double integrated = SILENT_LUFS;
    double true_peak = SILENT_LUFS;
    double lra = 0.0;
    double st_max = SILENT_LUFS;
    double mom_max = SILENT_LUFS;
    int32_t st_max_frame = -1;
    int32_t mom_max_frame = -1;
    std::vector<double> st_hist;
    std::vector<double> mom_hist;
    std::vector<Issue> issues;
    int32_t f_start = 0;
    int32_t f_end = 0;
    AnalyzerConfig snap;
    int32_t fps_rate = 30;
    int32_t fps_scale = 1;
    int32_t sample_rate = 44100;
    bool is_object = false;
    std::wstring obj_name;
};

enum class Notice : int32_t {
    None,
    Failed,
    Aborted,
    Done
};

inline std::mutex g_result_mtx;
inline std::shared_ptr<const AnalyzeResult> g_result = std::make_shared<const AnalyzeResult>();

[[nodiscard]] inline std::shared_ptr<const AnalyzeResult> current_result() {
    std::lock_guard lk(g_result_mtx);
    return g_result;
}

inline void publish_result(std::shared_ptr<const AnalyzeResult> r) {
    std::lock_guard lk(g_result_mtx);
    g_result = std::move(r);
}

inline HWND g_hwnd = nullptr;
inline std::atomic<bool> g_busy{ false };
inline std::atomic<bool> g_abort{ false };
inline std::atomic<int32_t> g_prog{ 0 };
inline std::atomic<int32_t> g_cur_frame{ -1 };
inline std::atomic<Notice> g_notice{ Notice::None };

struct GraphView {
    static constexpr double DEFAULT_MIN = -54.0;
    static constexpr double DEFAULT_MAX = 0.0;

    double t_zoom = 1.0;
    double t_pan = 0.0;
    double v_min = DEFAULT_MIN;
    double v_max = DEFAULT_MAX;

    [[nodiscard]] bool value_axis_is_default() const noexcept {
        return v_min == DEFAULT_MIN && v_max == DEFAULT_MAX;
    }

    void clamp_pan() noexcept {
        t_pan = std::clamp(t_pan, 0.0, 1.0 - 1.0 / t_zoom);
    }
};

inline GraphView g_view;

enum IssueFilter : int32_t {
    FILTER_ALL = 0,
    FILTER_CLIP = 1,
    FILTER_SILENCE = 2,
    FILTER_COUNT = 3
};

inline constexpr int32_t MAXROW_COUNT = 5;

inline RECT s_graph = {};
inline int32_t g_issue_filter = FILTER_ALL;
inline int32_t s_issues_scroll = 0;

inline RECT s_flt_btn[FILTER_COUNT] = {};
inline RECT s_maxrow_hits[MAXROW_COUNT] = {};
inline int32_t s_maxrow_frames[MAXROW_COUNT] = { -1, -1, -1, -1, -1 };
inline RECT s_next_unseen_btn = {};
inline RECT s_keep_seen_hit = { 380, 74, 490, 94 };

struct SbGeom {
    int32_t x = 0;
    int32_t w = 0;
    int32_t track_y = 0;
    int32_t track_h = 0;
    int32_t thumb_y = 0;
    int32_t thumb_h = 0;
    int32_t vis_n = 0;
    int32_t max_sc = 0;
    bool valid = false;
};

inline SbGeom s_sb;
inline bool s_sb_drag = false;
inline bool s_graph_drag = false;
inline int32_t s_sb_drag_y0 = 0;
inline int32_t s_sb_drag_s0 = 0;

struct IssueRowHit {
    int32_t y0;
    int32_t y1;
    int32_t f_start;
    IssueId id;
};

inline std::vector<IssueRowHit> s_issue_rows;
inline int32_t s_hovered_issue = -1;

inline std::unordered_set<IssueId> g_seen_issues;
inline bool g_keep_seen = true;

inline HWND s_btn_rng = nullptr;
inline HWND s_btn_all = nullptr;
inline HWND s_btn_obj = nullptr;
inline HWND s_btn_abort = nullptr;
inline HWND s_combo = nullptr;
inline HWND s_edit_l = nullptr;
inline HWND s_edit_p = nullptr;
inline HWND s_edit_sil = nullptr;
inline HBRUSH s_br_ctrl = nullptr;

inline std::wstring g_font_name;
inline HFONT g_fL = nullptr;
inline HFONT g_fLB = nullptr;
inline HFONT g_fS = nullptr;

inline VolumeFixPanel g_vol_fix_panel;

[[nodiscard]] inline bool hit(const RECT& r, int32_t x, int32_t y) noexcept {
    const POINT p{ x, y };
    return PtInRect(&r, p) != FALSE;
}

[[nodiscard]] inline int32_t graph_w() noexcept {
    return s_graph.right - s_graph.left;
}

[[nodiscard]] inline int32_t graph_h() noexcept {
    return s_graph.bottom - s_graph.top;
}

[[nodiscard]] inline bool is_seen(const Issue& iss) {
    return g_seen_issues.contains(issue_seen_id(iss));
}

[[nodiscard]] inline bool issue_matches_filter(const Issue& iss, int32_t filter) noexcept {
    return filter == FILTER_ALL ||
           (filter == FILTER_CLIP && iss.type == Issue::Type::CLIP) ||
           (filter == FILTER_SILENCE && iss.type == Issue::Type::SILENCE);
}

[[nodiscard]] inline std::vector<int32_t> filtered_issue_indices(const AnalyzeResult& res) {
    std::vector<int32_t> out;
    out.reserve(res.issues.size());
    for (int32_t i = 0; i < std::ssize(res.issues); i++)
        if (issue_matches_filter(res.issues[i], g_issue_filter)) out.push_back(i);
    return out;
}

void load_analyzer_colors();
void ensure_fonts();
void delete_gdi(HGDIOBJ& obj);
void paint_window(HWND hwnd);
void destroy_backbuffer();
} // namespace eap2_analyzer
