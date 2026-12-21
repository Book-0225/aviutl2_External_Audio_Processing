#pragma once
#include <algorithm>
#include <array>
#include <cstdint>
#include <windows.h>

namespace ac_default {
inline constexpr COLORREF background = RGB(18, 18, 22);
inline constexpr COLORREF panel = RGB(26, 26, 34);
inline constexpr COLORREF control = RGB(30, 30, 42);
inline constexpr COLORREF border = RGB(44, 44, 58);
inline constexpr COLORREF text = RGB(216, 216, 230);
inline constexpr COLORREF text_sub = RGB(110, 110, 134);
inline constexpr COLORREF pass = RGB(60, 200, 100);
inline constexpr COLORREF warn = RGB(224, 192, 44);
inline constexpr COLORREF fail = RGB(220, 56, 48);
inline constexpr COLORREF accent = RGB(60, 148, 220);
inline constexpr COLORREF short_term = RGB(60, 148, 220);
inline constexpr COLORREF momentary = RGB(220, 128, 50);
inline constexpr COLORREF graph_bg = RGB(10, 10, 18);
inline constexpr COLORREF graph_grid = RGB(32, 32, 44);
inline constexpr COLORREF graph_label = RGB(56, 56, 70);
inline constexpr COLORREF progress = RGB(44, 100, 190);
} // namespace ac_default

[[nodiscard]] inline constexpr COLORREF ac_mix(COLORREF a, COLORREF b, int32_t pct_b) {
    pct_b = std::clamp<int32_t>(pct_b, 0, 100);
    const int32_t pa = 100 - pct_b;
    return RGB((GetRValue(a) * pa + GetRValue(b) * pct_b) / 100,
               (GetGValue(a) * pa + GetGValue(b) * pct_b) / 100,
               (GetBValue(a) * pa + GetBValue(b) * pct_b) / 100);
}

[[nodiscard]] inline constexpr COLORREF ac_scale(COLORREF c, int32_t pct) {
    pct = (std::max<int32_t>)(pct, 0);
    return RGB((std::min<int32_t>)(GetRValue(c) * pct / 100, 255),
               (std::min<int32_t>)(GetGValue(c) * pct / 100, 255),
               (std::min<int32_t>)(GetBValue(c) * pct / 100, 255));
}

namespace ac_derive {
[[nodiscard]] inline constexpr COLORREF box_bg(COLORREF bg, COLORREF panel) {
    return ac_mix(bg, panel, 50);
}

[[nodiscard]] inline constexpr COLORREF row_hover(COLORREF control, COLORREF border) {
    return ac_mix(control, border, 40);
}

[[nodiscard]] inline constexpr COLORREF separator(COLORREF panel, COLORREF border) {
    return ac_mix(panel, border, 35);
}

[[nodiscard]] inline constexpr COLORREF text_disabled(COLORREF text_sub) {
    return ac_scale(text_sub, 50);
}

[[nodiscard]] inline constexpr COLORREF target_line(COLORREF pass) {
    return ac_scale(pass, 60);
}

[[nodiscard]] inline constexpr COLORREF target_label(COLORREF pass) {
    return ac_scale(pass, 80);
}
} // namespace ac_derive

inline COLORREF C_BACKGROUND = ac_default::background;
inline COLORREF C_PANEL = ac_default::panel;
inline COLORREF C_CONTROL = ac_default::control;
inline COLORREF C_BORDER = ac_default::border;
inline COLORREF C_TEXT = ac_default::text;
inline COLORREF C_TEXT_SUB = ac_default::text_sub;
inline COLORREF C_PASS = ac_default::pass;
inline COLORREF C_WARN = ac_default::warn;
inline COLORREF C_FAIL = ac_default::fail;
inline COLORREF C_ACCENT = ac_default::accent;
inline COLORREF C_SHORT_TERM = ac_default::short_term;
inline COLORREF C_MOMENTARY = ac_default::momentary;
inline COLORREF C_GRAPH_BG = ac_default::graph_bg;
inline COLORREF C_GRAPH_GRID = ac_default::graph_grid;
inline COLORREF C_GRAPH_LABEL = ac_default::graph_label;
inline COLORREF C_PROGRESS = ac_default::progress;
inline COLORREF C_BOX_BG = ac_derive::box_bg(ac_default::background, ac_default::panel);
inline COLORREF C_ROW_HOVER = ac_derive::row_hover(ac_default::control, ac_default::border);
inline COLORREF C_SEPARATOR = ac_derive::separator(ac_default::panel, ac_default::border);
inline COLORREF C_TEXT_DISABLED = ac_derive::text_disabled(ac_default::text_sub);
inline COLORREF C_TARGET_LINE = ac_derive::target_line(ac_default::pass);
inline COLORREF C_TARGET_LABEL = ac_derive::target_label(ac_default::pass);

