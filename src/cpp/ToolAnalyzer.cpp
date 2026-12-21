#include "ToolAnalyzerInternal.h"

#include <bit>

int32_t normalize_batch_size(const int32_t value) {
    int32_t result = 512;
    if (value > 0) {
        const int32_t clamped = std::clamp(value, 64, 8192);
        const int32_t upper = static_cast<int32_t>(std::bit_ceil(static_cast<uint32_t>(clamped)));
        const int32_t lower = upper >> 1;
        result = (upper == clamped) ? clamped : ((clamped - lower <= upper - clamped) ? lower : upper);
    }
    if (result != value)
        DbgPrint(std::format(L"[Analyzer] BatchSize {:d} -> {:d}", value, result), LOG_VERBOSE);
    return result;
}

namespace eap2_analyzer {

struct StereoGain {
    double l = 1.0;
    double r = 1.0;
};

struct ObjVolume {
    int32_t f0 = 0;
    std::vector<float> gl;
    std::vector<float> gr;

    [[nodiscard]] bool valid() const {
        return !gl.empty();
    }

    [[nodiscard]] StereoGain gains_at(int32_t f) const {
        if (gl.empty()) return {};
        const int64_t last = std::ssize(gl) - 1;
        const auto i = static_cast<size_t>(std::clamp<int64_t>(static_cast<int64_t>(f) - f0, 0, last));
        return { gl[i], gr[i] };
    }

    [[nodiscard]] static StereoGain pan_gains(double p) noexcept {
        return { p > 0.0 ? (100.0 - p) / 100.0 : 1.0,
                 p < 0.0 ? (100.0 + p) / 100.0 : 1.0 };
    }
};

struct ParamSrc {
    enum class Kind : uint8_t {
        None,
        Constant,
        Track
    };

    Kind kind = Kind::None;
    double c = 0.0;
    EFFECT_HANDLE h = nullptr;
    const wchar_t* item = nullptr;

    [[nodiscard]] double eval(EDIT_SECTION* edit, double frame, double def) const {
        switch (kind) {
            case Kind::Track: {
                double v = 0.0;
                return edit->get_effect_track_value(h, item, frame, &v) ? v : def;
            }
            case Kind::Constant:
                return c;
            default:
                return def;
        }
    }
};

ParamSrc probe_param(EDIT_SECTION* edit, EFFECT_HANDLE h, const wchar_t* item, double frame) {
    ParamSrc p;
    p.h = h;
    p.item = item;
    double v = 0.0;
    if (edit->get_effect_track_value(h, item, frame, &v)) {
        p.kind = ParamSrc::Kind::Track;
        return p;
    }
    const LPCSTR raw = edit->get_effect_item_value(h, item);
    if (raw && *raw) {
        char* end = nullptr;
        v = std::strtod(raw, &end);
        if (end != raw) {
            p.kind = ParamSrc::Kind::Constant;
            p.c = v;
        }
    }
    return p;
}

struct ObjVolLayer {
    ParamSrc vol;
    ParamSrc pan;
};

ObjVolume read_object_volume(EDIT_SECTION* edit, OBJECT_HANDLE obj, int32_t f_start, int32_t f_end) {
    ObjVolume r;
    const int32_t len = f_end - f_start + 1;
    if (len <= 0) return r;

    const int32_t total = edit->get_effect_list(obj, nullptr, 0);
    if (total <= 0) return r;
    std::vector<EFFECT_HANDLE> list(total);
    const int32_t n = edit->get_effect_list(obj, list.data(), total);

    static constexpr const wchar_t* BASE_EFFECTS[] = { L"映像再生", L"音声再生" };
    static constexpr const wchar_t* FILTER_NAME = L"音量調整";

    const double probe_f = static_cast<double>(f_start);
    std::vector<ObjVolLayer> layers;
    bool base_found = false;

    for (int32_t i = 0; i < n; i++) {
        const EFFECT_HANDLE h = list[i];
        const LPCWSTR name = edit->get_effect_name(h);
        if (!name) continue;

        const bool is_base = std::ranges::any_of(BASE_EFFECTS, [&](const wchar_t* b) { return std::wcscmp(name, b) == 0; });
        const bool is_filter = std::wcscmp(name, FILTER_NAME) == 0;
        if (!is_base && !is_filter) continue;
        if (is_base && base_found) continue;
        if (!edit->get_effect_enable(h)) continue;

        ObjVolLayer l;
        l.vol = probe_param(edit, h, L"音量", probe_f);
        l.pan = probe_param(edit, h, L"左右", probe_f);
        if (l.vol.kind == ParamSrc::Kind::None && l.pan.kind == ParamSrc::Kind::None) continue;
        if (is_base) base_found = true;
        layers.push_back(l);
    }
    if (layers.empty()) return r;

    r.f0 = f_start;
    r.gl.resize(len);
    r.gr.resize(len);
    for (int32_t k = 0; k < len; k++) {
        const double tf = static_cast<double>(f_start + k);
        double gl = 1.0;
        double gr = 1.0;
        for (const ObjVolLayer& l : layers) {
            const double g = l.vol.eval(edit, tf, 100.0) / 100.0;
            const double p = std::clamp(l.pan.eval(edit, tf, 0.0), -100.0, 100.0);
            const StereoGain pg = ObjVolume::pan_gains(p);
            gl *= g * pg.l;
            gr *= g * pg.r;
        }
        r.gl[k] = static_cast<float>(gl);
        r.gr[k] = static_cast<float>(gr);
    }
    return r;
}

struct ObjPickResult {
    OBJECT_HANDLE obj = nullptr;
    int32_t f_start = 0;
    int32_t f_end = 0;
    std::wstring name;
    ObjVolume vol;
    bool found = false;
};

void pick_target_object_cb(void* p, EDIT_SECTION* edit) {
    auto* r = static_cast<ObjPickResult*>(p);
    OBJECT_HANDLE obj = edit->get_selected_object(0);
    if (!obj) obj = edit->get_focus_object();
    if (!obj) return;

    const OBJECT_LAYER_FRAME lf = edit->get_object_layer_frame(obj);
    const LPCWSTR nm = edit->get_object_name(obj);

    r->obj = obj;
    r->f_start = lf.start;
    r->f_end = lf.end;
    r->name = nm ? nm : L"";
    r->vol = read_object_volume(edit, obj, lf.start, lf.end);
    r->found = true;
}

void jump_to_frame_cb(void* p, EDIT_SECTION* edit) {
    edit->set_cursor_layer_frame(edit->info->layer, *static_cast<int32_t*>(p));
}

void jump_to_frame(int32_t frame) {
    g_edit_handle->call_edit_section_param(&frame, jump_to_frame_cb);
}

void center_graph_on_frame(int32_t frame) {
    const auto res = current_result();
    if (!res->valid || res->f_end <= res->f_start) return;

    const double frac = static_cast<double>(frame - res->f_start) / (res->f_end - res->f_start);
    const double visible = 1.0 / g_view.t_zoom;
    if (g_view.t_zoom <= 1.01 || !(frac < g_view.t_pan || frac > g_view.t_pan + visible)) return;

    g_view.t_pan = frac - 0.5 * visible;
    g_view.clamp_pan();
}

void focus_frame(int32_t frame) {
    jump_to_frame(frame);
    center_graph_on_frame(frame);
}

void jump_from_mouse(int32_t mx) {
    const auto res = current_result();
    if (!res->valid || res->f_end <= res->f_start) return;

    mx = std::clamp<int32_t>(mx, s_graph.left, s_graph.right);
    const double vis_f = static_cast<double>(mx - s_graph.left) / graph_w();
    const double data_f = std::clamp(g_view.t_pan + vis_f / g_view.t_zoom, 0.0, 1.0);
    const int32_t tf = res->f_start + static_cast<int32_t>(data_f * (res->f_end - res->f_start));
    jump_to_frame(std::clamp(tf, res->f_start, res->f_end));
}

struct FrameAudio {
    std::vector<float> l;
    std::vector<float> r;
};

struct BatchBuf {
    std::mutex mtx;
    int32_t first_frame = 0;
    int32_t count = 0;
    std::vector<FrameAudio> frames;

