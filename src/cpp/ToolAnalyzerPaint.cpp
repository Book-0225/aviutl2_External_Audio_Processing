#include "ToolAnalyzerInternal.h"

#include <cwctype>

namespace eap2_analyzer {

bool parse_hex_color(const std::wstring& raw, COLORREF& out) {
    std::wstring s = TrimCopy(raw);
    if (!s.empty() && s[0] == L'#') s.erase(0, 1);
    if (s.size() != 6 && s.size() != 8) return false;
    if (!std::ranges::all_of(s, [](wchar_t c) { return std::iswxdigit(c) != 0; })) return false;
    const auto v = static_cast<uint32_t>(std::stoul(s.substr(0, 6), nullptr, 16));
    out = RGB((v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF);
    return true;
}

bool read_host_color(const AnalyzerColorSlot& sl, COLORREF& out) {
    if (!sl.host_key || !g_config_handle || !g_config_handle->get_color_code_index) return false;
    if (g_config_handle->get_color_code_index(g_config_handle, sl.host_key, -1) <= sl.host_index) return false;
    const auto v = static_cast<uint32_t>(g_config_handle->get_color_code_index(g_config_handle, sl.host_key, sl.host_index)) & 0xFFFFFF;
    out = RGB((v >> 16) & 0xFF, (v >> 8) & 0xFF, v & 0xFF);
    return true;
}

void load_analyzer_colors() {
    const AnalyzerColorSlot* slots = analyzer_color_slots();
    for (int32_t i = 0; i < AnalyzerColorId::AC_COUNT; i++) {
        COLORREF c = slots[i].def;
        if (settings.analyzer.use_host_color) read_host_color(slots[i], c);
        parse_hex_color(settings.analyzer.color_override[i], c);
        *slots[i].target = c;
    }
    analyzer_colors_update_derived();
}

void ensure_fonts() {
    if (g_fL && g_fLB && g_fS) return;

    if (g_font_name.empty())
        g_font_name = g_config_handle->get_font_info(g_config_handle, "DefaultFamily")->name;
    const auto control_size = [] {
        return static_cast<int32_t>(g_config_handle->get_font_info(g_config_handle, "Control")->size);
    };
    const auto make_font = [](int32_t size, int32_t weight) {
        return CreateFontW(size, 0, 0, 0, weight, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, g_font_name.c_str());
    };

    int32_t size_l = settings.analyzer.font_L;
    if (size_l < 1) {
        const int32_t c = control_size();
        size_l = -(c + (c >> 1));
    }
    int32_t size_s = settings.analyzer.font_S;
    if (size_s < 1) size_s = -control_size();

    if (!g_fL) g_fL = make_font(size_l, FW_NORMAL);
    if (!g_fLB) g_fLB = make_font(size_l, FW_BOLD);
    if (!g_fS) g_fS = make_font(size_s, FW_NORMAL);
}

void delete_gdi(HGDIOBJ& obj) {
    if (obj) {
        DeleteObject(obj);
        obj = nullptr;
    }
}

void fill_rect(HDC dc, const RECT& r, COLORREF c) {
    SetDCBrushColor(dc, c);
    FillRect(dc, &r, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}

void frame_rect(HDC dc, const RECT& r, COLORREF c) {
    SetDCBrushColor(dc, c);
    FrameRect(dc, &r, static_cast<HBRUSH>(GetStockObject(DC_BRUSH)));
}

[[nodiscard]] COLORREF darken(COLORREF c, int32_t divisor) noexcept {
    return RGB(GetRValue(c) / divisor, GetGValue(c) / divisor, GetBValue(c) / divisor);
}

class ScopedPen {
  public:
    ScopedPen(HDC dc, int32_t style, int32_t width, COLORREF color)
        : dc_(dc), pen_(CreatePen(style, width, color)), old_(static_cast<HPEN>(SelectObject(dc, pen_))) {}

    ~ScopedPen() {
        SelectObject(dc_, old_);
        DeleteObject(pen_);
    }

    ScopedPen(const ScopedPen&) = delete;
    ScopedPen& operator=(const ScopedPen&) = delete;

  private:
    HDC dc_;
    HPEN pen_;
    HPEN old_;
};

void draw_line(HDC dc, int32_t x0, int32_t y0, int32_t x1, int32_t y1, COLORREF color, int32_t width = 1, int32_t style = PS_SOLID) {
    const ScopedPen pen(dc, style, width, color);
    MoveToEx(dc, x0, y0, nullptr);
    LineTo(dc, x1, y1);
}

void dtw(HDC dc, const wchar_t* s, RECT r, COLORREF c, UINT fmt = TXT_LEFT) {
    SetTextColor(dc, c);
    DrawTextW(dc, s, -1, &r, fmt);
}

void draw_checkbox(HDC dc, int32_t x, int32_t y, bool checked) {
    constexpr int32_t SIZE = 12;
    const RECT box = { x, y, x + SIZE, y + SIZE };
    fill_rect(dc, box, checked ? C_PASS : C_BOX_BG);
    frame_rect(dc, box, checked ? C_PASS : C_BORDER);
    if (checked) {
        const ScopedPen pen(dc, PS_SOLID, 2, C_BACKGROUND);
        MoveToEx(dc, x + 2, y + 6, nullptr);
        LineTo(dc, x + 5, y + 9);
        LineTo(dc, x + 10, y + 2);
    }
}

std::wstring fmtL(double v) {
    return v <= -99.0 ? L"---" : std::format(L"{:.1f}", v);
}

std::wstring fmtDiff(double d) {
    return std::format(L"{:+.1f} LU", d);
}

std::wstring fmtTimecode(int32_t frame, int32_t rate, int32_t scale) {
    if (frame < 0 || rate <= 0) return L"";
    const double fps = static_cast<double>(rate) / std::max(1, scale);
    const double total_sec = frame / fps;
    const auto whole_sec = static_cast<int32_t>(total_sec);
    const int32_t hh = whole_sec / 3600;
    const int32_t mm = (whole_sec / 60) % 60;
    const double ss = total_sec - hh * 3600 - mm * 60;
    if (hh > 0) return std::format(L"{:d}:{:02d}:{:05.2f} (F{:d})", hh, mm, ss, frame + 1);
    return std::format(L"{:d}:{:05.2f} (F{:d})", mm, ss, frame + 1);
}

JudgeStatus judge_lufs(double v, const AnalyzerConfig& s) {
    if (v <= -99.0) return JudgeStatus::NONE;
    const double d = v - s.target_lufs;
    if (std::abs(d) <= s.lufs_tol) return JudgeStatus::PASS;
    if (d > s.lufs_tol + s.lufs_fail) return JudgeStatus::FAIL;
    if (d > s.lufs_tol || d <= -s.lufs_warn) return JudgeStatus::WARN;
    return JudgeStatus::PASS;
}

JudgeStatus judge_peak(double v, const AnalyzerConfig& s) {
    if (v <= -99.0) return JudgeStatus::NONE;
    if (v <= s.target_peak) return JudgeStatus::PASS;
    if (v <= s.target_peak + s.peak_fail) return JudgeStatus::WARN;
    return JudgeStatus::FAIL;
}

COLORREF judge_color(JudgeStatus j) {
    switch (j) {
        case JudgeStatus::PASS:
            return C_PASS;
        case JudgeStatus::WARN:
            return C_WARN;
        case JudgeStatus::FAIL:
            return C_FAIL;
        default:
            return C_TEXT_SUB;
    }
}

const wchar_t* judge_text(JudgeStatus j) {
    static constexpr const wchar_t* TEXT[] = { L"", L"PASS", L"WARN", L"FAIL" };
    return TEXT[static_cast<size_t>(j)];
}

void draw_badge(HDC dc, int32_t x, int32_t y, int32_t w, JudgeStatus j) {
    if (j == JudgeStatus::NONE) return;
    const COLORREF col = judge_color(j);
    fill_rect(dc, { x, y + 1, x + w, y + 15 }, darken(col, 5));
    SelectObject(dc, g_fS);
    dtw(dc, judge_text(j), { x, y, x + w, y + 16 }, col, TXT_CENTER);
}

void draw_graph(HDC dc, const RECT& area, const std::vector<double>& st, const std::vector<double>& mom,
                double target_lufs, double cursor_frac, const GraphView& view) {
    const int32_t gx = area.left;
    const int32_t gy = area.top;
    const int32_t gw = area.right - area.left;
    const int32_t gh = area.bottom - area.top;
    const double v_min = view.v_min;
    const double v_max = view.v_max;

    const auto yx = [&](double l) -> int32_t {
        l = std::clamp(l, v_min, v_max);
        return gy + gh - static_cast<int32_t>((l - v_min) / (v_max - v_min) * gh);
    };
    const auto xx = [&](int32_t i, int32_t n) -> int32_t {
        const double t = (n > 1) ? static_cast<double>(i) / (n - 1) : 0.0;
        return gx + static_cast<int32_t>((t - view.t_pan) * view.t_zoom * gw);
    };

    fill_rect(dc, area, C_GRAPH_BG);

    const double v_range = v_max - v_min;
    const int32_t gstep = (v_range > 30) ? 10 : (v_range > 12) ? 5
                                                               : 2;
    const auto for_each_grid_db = [&](auto&& fn) {
        for (auto db = static_cast<int32_t>(std::floor(v_min / gstep) * gstep); static_cast<double>(db) <= v_max; db += gstep)
            if (static_cast<double>(db) >= v_min) fn(db);
    };

    {
        const ScopedPen pen(dc, PS_SOLID, 1, C_GRAPH_GRID);
        for_each_grid_db([&](int32_t db) {
            const int32_t yy = yx(static_cast<double>(db));
            MoveToEx(dc, gx, yy, nullptr);
            LineTo(dc, gx + gw, yy);
        });
    }

    const bool target_visible = target_lufs > v_min && target_lufs < v_max;
    if (target_visible) draw_line(dc, gx, yx(target_lufs), gx + gw, yx(target_lufs), C_TARGET_LINE, 1, PS_DOT);

    SelectObject(dc, g_fS);
    for_each_grid_db([&](int32_t db) {
        const int32_t yy = yx(static_cast<double>(db));
        dtw(dc, std::format(L"{:d}", db).c_str(), { gx + gw + 2, yy - 7, gx + gw + 30, yy + 7 }, C_GRAPH_LABEL);
    });
    if (target_visible) {
        const int32_t ty = yx(target_lufs);
        dtw(dc, std::format(L"{:.0f}", target_lufs).c_str(), { gx + gw + 2, ty - 7, gx + gw + 30, ty + 7 }, C_TARGET_LABEL);
    }

    const double t_end = view.t_pan + 1.0 / view.t_zoom;
    std::vector<POINT> pts;
    const auto draw_series = [&](const std::vector<double>& h, COLORREF col) {
        const int32_t n = static_cast<int32_t>(h.size());
        if (n < 2) return;
        const int32_t i0 = std::max(0, static_cast<int32_t>(view.t_pan * (n - 1)) - 1);
        const int32_t i1 = std::min(n - 1, static_cast<int32_t>(t_end * (n - 1)) + 1);
        if (i0 >= i1) return;
        pts.clear();
        pts.reserve(static_cast<size_t>(i1) - static_cast<size_t>(i0) + 1);
        for (int32_t i = i0; i <= i1; ++i) pts.push_back({ xx(i, n), yx(h[i]) });
        const ScopedPen pen(dc, PS_SOLID, 1, col);
        Polyline(dc, pts.data(), static_cast<int32_t>(pts.size()));
    };
    draw_series(st, C_SHORT_TERM);
    draw_series(mom, C_MOMENTARY);

    if (cursor_frac >= 0.0 && cursor_frac <= 1.0) {
        const double vis = (cursor_frac - view.t_pan) * view.t_zoom;
        if (vis >= 0.0 && vis <= 1.0) {
            const int32_t cx = gx + static_cast<int32_t>(vis * gw);
            draw_line(dc, cx, gy, cx, gy + gh, C_TEXT);
        }
    }

    SelectObject(dc, g_fS);
    int32_t lx = gx + 4;

    struct Legend {
        const wchar_t* label;
        COLORREF col;
    };

    for (const Legend& lg : { Legend{ L"Short-term", C_SHORT_TERM }, Legend{ L"Momentary", C_MOMENTARY } }) {
        draw_line(dc, lx, gy + 8, lx + 14, gy + 8, lg.col, 2);
        dtw(dc, lg.label, { lx + 16, gy, lx + 110, gy + 16 }, lg.col);
        lx += 112;
    }

    if (view.t_zoom > 1.01 || !view.value_axis_is_default()) {
        std::wstring zi;
        if (view.t_zoom > 1.01) zi = std::format(L"T×{:.1f} ", view.t_zoom);
        zi += TrText(L"右クリックでリセット");
        dtw(dc, zi.c_str(), { lx, gy, gx + gw, gy + 14 }, C_GRAPH_LABEL, DT_RIGHT | DT_TOP | DT_SINGLELINE);
    }
}

struct BackBuffer {
    HDC dc = nullptr;
    HBITMAP bmp = nullptr;
    HGDIOBJ original = nullptr;
    int32_t w = 0;
    int32_t h = 0;

    HDC acquire(HDC ref, int32_t width, int32_t height) {
        if (!dc) {
            dc = CreateCompatibleDC(ref);
            SetBkMode(dc, TRANSPARENT);
        }
        if (!bmp || width != w || height != h) {
            HBITMAP fresh = CreateCompatibleBitmap(ref, width, height);
            HGDIOBJ prev = SelectObject(dc, fresh);
            if (!original) original = prev;
            if (bmp) DeleteObject(bmp);
            bmp = fresh;
            w = width;
            h = height;
        }
        return dc;
    }

    void destroy() {
        if (dc && original) SelectObject(dc, original);
        if (bmp) DeleteObject(bmp);
        if (dc) DeleteDC(dc);
        *this = {};
    }
};

BackBuffer g_backbuf;

void destroy_backbuffer() {
    g_backbuf.destroy();
}

void reset_hit_regions() {
    s_issue_rows.clear();
    s_graph = {};
    std::ranges::fill(s_flt_btn, RECT{});
    std::ranges::fill(s_maxrow_hits, RECT{});
    std::ranges::fill(s_maxrow_frames, -1);
    s_next_unseen_btn = {};
    s_sb.valid = false;
}

void draw_toolbar_labels(HDC dc, int32_t W) {
    SelectObject(dc, g_fS);
    dtw(dc, TrText(L"目標 LUFS"), { 64, 74, 128, 94 }, C_TEXT_SUB);
    dtw(dc, TrText(L"TP Limit"), { 196, 74, 246, 94 }, C_TEXT_SUB);
    dtw(dc, TrText(L"無音 dBFS"), { 304, 74, 370, 94 }, C_TEXT_SUB);

    const Notice nt = g_notice.load();
    if (!g_busy.load() && nt != Notice::None) {
        const wchar_t* msg = nullptr;
        COLORREF col = C_TEXT_SUB;
        switch (nt) {
            case Notice::Done:
                msg = TrText(L"計測が完了しました");
                col = C_PASS;
                break;
            case Notice::Aborted:
                msg = TrText(L"計測を中止しました(前回の結果を表示中)");
                break;
            default:
                msg = TrText(L"計測に失敗しました(前回の結果を表示中)");
                col = judge_color(JudgeStatus::WARN);
                break;
        }
        dtw(dc, msg, { 316, 42, W - 8, 68 }, col);
    }

    draw_checkbox(dc, s_keep_seen_hit.left + 4, s_keep_seen_hit.top + 4, g_keep_seen);
    dtw(dc, TrText(L"確認済を維持"), { s_keep_seen_hit.left + 22, s_keep_seen_hit.top, s_keep_seen_hit.right, s_keep_seen_hit.bottom }, C_TEXT_SUB);

    draw_line(dc, 8, 100, W - 8, 100, C_BORDER);
}

void draw_progress(HDC dc, int32_t W, int32_t y) {
    const int32_t prog = g_prog.load();
    const RECT pb = { 8, y, W - 8, y + 22 };
    fill_rect(dc, pb, C_PANEL);
    fill_rect(dc, { 8, y, 8 + static_cast<int32_t>((W - 16) * prog / 100.0), y + 22 }, C_PROGRESS);
    SelectObject(dc, g_fS);
    dtw(dc, std::format(L"{}{:d}%", TrText(L"計測中"), prog).c_str(), pb, C_TEXT, TXT_CENTER);
}

struct SummaryRow {
    const wchar_t* label;
    std::wstring value;
    const wchar_t* unit;
    JudgeStatus judge;
    int32_t jump_frame;
};

int32_t draw_summary_panel(HDC dc, int32_t W, int32_t y, const AnalyzeResult& res) {
    const AnalyzerConfig& sn = res.snap;
    const double ldiff = res.integrated - sn.target_lufs;
    const int32_t panel_h = 140 + g_vol_fix_panel.height();
    fill_rect(dc, { 8, y, W - 8, y + panel_h }, C_PANEL);

    const std::array<SummaryRow, MAXROW_COUNT> rows{
        SummaryRow{ L"Integrated LUFS", fmtL(res.integrated), L"LUFS", judge_lufs(res.integrated, sn), -1 },
        SummaryRow{ L"True Peak", fmtL(res.true_peak), L"dBTP", judge_peak(res.true_peak, sn), -1 },
        SummaryRow{ L"Loudness Range", std::format(L"{:.1f}", res.lra), L"LU", JudgeStatus::NONE, -1 },
        SummaryRow{ L"Max Short-term", fmtL(res.st_max), L"LUFS", JudgeStatus::NONE, res.st_max_frame },
        SummaryRow{ L"Max Momentary", fmtL(res.mom_max), L"LUFS", JudgeStatus::NONE, res.mom_max_frame },
    };

    constexpr int32_t RH = 25;
    for (int32_t i = 0; i < MAXROW_COUNT; i++) {
        const int32_t ry = y + 1 + i * RH;
        const SummaryRow& row = rows[i];

        SelectObject(dc, g_fS);
        dtw(dc, row.label, { 14, ry + 6, 140, ry + RH }, C_TEXT_SUB);
        SelectObject(dc, g_fLB);
        const COLORREF vc = (row.judge != JudgeStatus::NONE) ? judge_color(row.judge) : C_TEXT;
        dtw(dc, row.value.c_str(), { 138, ry + 2, 222, ry + RH }, vc, TXT_RIGHT);
        SelectObject(dc, g_fS);
        dtw(dc, row.unit, { 224, ry + 6, 252, ry + RH }, C_TEXT_SUB);
        draw_badge(dc, 256, ry + 5, 42, row.judge);

        if (i == 0 && res.integrated > -99.0) {
            const COLORREF dcol = std::abs(ldiff) < sn.lufs_tol ? C_PASS : (ldiff > 0 ? C_FAIL : C_TEXT_SUB);
            dtw(dc, fmtDiff(ldiff).c_str(), { 300, ry + 6, W - 10, ry + RH }, dcol, TXT_RIGHT);
        }
        if (row.jump_frame >= 0) {
            dtw(dc, fmtTimecode(row.jump_frame, res.fps_rate, res.fps_scale).c_str(), { 220, ry + 2, W - 10, ry + RH }, C_ACCENT, TXT_RIGHT);
            s_maxrow_hits[i] = { 8, ry, W - 8, ry + RH };
            s_maxrow_frames[i] = row.jump_frame;
        }
        if (i < MAXROW_COUNT - 1) draw_line(dc, 14, ry + RH, W - 14, ry + RH, C_SEPARATOR);
    }

    std::wstring range_text;
    if (res.is_object) {
        std::wstring nm = res.obj_name.empty() ? TrText(L"(名称未設定)") : res.obj_name;
        if (nm.size() > 60) nm = std::format(L"{}...", nm.substr(0, 60));
        range_text = std::format(L"[{}]  F{:d} 〜 F{:d}", nm, res.f_start + 1, res.f_end + 1);
    } else {
        range_text = std::format(L"{}  F{:d} 〜 F{:d}", TrText(L"解析範囲"), res.f_start + 1, res.f_end + 1);
    }
    dtw(dc, range_text.c_str(), { 14, y + 128, W - 14, y + 140 }, C_TEXT_SUB, TXT_RIGHT);

    if (g_vol_fix_panel.visible()) {
        const RECT vb = { 14, y + 140, W - 14, y + panel_h };
        g_vol_fix_panel.paint_and_layout(dc, vb);
    }
    return panel_h;
}

void draw_cursor_readout(HDC dc, int32_t y, int32_t W, const AnalyzeResult& res, int32_t cur) {
    const int32_t idx = [&]() -> int32_t {
        if (res.fps_rate == 0 || res.sample_rate == 0) return -1;
        const int32_t spf = res.sample_rate * res.fps_scale / std::max(1, res.fps_rate);
        const int32_t step = res.sample_rate * 100 / 1000;
        const int64_t rel = cur - res.f_start;
        if (step == 0 || rel < 0) return -1;
        return static_cast<int32_t>((rel * spf) / step);
    }();
    const auto at = [idx](const std::vector<double>& h) { return (idx >= 0 && idx < std::ssize(h)) ? h[idx] : SILENT_LUFS; };

    fill_rect(dc, { 8, y, W - 8, y + 20 }, C_PANEL);
    SelectObject(dc, g_fS);
    dtw(dc, std::format(L"F{:d}", cur + 1).c_str(), { 14, y + 2, 58, y + 20 }, C_TEXT_SUB);
    dtw(dc, L"Mom", { 60, y + 2, 90, y + 20 }, C_TEXT_SUB);
    dtw(dc, fmtL(at(res.mom_hist)).c_str(), { 90, y + 2, 140, y + 20 }, C_MOMENTARY, TXT_RIGHT);
    dtw(dc, L"LUFS", { 142, y + 2, 172, y + 20 }, C_TEXT_SUB);
    dtw(dc, L"ST", { 182, y + 2, 202, y + 20 }, C_TEXT_SUB);
    dtw(dc, fmtL(at(res.st_hist)).c_str(), { 202, y + 2, 256, y + 20 }, C_SHORT_TERM, TXT_RIGHT);
    dtw(dc, L"LUFS", { 258, y + 2, 288, y + 20 }, C_TEXT_SUB);
}

void draw_issue_list(HDC dc, int32_t W, int32_t H, int32_t y, const AnalyzeResult& res) {
    const std::vector<int32_t> flt = filtered_issue_indices(res);
    const auto total_iss = static_cast<int32_t>(res.issues.size());
    const auto flt_cnt = static_cast<int32_t>(flt.size());

    y += 4;
    SelectObject(dc, g_fS);
    dtw(dc, TrText(L"問題箇所"), { 8, y, 108, y + 16 }, C_WARN);

    const wchar_t* const flt_lbl[FILTER_COUNT] = { L"All", L"C", L"S" };
    const COLORREF flt_col[FILTER_COUNT] = { C_TEXT, C_FAIL, C_TEXT_SUB };
    int32_t bx = 112;
    for (int32_t fi = 0; fi < FILTER_COUNT; fi++) {
        s_flt_btn[fi] = { bx, y, bx + 22, y + 16 };
        const bool sel = (g_issue_filter == fi);
        fill_rect(dc, s_flt_btn[fi], sel ? darken(flt_col[fi], 6) : C_CONTROL);
        frame_rect(dc, s_flt_btn[fi], sel ? flt_col[fi] : C_BORDER);
        dtw(dc, flt_lbl[fi], s_flt_btn[fi], sel ? flt_col[fi] : C_TEXT_SUB, TXT_CENTER);
        bx += 26;
    }

    const bool has_unseen = std::ranges::any_of(flt, [&](int32_t i) { return !is_seen(res.issues[i]); });
    const RECT nb = { bx + 6, y, bx + 6 + 92, y + 16 };
    if (has_unseen) s_next_unseen_btn = nb;
    dtw(dc, TrText(L"▶ 次の未確認"), nb, has_unseen ? C_ACCENT : C_TEXT_DISABLED);

    const auto seen_cnt = static_cast<int32_t>(std::ranges::count_if(flt, [&](int32_t i) { return is_seen(res.issues[i]); }));
    const std::wstring cnt = (g_issue_filter != FILTER_ALL)
                                 ? std::format(L"{} / {} issues (✓{})", flt_cnt, total_iss, seen_cnt)
                                 : std::format(L"{} issues (✓{})", total_iss, seen_cnt);
    dtw(dc, cnt.c_str(), { W - 130, y, W - 8, y + 16 }, C_TEXT_SUB, TXT_RIGHT);
    y += 18;

    constexpr int32_t ITEM_H = 18;
    const int32_t vis_n = std::max(1, (H - y - 2) / ITEM_H);
    const int32_t max_sc = std::max(0, flt_cnt - vis_n);
    s_issues_scroll = std::min(s_issues_scroll, max_sc);

    const bool need_sb = flt_cnt > vis_n;
    const int32_t SB_W = need_sb ? 6 : 0;
    const int32_t list_r = W - 8 - SB_W - (need_sb ? 3 : 0);

    int32_t drawn = 0;
    for (int32_t i = s_issues_scroll; i < flt_cnt && drawn < vis_n; i++, drawn++) {
        const int32_t iy = y + drawn * ITEM_H;
        if (iy + ITEM_H > H) break;
        const Issue& iss = res.issues[flt[i]];

        if (s_hovered_issue == drawn) fill_rect(dc, { 8, iy, list_r, iy + ITEM_H }, C_ROW_HOVER);

        const IssueId sid = issue_seen_id(iss);
        const bool seen = g_seen_issues.contains(sid);
        s_issue_rows.push_back({ iy, iy + ITEM_H, iss.f_start, sid });
        draw_checkbox(dc, 14, iy + (ITEM_H - 12) / 2, seen);

        const bool is_clip = iss.type == Issue::Type::CLIP;
        const COLORREF base_col = is_clip ? C_FAIL : C_TEXT_SUB;
        const std::wstring name = is_clip ? TrText(L"クリッピング") : TrText(L"無音区間");
        const std::wstring line = std::format(L"{} {}  F{:d}〜F{:d}", is_clip ? L"●" : L"○", name, iss.f_start + 1, iss.f_end + 1);
        dtw(dc, line.c_str(), { 32, iy, list_r, iy + ITEM_H }, seen ? darken(base_col, 2) : base_col);
    }

    if (need_sb && drawn > 0) {
        const int32_t sbx = W - 8 - SB_W;
        const int32_t sbh = drawn * ITEM_H;
        fill_rect(dc, { sbx, y, sbx + SB_W, y + sbh }, C_PANEL);

        const float vr = static_cast<float>(vis_n) / flt_cnt;
        const float pr = (max_sc > 0) ? static_cast<float>(s_issues_scroll) / max_sc : 0.0f;
        const int32_t thumb_h = std::max(12, static_cast<int32_t>(sbh * vr));
        const int32_t thumb_y = y + static_cast<int32_t>((sbh - thumb_h) * pr);
        fill_rect(dc, { sbx, thumb_y, sbx + SB_W, thumb_y + thumb_h }, s_sb_drag ? C_ACCENT : C_TEXT_SUB);
        s_sb = { sbx, SB_W, y, sbh, thumb_y, thumb_h, vis_n, max_sc, true };
    }
}

void paint_window(HWND hwnd) {
    reset_hit_regions();

    PAINTSTRUCT ps;
    const HDC hdc = BeginPaint(hwnd, &ps);
    RECT client;
    GetClientRect(hwnd, &client);
    const int32_t W = client.right;
    const int32_t H = client.bottom;

    if (W > 0 && H > 0) {
        ensure_fonts();
        const HDC mdc = g_backbuf.acquire(hdc, W, H);
        fill_rect(mdc, client, C_BACKGROUND);
        draw_toolbar_labels(mdc, W);

        int32_t y = 104;
        if (g_busy.load()) {
            draw_progress(mdc, W, y);
        } else {
            const auto res_ptr = current_result();
            const AnalyzeResult& res = *res_ptr;
            if (!res.valid) {
                SelectObject(mdc, g_fS);
                dtw(mdc, TrText(L"「計測」ボタンを押してください"), { 0, y + 16, W, y + 36 }, C_TEXT_SUB, TXT_CENTER);
            } else {
                y += draw_summary_panel(mdc, W, y, res) + 4;

                if (!res.st_hist.empty() || !res.mom_hist.empty()) {
                    constexpr int32_t MARGIN_R = 32;
                    s_graph = { 8, y + 4, W - MARGIN_R, y + 4 + 108 };

                    const int32_t cur = g_cur_frame.load();
                    const bool cur_in_range = cur >= res.f_start && cur <= res.f_end;
                    const double cursor_frac = (cur_in_range && res.f_end > res.f_start)
                                                   ? static_cast<double>(cur - res.f_start) / (res.f_end - res.f_start)
                                                   : -1.0;
                    draw_graph(mdc, s_graph, res.st_hist, res.mom_hist, res.snap.target_lufs, cursor_frac, g_view);
                    y += 120;

                    if (cur_in_range) {
                        draw_cursor_readout(mdc, y, W, res, cur);
                        y += 22;
                    }
                }

                if (!res.issues.empty()) draw_issue_list(mdc, W, H, y, res);
            }
        }

        const RECT& rc = ps.rcPaint;
        BitBlt(hdc, rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top, mdc, rc.left, rc.top, SRCCOPY);
    }
    EndPaint(hwnd, &ps);
}
} // namespace eap2_analyzer