enum AnalyzerColorId : uint8_t {
    AC_BACKGROUND,
    AC_PANEL,
    AC_CONTROL,
    AC_BORDER,
    AC_TEXT,
    AC_TEXT_SUB,
    AC_PASS,
    AC_WARN,
    AC_FAIL,
    AC_ACCENT,
    AC_SHORT_TERM,
    AC_MOMENTARY,
    AC_GRAPH_BG,
    AC_GRAPH_GRID,
    AC_GRAPH_LABEL,
    AC_PROGRESS,
    AC_COUNT
};

struct AnalyzerColorSlot {
    const wchar_t* cfg_key;
    COLORREF* target;
    COLORREF def;
    const char* host_key;
    int32_t host_index;
};

inline constexpr std::array<AnalyzerColorSlot, AC_COUNT> kAnalyzerColorSlots{ {
    { L"ColorBackground", &C_BACKGROUND, ac_default::background, "Background", 0 },
    { L"ColorPanel", &C_PANEL, ac_default::panel, "Grouping", 0 },
    { L"ColorControl", &C_CONTROL, ac_default::control, "TrackBarRange", 0 },
    { L"ColorBorder", &C_BORDER, ac_default::border, "GroupingSeparator", 0 },
    { L"ColorText", &C_TEXT, ac_default::text, "Text", 0 },
    { L"ColorTextSub", &C_TEXT_SUB, ac_default::text_sub, "TextDisable", 0 },
    { L"ColorPass", &C_PASS, ac_default::pass, "LogScript", 0 },
    { L"ColorWarn", &C_WARN, ac_default::warn, "LogWarn", 0 },
    { L"ColorFail", &C_FAIL, ac_default::fail, "LogError", 0 },
    { L"ColorAccent", &C_ACCENT, ac_default::accent, "ZoomGauge", 0 },
    { L"ColorShortTerm", &C_SHORT_TERM, ac_default::short_term, "ZoomGauge", 0 },
    { L"ColorMomentary", &C_MOMENTARY, ac_default::momentary, nullptr, 0 },
    { L"ColorGraphBackground", &C_GRAPH_BG, ac_default::graph_bg, "WindowSeparator", 0 },
    { L"ColorGraphGrid", &C_GRAPH_GRID, ac_default::graph_grid, "Grouping", 0 },
    { L"ColorGraphLabel", &C_GRAPH_LABEL, ac_default::graph_label, "WindowBorder", 0 },
    { L"ColorProgress", &C_PROGRESS, ac_default::progress, "FooterProgress", 0 },
} };

[[nodiscard]] inline constexpr const AnalyzerColorSlot* analyzer_color_slots() noexcept {
    return kAnalyzerColorSlots.data();
}

inline void analyzer_colors_update_derived() {
    C_BOX_BG = ac_derive::box_bg(C_BACKGROUND, C_PANEL);
    C_ROW_HOVER = ac_derive::row_hover(C_CONTROL, C_BORDER);
    C_SEPARATOR = ac_derive::separator(C_PANEL, C_BORDER);
    C_TEXT_DISABLED = ac_derive::text_disabled(C_TEXT_SUB);
    C_TARGET_LINE = ac_derive::target_line(C_PASS);
    C_TARGET_LABEL = ac_derive::target_label(C_PASS);
}