    void begin(int32_t first, int32_t n) {
        std::lock_guard lk(mtx);
        first_frame = first;
        count = n;
        if (std::ssize(frames) < n) frames.resize(n);
        for (int32_t i = 0; i < n; i++) {
            frames[i].l.clear();
            frames[i].r.clear();
        }
    }
};

void audio_cb(void* param, int32_t frame, const float* L, const float* R, int32_t n) {
    auto* buf = static_cast<BatchBuf*>(param);
    std::lock_guard lk(buf->mtx);
    const int64_t idx = static_cast<int64_t>(frame) - buf->first_frame;
    if (idx < 0 || idx >= buf->count) return;
    FrameAudio& f = buf->frames[static_cast<size_t>(idx)];
    f.l.assign(L, L + n);
    f.r.assign(R, R + n);
}

struct FStat {
    int32_t frame;
    double peak;
};

struct AnalysisRequest {
    int32_t f_start = 0;
    int32_t f_end = 0;
    OBJECT_HANDLE obj = nullptr;
    std::wstring obj_name;
    bool apply_effect = false;
    ObjVolume vol;
};

struct AnalysisState {
    int32_t f0 = 0;
    int32_t f1 = 0;
    int32_t rate = 30;
    int32_t scale = 1;
    int32_t sr = 44100;
    AnalyzerConfig snap{};
    OBJECT_HANDLE target_obj = nullptr;
    std::wstring obj_name;
    bool apply_effect = false;
    ObjVolume vol;

    int32_t step = 0;
    int32_t total_frames = 0;
    int32_t batch_size = 512;
    int32_t next_frame = 0;

    loudness::Accumulator acc;
    std::vector<FStat> fstats;

    BatchBuf batch;
    bool abort_flag = false;
    bool render_failed = false;

    [[nodiscard]] int32_t samples_per_frame() const {
        return std::max(1, sr * scale / std::max(1, rate));
    }
};

std::unique_ptr<AnalysisState> g_analysis;

void detect_clips(const AnalysisState& s, std::vector<Issue>& out) {
    bool in_clip = false;
    int32_t clip_s = 0;
    for (const FStat& st : s.fstats) {
        if (st.peak >= 1.0) {
            if (!in_clip) {
                in_clip = true;
                clip_s = st.frame;
            }
        } else if (in_clip) {
            out.push_back({ Issue::Type::CLIP, clip_s, st.frame - 1 });
            in_clip = false;
        }
    }
    if (in_clip) out.push_back({ Issue::Type::CLIP, clip_s, s.f1 });
}

void detect_silences(const AnalysisState& s, std::vector<Issue>& out) {
    const int32_t spf = s.samples_per_frame();
    const double sil_pow = std::pow(10.0, s.snap.sil_db / 10.0);
    const int64_t min_samples = std::max(1, static_cast<int32_t>(s.snap.sil_min_s * s.sr));

    for (const auto& run : loudness::find_silences(s.acc.block_sums(), s.step, sil_pow, min_samples, s.acc.total_samples(), CHANNEL_COUNT)) {
        const bool to_end = (run.end == s.acc.total_samples());
        out.push_back({ Issue::Type::SILENCE,
                        s.f0 + static_cast<int32_t>(run.begin / spf),
                        to_end ? s.f1 : std::min(s.f1, s.f0 + static_cast<int32_t>((run.end - 1) / spf)) });
    }
}

AnalyzeResult build_result(AnalysisState& s) {
    AnalyzeResult res;
    res.valid = true;
    res.f_start = s.f0;
    res.f_end = s.f1;
    res.snap = s.snap;
    res.fps_rate = s.rate;
    res.fps_scale = s.scale;
    res.sample_rate = s.sr;
    res.is_object = (s.target_obj != nullptr);
    res.obj_name = std::move(s.obj_name);
    const double tp = s.acc.true_peak_linear();
    res.true_peak = tp > 0.0 ? 20.0 * std::log10(tp) : SILENT_LUFS;

    const int32_t spf = s.samples_per_frame();
    auto mom = loudness::sweep_windows(s.acc.block_sums(), s.step, MOM_BLOCKS);
    auto st = loudness::sweep_windows(s.acc.block_sums(), s.step, ST_BLOCKS);
    const auto max_frame = [&](const loudness::WindowSweep& w) {
        return w.max_index >= 0 ? s.f0 + static_cast<int32_t>(w.max_index * s.step / spf) : -1;
    };

    res.integrated = loudness::integrated_lufs(mom);
    res.lra = loudness::loudness_range(st);
    res.mom_max = mom.max_lufs;
    res.mom_max_frame = max_frame(mom);
    res.st_max = st.max_lufs;
    res.st_max_frame = max_frame(st);
    res.mom_hist = std::move(mom.lufs);
    res.st_hist = std::move(st.lufs);

    detect_clips(s, res.issues);
    detect_silences(s, res.issues);
    return res;
}

void set_measure_buttons(bool busy) {
    EnableWindow(s_btn_rng, !busy);
    EnableWindow(s_btn_all, !busy);
    EnableWindow(s_btn_obj, !busy);
    EnableWindow(s_btn_abort, busy);
}

void finish_analysis(HWND hwnd) {
    if (!g_analysis) return;
    {
        AnalysisState& s = *g_analysis;
        if (s.abort_flag) {
            g_notice.store(Notice::Aborted);
        } else if (s.render_failed || s.acc.empty()) {
            g_notice.store(Notice::Failed);
        } else {
            publish_result(std::make_shared<const AnalyzeResult>(build_result(s)));
            g_notice.store(Notice::Done);
        }
    }
    g_analysis.reset();
    g_busy.store(false);
    KillTimer(hwnd, ANALYSIS_TIMER_ID);
    PostMessage(hwnd, WM_DONE, 0, 0);
}

void accumulate_frame(AnalysisState& s, int32_t frame, const FrameAudio& fa) {
    const size_t n = std::min(fa.l.size(), fa.r.size());
    if (n == 0) return;

    const StereoGain g = (s.snap.use_obj_param && s.target_obj && s.vol.valid()) ? s.vol.gains_at(frame) : StereoGain{};

    double sample_peak = 0.0;
    for (size_t i = 0; i < n; i++) {
        const double lv = static_cast<double>(fa.l[i]) * g.l;
        const double rv = static_cast<double>(fa.r[i]) * g.r;
        sample_peak = std::max(sample_peak, s.acc.push(lv, rv));
    }
    s.acc.commit_peak(sample_peak);
    s.fstats.push_back({ frame, sample_peak });
}

bool render_batch(AnalysisState& s, int32_t first, int32_t last) {
    for (int32_t f = first; f <= last; f++) {
        const bool ok = s.target_obj
                            ? g_edit_handle->rendering_object_audio(s.target_obj, f, s.apply_effect, &s.batch, audio_cb)
                            : g_edit_handle->rendering_scene_audio(f, &s.batch, audio_cb);
        if (!ok) return false;
    }
    return true;
}

void analysis_step(HWND hwnd) {
    if (!g_analysis) return;
    AnalysisState& s = *g_analysis;

    if (g_abort.load()) {
        s.abort_flag = true;
        finish_analysis(hwnd);
        return;
    }
    if (s.next_frame > s.f1) {
        finish_analysis(hwnd);
        return;
    }

    const int32_t first = s.next_frame;
    const int32_t last = std::min(first + s.batch_size - 1, s.f1);
    s.batch.begin(first, last - first + 1);

    const bool rendered = render_batch(s, first, last);
    g_edit_handle->wait_rendering_task();
    if (!rendered) {
        s.render_failed = true;
        finish_analysis(hwnd);
        return;
    }

    {
        std::lock_guard lk(s.batch.mtx);
        for (int32_t f = first; f <= last; f++)
            accumulate_frame(s, f, s.batch.frames[static_cast<size_t>(f - first)]);
    }

    const int32_t prog = static_cast<int32_t>(100.0 * (last - s.f0 + 1) / s.total_frames);
    g_prog.store(prog);
    PostMessage(hwnd, WM_PROGRESS, prog, 0);

    s.next_frame = first + s.batch_size;
}

void start_analysis(AnalysisRequest req) {
    if (g_busy.exchange(true)) return;

    EDIT_INFO info;
    g_edit_handle->get_edit_info(&info, sizeof(info));
    const int32_t f_start = std::max(0, req.f_start);
    const int32_t f_end = std::min(req.f_end, info.frame_max);
    if (f_start > f_end) {
        g_busy.store(false);
        return;
    }

    g_abort.store(false);
    g_prog.store(0);
    g_notice.store(Notice::None);
    set_measure_buttons(true);
    InvalidateRect(g_hwnd, nullptr, TRUE);
    UpdateWindow(g_hwnd);

    g_analysis = std::make_unique<AnalysisState>();
    AnalysisState& s = *g_analysis;
    s.f0 = f_start;
    s.f1 = f_end;
    s.rate = info.rate;
    s.scale = info.scale;
    s.sr = info.sample_rate;
    s.snap = settings.analyzer;
    s.target_obj = req.obj;
    s.obj_name = std::move(req.obj_name);
    s.apply_effect = req.apply_effect;
    s.vol = std::move(req.vol);
    s.step = s.sr * 100 / 1000;
    s.total_frames = f_end - f_start + 1;
    s.batch_size = normalize_batch_size(settings.analyzer.batch_size);
    s.next_frame = f_start;
    s.acc.init(s.sr, s.step);
    s.fstats.reserve(s.total_frames);

    SetTimer(g_hwnd, ANALYSIS_TIMER_ID, 1, nullptr);
}

AnalysisRequest request_from_pick(ObjPickResult& pick, bool apply_effect) {
    return { .f_start = pick.f_start, .f_end = pick.f_end, .obj = pick.obj, .obj_name = std::move(pick.name), .apply_effect = apply_effect, .vol = std::move(pick.vol) };
}

void refresh_volume_fix_proposal() {
    const auto res = current_result();
    if (res->valid && res->is_object && res->integrated > -99.0)
        g_vol_fix_panel.set_proposal(make_volume_fix_proposal(res->f_start, res->obj_name, res->integrated, res->true_peak, res->snap.target_lufs, res->snap.target_peak));
    else
        g_vol_fix_panel.set_proposal(VolumeFixProposal{});
}

bool confirm_warning(const wchar_t* text) {
    return MessageBoxW(g_hwnd, text, APP_NAME, MB_ICONWARNING | MB_YESNO) == IDYES;
}

void apply_volume_fix_and_remeasure() {
    if (g_busy.load()) return;
    VolumeFixProposal prop = g_vol_fix_panel.current_proposal_with_edit();
    if (!prop.valid) return;

    if (prop.exceeds_ceiling()) {
        const double predicted = prop.predicted_peak();
        const double ceiling = prop.peak_ceiling;
        const std::wstring msg = std::vformat(TrText(L"適用するとTrue Peakが約{:.1f} dBTPになり、上限({:.1f} dBTP)を超える見込みです。\nこのまま適用しますか？"), std::make_wformat_args(predicted, ceiling));
        if (!confirm_warning(msg.c_str())) return;
    }
    if (std::abs(prop.user_gain_db) <= 0.01 && !confirm_warning(TrText(L"適用結果にほぼ変化が無い見込みです。\nこのまま適用しますか？")))
        return;

    bool ok = false;

    struct Ctx {
        const VolumeFixProposal* prop;
        bool* ok;
    } ctx{ &prop, &ok };

    g_edit_handle->call_edit_section_param(&ctx, [](void* p, EDIT_SECTION* edit) {
        auto* c = static_cast<Ctx*>(p);
        *c->ok = apply_volume_fix(edit, *c->prop);
    });

    if (!ok) {
        DbgMessage(TrText(L"音量の調整に失敗しました。対象オブジェクトの選択状態を確認してください。"), LOG_WARN);
        return;
    }

    ObjPickResult pick;
    g_edit_handle->call_read_section_param(&pick, pick_target_object_cb);
    if (pick.found) start_analysis(request_from_pick(pick, true));
}

void read_edit_into(HWND edit, double lower_bound, double& target) {
    wchar_t buf[32];
    GetWindowTextW(edit, buf, 32);
    const double v = wcstod(buf, nullptr);
    if (v < 0.0 && v >= lower_bound) target = v;
}

void read_controls_to_settings() {
    read_edit_into(s_edit_l, -60.0, settings.analyzer.target_lufs);
    read_edit_into(s_edit_p, -20.0, settings.analyzer.target_peak);
    read_edit_into(s_edit_sil, -90.0, settings.analyzer.sil_db);
}

void write_settings_to_controls() {
    const auto set = [](HWND edit, double v) { SetWindowTextW(edit, std::format(L"{:.1f}", v).c_str()); };
    set(s_edit_l, settings.analyzer.target_lufs);
    set(s_edit_p, settings.analyzer.target_peak);
    set(s_edit_sil, settings.analyzer.sil_db);
    SendMessage(s_combo, CB_SETCURSEL, find_preset_index(), 0);
}

void frame_change_cb(void*) {
    EDIT_INFO info;
    g_edit_handle->get_edit_info(&info, sizeof(info));
    g_cur_frame.store(info.frame);
    PostMessage(g_hwnd, WM_FRAME_CHANGE, 0, 0);
}

void zoom_time_axis(double anchor_frac, bool zoom_in) {
    const double data_at = g_view.t_pan + anchor_frac / g_view.t_zoom;
    g_view.t_zoom = std::clamp(g_view.t_zoom * (zoom_in ? 1.5 : 1.0 / 1.5), 1.0, 64.0);
    g_view.t_pan = data_at - anchor_frac / g_view.t_zoom;
    g_view.clamp_pan();
}

void zoom_value_axis(double anchor_frac, bool zoom_in) {
    const double v_at = g_view.v_max + anchor_frac * (g_view.v_min - g_view.v_max);
    const double fac = zoom_in ? 1.0 / 1.5 : 1.5;
    const double new_min = v_at + (g_view.v_min - v_at) * fac;
    const double new_max = v_at + (g_view.v_max - v_at) * fac;
    const double range = new_max - new_min;
    if (range >= 4.0 && range <= 80.0) {
        g_view.v_min = std::max(-90.0, new_min);
        g_view.v_max = std::min(12.0, new_max);
    }
}

void on_mouse_wheel(HWND hwnd, WPARAM wp) {
    POINT pt;
    GetCursorPos(&pt);
    ScreenToClient(hwnd, &pt);
    const int32_t delta = static_cast<int32_t>(GET_WHEEL_DELTA_WPARAM(wp)) / WHEEL_DELTA;
    const bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
    const bool shift = (GetKeyState(VK_SHIFT) & 0x8000) != 0;

    if (hit(s_graph, pt.x, pt.y)) {
        if (ctrl) {
            zoom_time_axis(static_cast<double>(pt.x - s_graph.left) / graph_w(), delta > 0);
        } else if (shift) {
            zoom_value_axis(static_cast<double>(pt.y - s_graph.top) / graph_h(), delta > 0);
        } else if (g_view.t_zoom > 1.01) {
            g_view.t_pan -= delta * 0.3 / g_view.t_zoom;
            g_view.clamp_pan();
        }
    } else {
        s_issues_scroll = std::max(0, s_issues_scroll - delta);
    }
    InvalidateRect(hwnd, nullptr, FALSE);
}

void jump_to_next_unseen() {
    const auto res = current_result();
    const std::vector<int32_t> flt = filtered_issue_indices(*res);
    for (int32_t i = 0; i < std::ssize(flt); i++) {
        const Issue& iss = res->issues[flt[i]];
        if (is_seen(iss)) continue;
        focus_frame(iss.f_start);
        s_issues_scroll = i;
        return;
    }
}

void on_lbutton_down(HWND hwnd, int32_t mx, int32_t my) {
    const auto redraw = [hwnd] { InvalidateRect(hwnd, nullptr, FALSE); };

    if (hit(s_keep_seen_hit, mx, my)) {
        g_keep_seen = !g_keep_seen;
        redraw();
        return;
    }
    for (int32_t i = 0; i < MAXROW_COUNT; i++)
        if (s_maxrow_frames[i] >= 0 && hit(s_maxrow_hits[i], mx, my)) {
            focus_frame(s_maxrow_frames[i]);
            redraw();
            return;
        }
    if (hit(s_next_unseen_btn, mx, my)) {
        jump_to_next_unseen();
        redraw();
        return;
    }
    for (int32_t fi = 0; fi < FILTER_COUNT; fi++)
        if (hit(s_flt_btn[fi], mx, my)) {
            g_issue_filter = fi;
            s_issues_scroll = 0;
            s_hovered_issue = -1;
            redraw();
            return;
        }
    if (s_sb.valid && mx >= s_sb.x && mx < s_sb.x + s_sb.w) {
        if (my >= s_sb.thumb_y && my < s_sb.thumb_y + s_sb.thumb_h) {
            s_sb_drag = true;
            s_sb_drag_y0 = my;
            s_sb_drag_s0 = s_issues_scroll;
            SetCapture(hwnd);
        } else if (my >= s_sb.track_y && my < s_sb.track_y + s_sb.track_h) {
            s_issues_scroll = (my < s_sb.thumb_y) ? std::max(0, s_issues_scroll - s_sb.vis_n)
                                                  : std::min(s_sb.max_sc, s_issues_scroll + s_sb.vis_n);
            redraw();
        }
        return;
    }
    if (hit(s_graph, mx, my)) {
        s_graph_drag = true;
        SetCapture(hwnd);
        jump_from_mouse(mx);
        return;
    }
    for (const IssueRowHit& row : s_issue_rows) {
        if (my < row.y0 || my >= row.y1) continue;
        if (mx >= 10 && mx < 28) {
            if (!g_seen_issues.erase(row.id)) g_seen_issues.insert(row.id);
        } else {
            focus_frame(row.f_start);
            if (settings.analyzer.auto_check) g_seen_issues.insert(row.id);
        }
        redraw();
        return;
    }
}

void on_mouse_move(HWND hwnd, int32_t mx, int32_t my) {
    if (s_graph_drag) {
        jump_from_mouse(mx);
        return;
    }
    if (s_sb_drag) {
        const int32_t dy = my - s_sb_drag_y0;
        const int32_t pr = s_sb.track_h - s_sb.thumb_h;
        if (pr > 0 && s_sb.max_sc > 0)
            s_issues_scroll = std::clamp(s_sb_drag_s0 + dy * s_sb.max_sc / pr, 0, s_sb.max_sc);
        InvalidateRect(hwnd, nullptr, FALSE);
        return;
    }

    int32_t new_hover = -1;
    for (int32_t i = 0; i < std::ssize(s_issue_rows); i++)
        if (my >= s_issue_rows[i].y0 && my < s_issue_rows[i].y1) {
            new_hover = i;
            break;
        }
    if (new_hover != s_hovered_issue) {
        s_hovered_issue = new_hover;
        InvalidateRect(hwnd, nullptr, FALSE);
    }
    TRACKMOUSEEVENT tme = { sizeof(tme), TME_LEAVE, hwnd, 0 };
    TrackMouseEvent(&tme);
}

[[nodiscard]] LPCWSTR cursor_at(POINT pt) {
    if (hit(s_keep_seen_hit, pt.x, pt.y)) return IDC_HAND;
    if (hit(s_graph, pt.x, pt.y)) return IDC_CROSS;
    for (int32_t i = 0; i < MAXROW_COUNT; i++)
        if (s_maxrow_frames[i] >= 0 && hit(s_maxrow_hits[i], pt.x, pt.y)) return IDC_HAND;
    if (hit(s_next_unseen_btn, pt.x, pt.y)) return IDC_HAND;
    if (s_sb.valid) {
        const RECT thumb = { s_sb.x, s_sb.thumb_y, s_sb.x + s_sb.w, s_sb.thumb_y + s_sb.thumb_h };
        if (hit(thumb, pt.x, pt.y)) return IDC_SIZENS;
    }
    for (const IssueRowHit& row : s_issue_rows)
        if (pt.y >= row.y0 && pt.y < row.y1) return IDC_HAND;
    return nullptr;
}

void carry_over_seen_issues(const AnalyzeResult& res) {
    if (!g_keep_seen) {
        g_seen_issues.clear();
        return;
    }

    std::unordered_set<IssueId> next_seen;
    std::unordered_set<IssueId> used_old;
    for (const Issue& iss : res.issues) {
        const IssueId id = issue_seen_id(iss);
        if (g_seen_issues.contains(id)) {
            next_seen.insert(id);
            used_old.insert(id);
        }
    }

    if (settings.analyzer.fuzzy_match_issues) {
        const int32_t fuzzy_dist = settings.analyzer.fuzzy_match_dist < 0 ? 30 : settings.analyzer.fuzzy_match_dist;
        for (const Issue& iss : res.issues) {
            const IssueId id = issue_seen_id(iss);
            if (next_seen.contains(id)) continue;
            std::optional<IssueId> best;
            int32_t best_dist = INT32_MAX;
            for (const IssueId old_id : g_seen_issues) {
                if (used_old.contains(old_id)) continue;
                const UnpackedIssueId old = unpack_issue_id(old_id);
                if (old.type != iss.type) continue;
                const bool overlap = iss.f_start <= old.f_end && iss.f_end >= old.f_start;
                const int32_t dist = std::abs(iss.f_start - old.f_start);
                if (!(overlap || dist < fuzzy_dist)) continue;
                if (dist < best_dist || (dist == best_dist && old_id < *best)) {
                    best_dist = dist;
                    best = old_id;
                }
            }
            if (best) {
                next_seen.insert(id);
                used_old.insert(*best);
            }
        }
    }
    g_seen_issues = std::move(next_seen);
}

void on_analysis_done(HWND hwnd) {
    const Notice n = g_notice.load();
    if (n != Notice::Failed && n != Notice::Aborted) {
        s_issues_scroll = 0;
        g_view = GraphView{};
        carry_over_seen_issues(*current_result());
        refresh_volume_fix_proposal();
    }
    set_measure_buttons(false);
    InvalidateRect(hwnd, nullptr, TRUE);
}

void warn_box(HWND hwnd, const wchar_t* text) {
    MessageBoxW(hwnd, text, APP_NAME, MB_ICONWARNING);
}

void begin_measure(HWND hwnd, int32_t id) {
    if (g_edit_handle->get_edit_state() != g_edit_handle->EDIT_STATE_EDIT) {
        warn_box(hwnd, TrText(L"プレビュー中や書き出し中は計測できません。"));
        return;
    }
    read_controls_to_settings();
    EDIT_INFO info;
    g_edit_handle->get_edit_info(&info, sizeof(info));
    switch (id) {
        case ID_BTN_RANGE:
            if (info.select_range_start < 0 || info.select_range_end < 0) {
                warn_box(hwnd, TrText(L"タイムラインでフレーム範囲を選択してから計測してください"));
                return;
            }
            start_analysis({ .f_start = info.select_range_start, .f_end = info.select_range_end });
            break;
        case ID_BTN_SCENE:
            start_analysis({ .f_start = 0, .f_end = info.frame_max });
            break;
        case ID_BTN_OBJECT: {
            ObjPickResult pick;
            g_edit_handle->call_read_section_param(&pick, pick_target_object_cb);
            if (!pick.found) {
                warn_box(hwnd, TrText(L"計測するオブジェクトを選択してください"));
                return;
            }
            start_analysis(request_from_pick(pick, true));
            break;
        }
        default:
            break;
    }
}

void on_command(HWND hwnd, WPARAM wp) {
    const int32_t id = LOWORD(wp);
    const int32_t notif = HIWORD(wp);
    switch (id) {
        case ID_BTN_RANGE:
        case ID_BTN_SCENE:
        case ID_BTN_OBJECT:
            if (!g_busy.load()) begin_measure(hwnd, id);
            return;
        case ID_BTN_ABORT:
            g_abort.store(true);
            return;
        case ID_COMBO_PRESET:
            if (notif == CBN_SELCHANGE) {
                const auto sel = static_cast<int32_t>(SendMessage(s_combo, CB_GETCURSEL, 0, 0));
                if (sel >= 0 && sel < PRESET_CUSTOM) {
                    settings.analyzer.target_lufs = PRESETS[sel].lufs;
                    settings.analyzer.target_peak = PRESETS[sel].peak;
                    write_settings_to_controls();
                }
                SaveConfig();
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return;
        case ID_EDIT_LUFS:
        case ID_EDIT_PEAK:
        case ID_EDIT_SILENCE:
            if (notif == EN_KILLFOCUS) {
                read_controls_to_settings();
                if (find_preset_index() == PRESET_CUSTOM) SendMessage(s_combo, CB_SETCURSEL, PRESET_CUSTOM, 0);
                SaveConfig();
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return;
        case ID_VOLFIX_APPLY:
            apply_volume_fix_and_remeasure();
            InvalidateRect(hwnd, nullptr, FALSE);
            return;
        case ID_VOLFIX_RESET:
            g_vol_fix_panel.reset_to_suggested();
            InvalidateRect(hwnd, nullptr, FALSE);
            return;
        case ID_VOLFIX_EDIT:
            if (notif == EN_CHANGE) InvalidateRect(hwnd, nullptr, FALSE);
            return;
        default:
            return;
    }
}

HWND create_child(HWND parent, const wchar_t* cls, const wchar_t* text, DWORD style, int32_t x, int32_t y, int32_t w, int32_t h, int32_t id) {
    return CreateWindowW(cls, text, WS_CHILD | WS_VISIBLE | style, x, y, w, h, parent, reinterpret_cast<HMENU>(static_cast<INT_PTR>(id)), g_hinstance, nullptr);
}

void on_create(HWND hwnd) {
    load_analyzer_colors();
    s_br_ctrl = CreateSolidBrush(C_CONTROL);
    s_btn_rng = create_child(hwnd, L"BUTTON", TrText(L"選択範囲を計測"), BS_PUSHBUTTON, 8, 8, 148, 26, ID_BTN_RANGE);
    s_btn_all = create_child(hwnd, L"BUTTON", TrText(L"シーン全体を計測"), BS_PUSHBUTTON, 160, 8, 148, 26, ID_BTN_SCENE);
    s_btn_obj = create_child(hwnd, L"BUTTON", TrText(L"選択オブジェクトを計測"), BS_PUSHBUTTON, 312, 8, 184, 26, ID_BTN_OBJECT);
    s_btn_abort = create_child(hwnd, L"BUTTON", TrText(L"中止"), BS_PUSHBUTTON | WS_DISABLED, 500, 8, 76, 26, ID_BTN_ABORT);
    s_combo = create_child(hwnd, L"COMBOBOX", nullptr, CBS_DROPDOWNLIST | WS_VSCROLL, 8, 42, 300, 200, ID_COMBO_PRESET);
    for (const Preset& p : PRESETS) SendMessage(s_combo, CB_ADDSTRING, 0, reinterpret_cast<LPARAM>(p.name));
    s_edit_l = create_child(hwnd, L"EDIT", L"-14.0", ES_RIGHT | ES_AUTOHSCROLL, 8, 74, 52, 20, ID_EDIT_LUFS);
    s_edit_p = create_child(hwnd, L"EDIT", L"-1.0", ES_RIGHT | ES_AUTOHSCROLL, 148, 74, 44, 20, ID_EDIT_PEAK);
    s_edit_sil = create_child(hwnd, L"EDIT", L"-60.0", ES_RIGHT | ES_AUTOHSCROLL, 248, 74, 52, 20, ID_EDIT_SILENCE);
    ensure_fonts();
    for (const HWND h : { s_btn_rng, s_btn_all, s_btn_obj, s_btn_abort, s_combo, s_edit_l, s_edit_p, s_edit_sil })
        if (h) SendMessageW(h, WM_SETFONT, reinterpret_cast<WPARAM>(g_fL), TRUE);
    write_settings_to_controls();
    g_vol_fix_panel.create(hwnd, g_hinstance, ID_VOLFIX_EDIT, g_fL);
}

void on_destroy(HWND hwnd) {
    g_vol_fix_panel.destroy();
    KillTimer(hwnd, ANALYSIS_TIMER_ID);
    g_analysis.reset();
    destroy_backbuffer();
    HGDIOBJ objs[] = { s_br_ctrl, g_fLB, g_fL, g_fS };
    for (HGDIOBJ& o : objs) delete_gdi(o);
    s_br_ctrl = nullptr;
    g_fLB = g_fL = g_fS = nullptr;
}

LRESULT CALLBACK WndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
        case WM_CREATE:
            on_create(hwnd);
            return 0;
        case WM_CTLCOLOREDIT:
        case WM_CTLCOLORLISTBOX: {
            const auto dc = reinterpret_cast<HDC>(wp);
            SetTextColor(dc, C_TEXT);
            SetBkColor(dc, C_CONTROL);
            return reinterpret_cast<LRESULT>(s_br_ctrl);
        }
        case WM_COMMAND:
            on_command(hwnd, wp);
            return 0;
        case WM_FRAME_CHANGE:
            InvalidateRect(hwnd, nullptr, FALSE);
            return 0;
        case WM_TIMER:
            if (wp == ANALYSIS_TIMER_ID) {
                analysis_step(hwnd);
                return 0;
            }
            break;
        case WM_MOUSEWHEEL:
            on_mouse_wheel(hwnd, wp);
            return 0;
        case WM_LBUTTONDOWN:
            on_lbutton_down(hwnd, GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
            return 0;
        case WM_LBUTTONUP:
            if (s_graph_drag) {
                s_graph_drag = false;
                ReleaseCapture();
            }
            if (s_sb_drag) {
                s_sb_drag = false;
                ReleaseCapture();
            }
            return 0;
        case WM_RBUTTONDOWN:
            if (hit(s_graph, GET_X_LPARAM(lp), GET_Y_LPARAM(lp))) {
                g_view = GraphView{};
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        case WM_MOUSEMOVE:
            on_mouse_move(hwnd, GET_X_LPARAM(lp), GET_Y_LPARAM(lp));
            return 0;
        case WM_MOUSELEAVE:
            if (s_hovered_issue != -1) {
                s_hovered_issue = -1;
                InvalidateRect(hwnd, nullptr, FALSE);
            }
            return 0;
        case WM_SETCURSOR: {
            POINT pt;
            GetCursorPos(&pt);
            ScreenToClient(hwnd, &pt);
            if (const LPCWSTR cur = cursor_at(pt)) {
                SetCursor(LoadCursor(nullptr, cur));
                return TRUE;
            }
            break;
        }
        case WM_PROGRESS:
            InvalidateRect(hwnd, nullptr, FALSE);
            UpdateWindow(hwnd);
            return 0;
        case WM_DONE:
            on_analysis_done(hwnd);
            return 0;
        case WM_ERASEBKGND:
            return 1;
        case WM_PAINT:
            paint_window(hwnd);
            return 0;
        case WM_CONTEXTMENU: {
            POINT pt;
            GetCursorPos(&pt);
            ScreenToClient(hwnd, &pt);
            if (hit(s_graph, pt.x, pt.y)) return 0;
            break;
        }
        case WM_SIZE:
            InvalidateRect(hwnd, nullptr, TRUE);
            return 0;
        case WM_DESTROY:
            on_destroy(hwnd);
            return 0;
    }
    return DefWindowProc(hwnd, msg, wp, lp);
}

void menu_measure_cb(void* param) {
    if (g_hwnd) {
        const auto id = reinterpret_cast<intptr_t>(param);
        PostMessage(g_hwnd, WM_COMMAND, MAKEWPARAM(static_cast<WORD>(id), 0), 0);
    }
}
} // namespace eap2_analyzer

void Register_Analyzer(HOST_APP_TABLE* host) {
    WNDCLASSEXW wc = {};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = eap2_analyzer::WndProc;
    wc.hInstance = g_hinstance;
    wc.hCursor = LoadCursor(nullptr, IDC_ARROW);
    wc.hbrBackground = nullptr;
    wc.lpszClassName = eap2_analyzer::APP_CLASS;
    RegisterClassExW(&wc);
    eap2_analyzer::g_hwnd = CreateWindowExW(0, eap2_analyzer::APP_CLASS, nullptr, WS_CHILD | WS_CLIPCHILDREN, 0, 0, 640, 600, g_host_hwnd, nullptr, g_hinstance, nullptr);
    host->register_window_client(eap2_analyzer::APP_NAME, eap2_analyzer::g_hwnd);
    host->register_event_listener(EVENT_TYPE::CHANGE_EDIT_FRAME, nullptr, eap2_analyzer::frame_change_cb);
    host->register_filter_plugin(&filter_plugin_table_volume);

    static const std::wstring menu_range = std::format(L"{}\\{}", eap2_analyzer::APP_NAME, TrText(L"選択範囲を計測"));
    static const std::wstring menu_all = std::format(L"{}\\{}", eap2_analyzer::APP_NAME, TrText(L"シーン全体を計測"));
    static const std::wstring menu_obj = std::format(L"{}\\{}", eap2_analyzer::APP_NAME, TrText(L"選択オブジェクトを計測"));

    const auto id_param = [](int32_t id) { return reinterpret_cast<void*>(static_cast<intptr_t>(id)); };
    host->register_edit_menu_param(menu_range.c_str(), id_param(eap2_analyzer::ID_BTN_RANGE), eap2_analyzer::menu_measure_cb);
    host->register_edit_menu_param(menu_all.c_str(), id_param(eap2_analyzer::ID_BTN_SCENE), eap2_analyzer::menu_measure_cb);
    host->register_edit_menu_param(menu_obj.c_str(), id_param(eap2_analyzer::ID_BTN_OBJECT), eap2_analyzer::menu_measure_cb);
}

void Uninitialize_Analyzer() {
    DestroyWindow(eap2_analyzer::g_hwnd);
}
