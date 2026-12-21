// QuasarOS - Dynamic Island / MacBook notch.
// One layer at the top centre of the primary monitor. The black shape morphs with springs
// (width, height, corner radius) between idle, compact activities (content left and right of
// the centre), short HUDs and a large card with controls; content cross-fades on every change.
#include "islandint.h"
#include "ai.h"
#include "shell.h"
#include "menubar.h"
#include "snapshot.h"
#include "markup.h"
#include "system.h"
#include <mmsystem.h>
#include <deque>
#include <atomic>
#include <sstream>

namespace q {
namespace media {
struct Info { bool has = false; bool playing = false; std::wstring title, artist, app; };
void SetPolling(bool on);
Info Get();
int Version();
void Command(int c);
struct Extra {
    double position = 0, duration = 0;
    double sampledAt = 0;
    int artVersion = 0;
    std::shared_ptr<std::vector<uint8_t>> art;
};
void SetIslandPolling(bool on);
Extra GetExtra();
}
} // namespace q

namespace q::isl {

Options opt;
bool demo = false;

void Options::load() {
    KeyFile k;
    k.load(SettingsPath());
    auto b = [&](const wchar_t* key) { return k.geti(key, 1) != 0; };
    on = b(L"islandOn");
    style = std::clamp(k.geti(L"islandStyle", 0), 0, 2);
    music = b(L"islandMusic"); volume = b(L"islandVolume"); battery = b(L"islandBattery");
    audio = b(L"islandAudio"); shot = b(L"islandShot"); copy = b(L"islandCopy");
    timer = b(L"islandTimer"); privacy = b(L"islandPrivacy"); keys = b(L"islandKeys");
    notify = b(L"islandNotify"); banners = b(L"islandBanners");
}

// Spring in design pixels (Layer's Spring settles on 0..1 values).
struct Sp {
    float x = 0, v = 0, t = 0;
    float k = 250.0f, d = 23.0f;
    void snap(float a) { x = t = a; v = 0; }
    void step(float dt) {
        int n = std::max(1, (int)std::ceil(dt / 0.004f));
        float h = dt / n;
        for (int i = 0; i < n; ++i) {
            float a = -k * (x - t) - d * v;
            v += a * h;
            x += v * h;
        }
        if (std::fabs(x - t) < 0.04f && std::fabs(v) < 0.6f) { x = t; v = 0; }
    }
    bool settled() const { return x == t && v == 0; }
};

enum Kind { K_IDLE, K_MUSIC, K_TIMER, K_STOPWATCH, K_COPY, K_PRIVACY, K_HUD, K_NOTIFY, K_EXPANDED };
enum Hud { H_NONE, H_VOLUME, H_BRIGHT, H_CHARGE, H_AUDIO, H_SHOT, H_COPYDONE, H_COPYFAIL, H_CAPS, H_FOCUS, H_TIMERDONE };
struct View {
    int kind = K_IDLE, hud = H_NONE;
    bool operator==(const View& o) const { return kind == o.kind && hud == o.hud; }
};

struct CopyOp { std::wstring id, name; int pct = 0; double last = 0; };

static struct State {
    // short info (HUD)
    int hud = H_NONE;
    double hudAt = 0, hudUntil = 0;
    float level = 0;            // volume / brightness 0..1
    bool muted = false, flag = false;
    int audioKind = 0;
    std::wstring text;          // device name, screenshot path
    // notifications
    NotifyItem notif;
    double notifAt = 0, notifUntil = 0;
    std::deque<NotifyItem> recent;   // newest first
    // timer / stopwatch
    bool timerOn = false, timerPaused = false, timerQuiet = false;
    double timerEnd = 0, timerLeft = 0;
    int timerTotal = 0;
    std::wstring timerLabel;
    bool swOn = false, swPaused = false;
    double swStart = 0, swAccum = 0;
    std::wstring swLabel;
    // copy operations from Dateien
    std::vector<CopyOp> copies;
    // microphone / camera
    std::vector<std::wstring> mic, cam;
    // misc
    bool caps = false, focus = false;
    float peak = 0;
    // demo music
    bool demoMusic = false;
    media::Info demoInfo;
    double demoPos = 0, demoDur = 0, demoAt = 0;
} st;

static const UINT WM_ISL_VOLKEY = WM_APP + 40, WM_ISL_CAPS = WM_APP + 41;
static const UINT_PTR kTickTimer = 1, kBarsTimer = 2;
static std::atomic<HWND> g_hwnd{nullptr};
static std::atomic<bool> g_swallowVol{false}, g_capsTrack{false};

static const D2D1_COLOR_F kWhite = {1, 1, 1, 0.96f};
static D2D1_COLOR_F Al(D2D1_COLOR_F c, float a) { c.a *= a; return c; }
static D2D1_COLOR_F Gray(float a) { return Rgba(1, 1, 1, 0.55f * a); }
static const uint32_t kOrange = 0xFF9F0A, kGreen = 0x30D158, kRed = 0xFF453A, kIndigo = 0x7D7AFF;

static std::wstring Clock(double s, bool tenths = false) {
    if (s < 0) s = 0;
    long long t = (long long)std::floor(s);
    wchar_t b[32];
    if (t >= 3600) swprintf_s(b, L"%lld:%02lld:%02lld", t / 3600, (t / 60) % 60, t % 60);
    else if (tenths) swprintf_s(b, L"%lld:%02lld,%d", t / 60, t % 60, (int)((s - t) * 10));
    else swprintf_s(b, L"%lld:%02lld", t / 60, t % 60);
    return b;
}

static float TextW(const std::wstring& s, IDWriteTextFormat* f) { return MeasureText(s, f).width; }

// Left/right aligned single-line text centred on cy.
static void TextL(ID2D1DeviceContext* dc, const std::wstring& s, IDWriteTextFormat* f, float x, float cy, float maxW, D2D1_COLOR_F c) {
    DrawText(dc, s, f, D2D1::RectF(x, cy - S(12), x + std::max(1.0f, maxW), cy + S(12)), c, true);
}
static void TextR(ID2D1DeviceContext* dc, const std::wstring& s, IDWriteTextFormat* f, float right, float cy, float maxW, D2D1_COLOR_F c) {
    float w = std::min(TextW(s, f) + S(1), maxW);
    DrawText(dc, s, f, D2D1::RectF(right - w, cy - S(12), right, cy + S(12)), c, true);
}

// ---- Music source (real or demo) ----------------------------------------------------
static media::Info MusicInfo() { return st.demoMusic ? st.demoInfo : media::Get(); }
static bool MusicPlaying() { auto in = MusicInfo(); return in.has && in.playing; }
static void MusicTimeline(double& pos, double& dur) {
    if (st.demoMusic) {
        dur = st.demoDur;
        pos = st.demoPos + (st.demoInfo.playing ? NowSeconds() - st.demoAt : 0);
    } else {
        auto ex = media::GetExtra();
        dur = ex.duration;
        pos = ex.position + (MusicInfo().playing ? NowSeconds() - ex.sampledAt : 0);
    }
    if (dur > 0) pos = std::clamp(pos, 0.0, dur);
}

static double TimerLeft() {
    if (!st.timerOn) return 0;
    return st.timerPaused ? st.timerLeft : st.timerEnd - NowSeconds();
}
static double StopwatchNow() {
    if (!st.swOn) return 0;
    return st.swAccum + (st.swPaused ? 0 : NowSeconds() - st.swStart);
}

static std::wstring CapsText() { return st.caps ? T(L"Feststelltaste an", L"Caps Lock on") : T(L"Feststelltaste aus", L"Caps Lock off"); }
static std::wstring FocusText() { return st.focus ? T(L"Fokus an", L"Focus on") : T(L"Fokus aus", L"Focus off"); }
static std::wstring PercentText(int p) { return std::to_wstring(p) + L" %"; }

// =============================================================================================
class Island : public Layer {
public:
    Sp sw, shh, sr, hov;
    Spring bub;                 // second activity: small circle right of the pill (island style)
    int bubKind = K_IDLE;
    float fade = 1;
    View cur, prev;
    bool expanded = false, hovered = false, hidden = false, covered = false;
    double expandedAt = 0;
    struct Btn { D2D1_RECT_F r; int id; int arg; };
    std::vector<Btn> btns;
    int pressBtn = -1, pressArg = 0;
    bool barsOn = false;
    int artVer = -1;
    ComPtr<ID2D1Bitmap> art;
    D2D1_COLOR_F artColor = Rgba(1, 1, 1, 1);
    std::wstring shotKey;
    ComPtr<ID2D1Bitmap> shot;
    int styleNow = -1;
    bool shotWas = false;
    void shotHide(bool hide) { if (hide) { shotWas = visible_; visible_ = false; } else visible_ = shotWas; }

    enum { B_PREV = 1, B_PLAY, B_NEXT, B_TPAUSE, B_TSTOP, B_SPAUSE, B_SSTOP, B_NOTIF, B_SHOT };

    // design-px geometry
    bool notch() const { return opt.style == 1; }
    // Idle widths at 1080p: new island (iPhone 18 Pro) 83, classic island (iPhone 14 to 17 Pro, about 25 % wider) 110.
    float coreW() const { return notch() ? 185.0f : opt.style == 2 ? 110.0f : 83.0f; }
    float topY() const { return notch() ? 0.0f : 4.0f; }
    float ear() const { return 6.0f; }
    static constexpr float kMaxW = 440, kMaxH = 440, kPad = 26;
    static constexpr float kCompactH = 32;

    bool init() {
        if (!create(L"QuasarOS Island", true)) return false;
        for (Sp* s : {&sw, &shh, &sr}) { s->k = 250; s->d = 23; }
        hov.k = 400; hov.d = 34;
        bub.stiffness = 320; bub.damping = 24;
        layoutWindow();
        g_hwnd = hwnd;
        SetTimer(hwnd, kTickTimer, 250, nullptr);
        shell.add(this);
        return true;
    }

    void layoutWindow() {
        RECT m = g.monitor;
        int W = Si(kMaxW + 2 * kPad), H = Si(kMaxH + kPad);
        setBounds((m.left + m.right) / 2 - W / 2, m.top, W, H);
        styleNow = opt.style;
        Tgt t = targetFor(cur);
        sw.snap(t.w); shh.snap(t.h); sr.snap(t.r);
    }

    // ---- sizes ----
    struct Tgt { float w, h, r; };

    float wingFor(const View& v) const {
        auto* f = Font(S(13), Weight::Medium);
        float sc = 1.0f / g.scale;   // physical -> design
        float w = 0;
        switch (v.kind) {
        case K_IDLE: return 0;
        case K_MUSIC: w = 40; break;
        case K_TIMER: w = std::max(44.0f, TextW(Clock(std::ceil(TimerLeft())), Font(S(14), Weight::Semibold)) * sc + 24); break;
        case K_STOPWATCH: w = std::max(44.0f, TextW(Clock(StopwatchNow()), Font(S(14), Weight::Semibold)) * sc + 24); break;
        case K_COPY: w = 40; break;
        case K_PRIVACY: w = 32; break;
        case K_HUD:
            switch (v.hud) {
            case H_VOLUME: case H_BRIGHT: w = 74; break;
            case H_CHARGE: w = std::max(TextW(T(L"Lädt", L"Charging"), f), TextW(PercentText(SysBatteryPercent()), f) + S(30)) * sc + 22; break;
            case H_AUDIO: w = std::min(150.0f, TextW(st.text, f) * sc + 22); w = std::max(w, 40.0f); break;
            case H_SHOT: w = TextW(T(L"Bildschirmfoto", L"Screenshot"), f) * sc + 22; w = std::max(w, 50.0f); break;
            case H_COPYDONE: w = TextW(T(L"Kopiert", L"Copied"), f) * sc + 22; break;
            case H_COPYFAIL: w = TextW(T(L"Fehlgeschlagen", L"Copy failed"), f) * sc + 22; break;
            case H_CAPS: w = TextW(CapsText(), f) * sc + 22; break;
            case H_FOCUS: w = TextW(FocusText(), f) * sc + 22; break;
            case H_TIMERDONE: w = TextW(T(L"Timer abgelaufen", L"Timer done"), f) * sc + 22; break;
            default: w = 40; break;
            }
            w = std::max(w, 36.0f);
            break;
        default: return 0;
        }
        if (privacyDot(v)) w += 12;
        return w;
    }

    bool privacyOn() const { return opt.privacy && (!st.mic.empty() || !st.cam.empty()); }
    bool privacyDot(const View& v) const {
        return privacyOn() && v.kind != K_PRIVACY && v.kind != K_IDLE && v.kind != K_EXPANDED && v.kind != K_NOTIFY;
    }

    struct Sec { int type; float h; int arg; };
    enum { S_MUSIC, S_TIMER, S_STOPWATCH, S_COPY, S_PRIVACY, S_TODAY, S_NOTIFS };

    std::vector<Sec> sections() const {
        std::vector<Sec> out;
        auto in = MusicInfo();
        if (opt.music && in.has) out.push_back({S_MUSIC, 148, 0});
        if (opt.timer && st.timerOn) out.push_back({S_TIMER, 76, 0});
        if (opt.timer && st.swOn) out.push_back({S_STOPWATCH, 76, 0});
        if (opt.copy)
            for (int i = 0; i < (int)st.copies.size() && i < 2; ++i) out.push_back({S_COPY, 60, i});
        if (privacyOn()) out.push_back({S_PRIVACY, 14 + 26.0f * (float)std::min<size_t>(3, st.mic.size() + st.cam.size()), 0});
        if (out.empty()) out.push_back({S_TODAY, 82, 0});
        if (opt.notify && !st.recent.empty()) {
            int n = std::min((int)st.recent.size(), out.size() > 1 || out[0].type != S_TODAY ? 1 : 3);
            out.push_back({S_NOTIFS, 28 + 56.0f * n, n});
        }
        // Keep the card on screen: drop sections from the end.
        float total = 0;
        std::vector<Sec> fit;
        for (auto& s : out) {
            if (total + s.h > kMaxH - 40 && !fit.empty()) break;
            fit.push_back(s);
            total += s.h;
        }
        return fit;
    }

    Tgt targetFor(const View& v) const {
        if (v.kind == K_EXPANDED) {
            float h = 28;
            for (auto& s : sections()) h += s.h;
            return {notch() ? 420.0f : 372.0f, h, notch() ? 26.0f : 36.0f};
        }
        if (v.kind == K_NOTIFY) return {notch() ? 400.0f : 356.0f, notch() ? 78.0f : 72.0f, notch() ? 22.0f : 32.0f};
        float w = coreW() + 2 * wingFor(v);
        return {w, kCompactH, notch() ? 10.0f : kCompactH / 2};
    }

    View wanted() const {
        View v;
        if (expanded) { v.kind = K_EXPANDED; return v; }
        double now = NowSeconds();
        bool notifOk = opt.notify && st.notifUntil > now;
        bool hudOk = st.hud != H_NONE && st.hudUntil > now;
        if (notifOk && (!hudOk || st.notifAt >= st.hudAt)) { v.kind = K_NOTIFY; return v; }
        if (hudOk) { v.kind = K_HUD; v.hud = st.hud; return v; }
        if (opt.timer && st.timerOn) { v.kind = K_TIMER; return v; }
        if (opt.timer && st.swOn) { v.kind = K_STOPWATCH; return v; }
        if (opt.copy && !st.copies.empty()) { v.kind = K_COPY; return v; }
        if (opt.music && MusicPlaying()) { v.kind = K_MUSIC; return v; }
        if (privacyOn()) { v.kind = K_PRIVACY; return v; }
        return v;
    }

    // The next running activity after the one in the pill (iOS shows it as a separate circle).
    int secondKind() const {
        if (notch() || expanded || cur.kind == K_HUD || cur.kind == K_NOTIFY || cur.kind == K_IDLE || cur.kind == K_PRIVACY) return K_IDLE;
        const int order[] = {K_TIMER, K_STOPWATCH, K_COPY, K_MUSIC};
        const bool act[] = {opt.timer && st.timerOn, opt.timer && st.swOn, opt.copy && !st.copies.empty(), opt.music && MusicPlaying()};
        for (int i = 0; i < 4; ++i)
            if (act[i] && order[i] != cur.kind) return order[i];
        return K_IDLE;
    }

    D2D1_RECT_F bubbleRect() const {
        D2D1_RECT_F b = body();
        float a = std::clamp(bub.x, 0.0f, 1.2f);
        float D = S(kCompactH) * (0.55f + 0.45f * std::min(a, 1.0f));
        float left0 = b.right - D, left1 = b.right + S(7);
        float left = left0 + (left1 - left0) * a;
        float cy = b.top + S(kCompactH / 2) + S(1) * hov.x;
        return D2D1::RectF(left, cy - D / 2, left + D, cy + D / 2);
    }

    void refresh() {
        if (!hwnd) return;
        bool show_ = opt.on && !hidden && !covered;
        if (!show_) {
            if (visible()) show(false);
            expanded = false;
            setBars(false);
            return;
        }
        if (styleNow != opt.style) layoutWindow();
        View w = wanted();
        if (!(w == cur)) { prev = cur; cur = w; fade = 0; }
        Tgt t = targetFor(cur);
        bool hv = hovered && !expanded;
        sw.t = t.w + (hv ? 10.0f : 0.0f);
        shh.t = t.h + (hv ? 2.0f : 0.0f);
        sr.t = t.r + (hv && !notch() ? 1.0f : 0.0f);
        hov.t = hv ? 1.0f : 0.0f;
        int sk = secondKind();
        if (sk != K_IDLE) bubKind = sk;
        bub.target = sk != K_IDLE ? 1.0f : 0.0f;
        // Level bars animate while music shows.
        setBars(opt.music && MusicPlaying() && (cur.kind == K_MUSIC || cur.kind == K_EXPANDED || (sk == K_MUSIC)));
        if (!visible()) {
            show(true);
            raise();
        }
        invalidate();
    }

    void raise() {
        if (g.headless) return;
        if (hwnd) SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }

    void setBars(bool on) {
        if (on == barsOn) return;
        barsOn = on;
        if (on) SetTimer(hwnd, kBarsTimer, 33, nullptr);
        else KillTimer(hwnd, kBarsTimer);
    }

    void expand() {
        if (expanded) return;
        expanded = true;
        expandedAt = NowSeconds();
        hovered = false;
        refresh();
        if (!demo) apps::ForceForeground(hwnd);   // Esc and clicks elsewhere close it
    }
    void collapse() {
        if (!expanded) return;
        expanded = false;
        pressBtn = -1;
        refresh();
    }

    // ---- Layer ----
    bool usesGlass() const override { return false; }
    bool animating() const override {
        return visible() && (!sw.settled() || !shh.settled() || !sr.settled() || !hov.settled() || !bub.settled() || fade < 1.0f);
    }

    void update(float dt) override {
        if (!visible()) return;
        sw.step(dt); shh.step(dt); sr.step(dt); hov.step(dt); bub.step(dt);
        if (fade < 1.0f) fade = std::min(1.0f, fade + dt / 0.34f);
        // Hit region: the shape now and where it is going (no clipping while it grows).
        float W = std::max(sw.x, sw.t), H = std::max(shh.x, shh.t);
        float e = notch() ? ear() : 0;
        float cx = (float)w / 2;
        float pad = S(6);
        D2D1_RECT_F r = D2D1::RectF(cx - S(W / 2 + e) - pad, S(topY()) - pad, cx + S(W / 2 + e) + pad, S(topY() + H) + pad);
        if (r.top < 0) r.top = 0;
        std::vector<RegionRect> rr{{r, S(std::min(sr.x, sr.t)) + pad}};
        if (notch()) rr.push_back({D2D1::RectF(r.left, 0, r.right, (r.top + r.bottom) / 2), 0});
        if (bub.x > 0.01f || bub.target > 0) {
            D2D1_RECT_F br = bubbleRect();
            float farR = (float)w / 2 + S(W / 2) + S(7) + S(kCompactH);
            rr.push_back({D2D1::RectF(br.left - pad, br.top - pad, std::max(br.right, farR) + pad, br.bottom + pad), S(kCompactH / 2) + pad});
        }
        setHitRegion(rr);
    }

    D2D1_RECT_F body() const {
        float cx = (float)w / 2;
        return D2D1::RectF(cx - S(sw.x) / 2, S(topY()), cx + S(sw.x) / 2, S(topY()) + S(shh.x));
    }

    ComPtr<ID2D1Geometry> shapeGeom(const D2D1_RECT_F& b, float rad) const {
        float bw = b.right - b.left, bh = b.bottom - b.top;
        if (!notch()) {
            ComPtr<ID2D1RoundedRectangleGeometry> g;
            float r = std::min(rad, std::min(bw, bh) / 2);
            gfx.d2d->CreateRoundedRectangleGeometry(D2D1::RoundedRect(b, r, r), &g);
            return g;
        }
        // MacBook notch: attached to the top edge, round bottom corners, concave ears at the top.
        float rb = std::min(rad, std::min(bw / 2, bh - S(2)));
        float re = std::min(S(ear()), bh / 2);
        ComPtr<ID2D1PathGeometry> p;
        gfx.d2d->CreatePathGeometry(&p);
        ComPtr<ID2D1GeometrySink> s;
        p->Open(&s);
        float L = b.left, R = b.right, B = b.bottom, top = b.top;
        s->BeginFigure(D2D1::Point2F(L - re, top), D2D1_FIGURE_BEGIN_FILLED);
        s->AddLine(D2D1::Point2F(R + re, top));
        s->AddArc(D2D1::ArcSegment(D2D1::Point2F(R, top + re), D2D1::SizeF(re, re), 0, D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
        s->AddLine(D2D1::Point2F(R, B - rb));
        s->AddArc(D2D1::ArcSegment(D2D1::Point2F(R - rb, B), D2D1::SizeF(rb, rb), 0, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
        s->AddLine(D2D1::Point2F(L + rb, B));
        s->AddArc(D2D1::ArcSegment(D2D1::Point2F(L, B - rb), D2D1::SizeF(rb, rb), 0, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
        s->AddLine(D2D1::Point2F(L, top + re));
        s->AddArc(D2D1::ArcSegment(D2D1::Point2F(L - re, top), D2D1::SizeF(re, re), 0, D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
        s->EndFigure(D2D1_FIGURE_END_CLOSED);
        s->Close();
        return p;
    }

    void draw(ID2D1DeviceContext* dc) override {
        btns.clear();
        if (!opt.on) return;
        D2D1_RECT_F b = body();
        float rad = S(sr.x);
        // Soft shadow so the shape lifts off dark and light backgrounds alike.
        const int n = 7;
        for (int i = n; i >= 1; --i) {
            float t = (float)i / n;
            float grow = S(7) * t;
            D2D1_RECT_F r = D2D1::RectF(b.left - grow, b.top - grow + S(2) * t, b.right + grow, b.bottom + grow + S(2) * t);
            float rr = std::min(rad + grow, (r.bottom - r.top) / 2);
            dc->FillRoundedRectangle(D2D1::RoundedRect(r, rr, rr), Brush(dc, Rgba(0, 0, 0, 0.045f * (1.0f - t * 0.8f))));
        }
        auto geom = shapeGeom(b, rad);
        dc->FillGeometry(geom.Get(), Brush(dc, Rgba(0, 0, 0, 1)));
        // A faint edge: the black pill stays findable on a dark menu bar and dark wallpapers.
        if (!notch()) {
            ComPtr<ID2D1RoundedRectangleGeometry> edge;
            float er = std::min(rad, (b.bottom - b.top) / 2) - S(0.5f);
            gfx.d2d->CreateRoundedRectangleGeometry(D2D1::RoundedRect(D2D1::RectF(b.left + S(0.5f), b.top + S(0.5f), b.right - S(0.5f), b.bottom - S(0.5f)), er, er), &edge);
            if (edge) dc->DrawGeometry(edge.Get(), Brush(dc, Rgba(1, 1, 1, 0.16f)), S(1));
        }
        dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), geom.Get()), nullptr);
        float aPrev = std::clamp(1.0f - fade / 0.35f, 0.0f, 1.0f);
        float k = std::clamp((fade - 0.18f) / 0.62f, 0.0f, 1.0f);
        float aCur = k * k * (3 - 2 * k);
        if (aPrev > 0.01f && !(prev == cur)) drawView(dc, prev, b, aPrev, false);
        if (aCur > 0.01f) drawView(dc, cur, b, aCur, true);
        dc->PopLayer();
        if (bub.x > 0.02f) drawBubble(dc);
    }

    void drawBubble(ID2D1DeviceContext* dc) {
        D2D1_RECT_F r = bubbleRect();
        float D = r.right - r.left, cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
        float a = std::clamp(bub.x * 1.6f, 0.0f, 1.0f);
        for (int i = 4; i >= 1; --i) {
            float t = i / 4.0f, gr = S(5) * t;
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy + S(1.5f) * t), D / 2 + gr, D / 2 + gr), Brush(dc, Rgba(0, 0, 0, 0.05f * a * (1 - t * 0.8f))));
        }
        dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), D / 2, D / 2), Brush(dc, Rgba(0, 0, 0, std::min(1.0f, bub.x * 2.0f))));
        float ca = std::clamp((bub.x - 0.5f) * 2.0f, 0.0f, 1.0f);
        if (ca <= 0.01f) return;
        float k = D / S(kCompactH);
        switch (bubKind) {
        case K_MUSIC: drawArt(dc, D2D1::RectF(cx - S(10) * k, cy - S(10) * k, cx + S(10) * k, cy + S(10) * k), S(10) * k, ca); break;
        case K_TIMER: GlyphTimer(dc, cx, cy, S(17) * k, Hex(kOrange, ca), st.timerTotal > 0 ? (float)(TimerLeft() / st.timerTotal) : 1.0f); break;
        case K_STOPWATCH: GlyphTimer(dc, cx, cy, S(17) * k, Hex(kOrange, ca), (float)std::fmod(StopwatchNow(), 60.0) / 60.0f); break;
        case K_COPY: Ring(dc, cx, cy, S(8) * k, S(2.6f) * k, copyFrac(), Rgba(1, 1, 1, 0.18f * ca), Accent(ca)); break;
        }
    }

    float compactCy(const D2D1_RECT_F& b) const { return b.top + S(kCompactH / 2) + S(1) * hov.x; }

    void drawView(ID2D1DeviceContext* dc, const View& v, const D2D1_RECT_F& b, float a, bool live) {
        if (v.kind == K_EXPANDED) { drawExpanded(dc, b, a, live); return; }
        if (v.kind == K_NOTIFY) { drawNotifyCard(dc, b, a, live); return; }
        float cy = compactCy(b);
        float L = b.left + S(12), R = b.right - S(12);
        if (privacyDot(v)) {
            bool cam = !st.cam.empty();
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(R - S(3), cy), S(3.2f), S(3.2f)), Brush(dc, Hex(cam ? kGreen : kOrange, a)));
            R -= S(12);
        }
        auto* f13 = Font(S(13), Weight::Medium);
        switch (v.kind) {
        case K_MUSIC: {
            drawArt(dc, D2D1::RectF(L - S(2), cy - S(11), L + S(20), cy + S(11)), S(6), a);
            drawBars(dc, R, cy, S(1), a);
            break;
        }
        case K_TIMER: {
            GlyphTimer(dc, L + S(9), cy, S(17), Hex(kOrange, a), st.timerTotal > 0 ? (float)(TimerLeft() / st.timerTotal) : 1.0f);
            TextR(dc, Clock(std::ceil(TimerLeft())), Font(S(14), Weight::Semibold), R, cy, S(90), Hex(kOrange, a));
            break;
        }
        case K_STOPWATCH: {
            GlyphTimer(dc, L + S(9), cy, S(17), Hex(kOrange, a), (float)std::fmod(StopwatchNow(), 60.0) / 60.0f);
            TextR(dc, Clock(StopwatchNow()), Font(S(14), Weight::Semibold), R, cy, S(90), Hex(kOrange, a));
            break;
        }
        case K_COPY: {
            GlyphDocs(dc, L + S(9), cy, S(17), Accent(a));
            Ring(dc, R - S(9), cy, S(8), S(2.6f), copyFrac(), Rgba(1, 1, 1, 0.18f * a), Accent(a));
            break;
        }
        case K_PRIVACY: {
            bool cam = !st.cam.empty();
            if (cam) GlyphCamera(dc, L + S(9), cy, S(17), Hex(kGreen, a));
            else GlyphMic(dc, L + S(9), cy, S(17), Hex(kOrange, a));
            float dx = R - S(4);
            if (!st.cam.empty()) { dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(dx, cy), S(3.5f), S(3.5f)), Brush(dc, Hex(kGreen, a))); dx -= S(11); }
            if (!st.mic.empty()) dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(dx, cy), S(3.5f), S(3.5f)), Brush(dc, Hex(kOrange, a)));
            break;
        }
        case K_HUD: drawHud(dc, v.hud, L, R, cy, a, f13); break;
        default: break;
        }
    }

    float copyFrac() const {
        if (st.copies.empty()) return 0;
        float s = 0;
        for (auto& c : st.copies) s += c.pct;
        return s / (100.0f * st.copies.size());
    }

    void drawLevel(ID2D1DeviceContext* dc, float x0, float x1, float cy, float level, bool dim, float a) {
        float hh = S(5.5f);
        D2D1_RECT_F tr = D2D1::RectF(x0, cy - hh / 2, x1, cy + hh / 2);
        dc->FillRoundedRectangle(D2D1::RoundedRect(tr, hh / 2, hh / 2), Brush(dc, Rgba(1, 1, 1, 0.20f * a)));
        float fw = (x1 - x0) * std::clamp(level, 0.0f, 1.0f);
        if (fw > 0.5f) {
            D2D1_RECT_F fr = D2D1::RectF(x0, tr.top, x0 + std::max(fw, hh), tr.bottom);
            dc->FillRoundedRectangle(D2D1::RoundedRect(fr, hh / 2, hh / 2), Brush(dc, dim ? Rgba(1, 1, 1, 0.45f * a) : Al(kWhite, a)));
        }
    }

    void drawHud(ID2D1DeviceContext* dc, int hud, float L, float R, float cy, float a, IDWriteTextFormat* f) {
        switch (hud) {
        case H_VOLUME:
            glyph::Speaker(dc, L + S(9), cy, S(17), Al(kWhite, a), st.muted ? 0.0f : st.level);
            drawLevel(dc, R - S(58), R, cy, st.muted ? 0.0f : st.level, st.muted, a);
            break;
        case H_BRIGHT:
            glyph::Sun(dc, L + S(9), cy, S(18), Al(kWhite, a));
            drawLevel(dc, R - S(58), R, cy, st.level, false, a);
            break;
        case H_CHARGE: {
            TextL(dc, T(L"Lädt", L"Charging"), f, L, cy, R - L, Al(kWhite, a));
            int p = SysBatteryPercent();
            glyph::Battery(dc, R - S(12), cy, S(19), Hex(kGreen, a), p / 100.0f, true);
            TextR(dc, PercentText(p), f, R - S(28), cy, S(60), Hex(kGreen, a));
            break;
        }
        case H_AUDIO:
            if (st.audioKind == 1) GlyphHeadphones(dc, L + S(9), cy, S(18), Al(kWhite, a));
            else glyph::Speaker(dc, L + S(9), cy, S(17), Al(kWhite, a), 1.0f);
            TextR(dc, st.text, f, R, cy, R - L - S(26), Al(kWhite, a));
            break;
        case H_SHOT: {
            D2D1_RECT_F tr = D2D1::RectF(L - S(2), cy - S(10), L + S(30), cy + S(10));
            if (shot) {
                auto sz = shot->GetSize();
                float ar = sz.height > 0 ? sz.width / sz.height : 1.6f;
                float tw = std::min(S(34), S(20) * ar), th = tw / ar;
                tr = D2D1::RectF(L - S(2), cy - th / 2, L - S(2) + tw, cy + th / 2);
                ComPtr<ID2D1RoundedRectangleGeometry> clip;
                gfx.d2d->CreateRoundedRectangleGeometry(D2D1::RoundedRect(tr, S(3), S(3)), &clip);
                dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), clip.Get(), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                                     D2D1::IdentityMatrix(), a), nullptr);
                dc->DrawBitmap(shot.Get(), tr, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                dc->PopLayer();
            } else {
                dc->FillRoundedRectangle(D2D1::RoundedRect(tr, S(3), S(3)), Brush(dc, Rgba(1, 1, 1, 0.25f * a)));
            }
            TextR(dc, T(L"Bildschirmfoto", L"Screenshot"), f, R, cy, R - L - S(36), Al(kWhite, a));
            break;
        }
        case H_COPYDONE:
            GlyphCheck(dc, L + S(9), cy, S(16), Hex(kGreen, a));
            TextR(dc, T(L"Kopiert", L"Copied"), f, R, cy, R - L, Al(kWhite, a));
            break;
        case H_COPYFAIL:
            GlyphCross(dc, L + S(9), cy, S(13), Hex(kRed, a), S(2.2f));
            TextR(dc, T(L"Fehlgeschlagen", L"Copy failed"), f, R, cy, R - L, Hex(kRed, a));
            break;
        case H_CAPS:
            GlyphCaps(dc, L + S(9), cy, S(17), st.caps ? Hex(kGreen, a) : Gray(a));
            TextR(dc, CapsText(), f, R, cy, R - L, Al(kWhite, a));
            break;
        case H_FOCUS:
            glyph::Moon(dc, L + S(9), cy, S(18), st.focus ? Hex(kIndigo, a) : Gray(a));
            TextR(dc, FocusText(), f, R, cy, R - L, st.focus ? Hex(kIndigo, a) : Al(kWhite, a));
            break;
        case H_TIMERDONE:
            GlyphTimer(dc, L + S(9), cy, S(17), Hex(kOrange, a), 0.0f);
            TextR(dc, T(L"Timer abgelaufen", L"Timer done"), f, R, cy, R - L, Hex(kOrange, a));
            break;
        }
    }

    // ---- album art ----
    void ensureArt(ID2D1DeviceContext* dc) {
        if (st.demoMusic) {
            if (artVer == -100) return;
            artVer = -100;
            // Synthetic cover: deep blue with an orange sun and stripes.
            const int N = 96;
            std::vector<uint8_t> px((size_t)N * N * 4);
            for (int y = 0; y < N; ++y)
                for (int x = 0; x < N; ++x) {
                    float fy = (float)y / N;
                    float r = 0.10f + 0.35f * fy, gg = 0.12f + 0.10f * fy, bb = 0.38f - 0.12f * fy;
                    float dx = x - N * 0.62f, dy = y - N * 0.42f;
                    if (dx * dx + dy * dy < (N * 0.22f) * (N * 0.22f)) { r = 1.0f; gg = 0.58f; bb = 0.18f; }
                    if (y > N * 0.70f && ((y / 5) % 2 == 0)) { r *= 0.6f; gg *= 0.6f; bb *= 0.8f; }
                    uint8_t* p = &px[((size_t)y * N + x) * 4];
                    p[0] = (uint8_t)(bb * 255); p[1] = (uint8_t)(gg * 255); p[2] = (uint8_t)(r * 255); p[3] = 255;
                }
            art.Reset();
            dc->CreateBitmap(D2D1::SizeU(N, N), px.data(), N * 4,
                             D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)), &art);
            artColor = Hex(0xFF9A3C);
            return;
        }
        auto ex = media::GetExtra();
        if (ex.artVersion == artVer) return;
        artVer = ex.artVersion;
        art.Reset();
        artColor = Rgba(1, 1, 1, 1);
        if (ex.art && !ex.art->empty()) {
            D2D1_COLOR_F avg{};
            ComPtr<ID2D1Bitmap> bm = DecodePicture(dc, ex.art->data(), ex.art->size(), Si(160));
            art = bm;
            // Average colour (from a tiny decode) tints the level bars like on iOS.
            ComPtr<IWICStream> s;
            ComPtr<IWICBitmapDecoder> d;
            ComPtr<IWICBitmapFrameDecode> fr;
            ComPtr<IWICBitmapScaler> sc;
            ComPtr<IWICFormatConverter> cv;
            if (SUCCEEDED(gfx.wic->CreateStream(&s)) && SUCCEEDED(s->InitializeFromMemory((BYTE*)ex.art->data(), (DWORD)ex.art->size())) &&
                SUCCEEDED(gfx.wic->CreateDecoderFromStream(s.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &d)) &&
                SUCCEEDED(d->GetFrame(0, &fr)) && SUCCEEDED(gfx.wic->CreateBitmapScaler(&sc)) &&
                SUCCEEDED(sc->Initialize(fr.Get(), 8, 8, WICBitmapInterpolationModeFant)) && SUCCEEDED(gfx.wic->CreateFormatConverter(&cv)) &&
                SUCCEEDED(cv->Initialize(sc.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom))) {
                uint8_t px[8 * 8 * 4];
                if (SUCCEEDED(cv->CopyPixels(nullptr, 32, sizeof(px), px))) {
                    // Most colourful pixel wins over the plain average (covers are often dark).
                    float best = -1;
                    for (int i = 0; i < 64; ++i) {
                        float r = px[i * 4 + 2] / 255.0f, gg = px[i * 4 + 1] / 255.0f, bb = px[i * 4] / 255.0f;
                        float mx = std::max({r, gg, bb}), mn = std::min({r, gg, bb});
                        float score = (mx - mn) * 1.5f + mx * 0.5f;
                        if (score > best) { best = score; avg = Rgba(r, gg, bb, 1); }
                    }
                    float mx = std::max({avg.r, avg.g, avg.b});
                    if (mx < 0.75f && mx > 0.01f) { float k = 0.75f / mx; avg.r *= k; avg.g *= k; avg.b *= k; }
                    if (mx <= 0.01f) avg = Rgba(1, 1, 1, 1);
                    artColor = Rgba(std::min(1.0f, avg.r * 0.8f + 0.2f), std::min(1.0f, avg.g * 0.8f + 0.2f), std::min(1.0f, avg.b * 0.8f + 0.2f), 1);
                }
            }
        }
    }

    void drawArt(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, float rad, float a) {
        ensureArt(dc);
        if (art) {
            ComPtr<ID2D1RoundedRectangleGeometry> clip;
            gfx.d2d->CreateRoundedRectangleGeometry(D2D1::RoundedRect(r, rad, rad), &clip);
            dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), clip.Get(), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), a), nullptr);
            auto sz = art->GetSize();
            // centre-crop to a square
            float side = std::min(sz.width, sz.height);
            D2D1_RECT_F src = D2D1::RectF((sz.width - side) / 2, (sz.height - side) / 2, (sz.width + side) / 2, (sz.height + side) / 2);
            dc->DrawBitmap(art.Get(), r, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, src);
            dc->PopLayer();
        } else {
            dc->FillRoundedRectangle(D2D1::RoundedRect(r, rad, rad), Brush(dc, Rgba(1, 1, 1, 0.16f * a)));
            DrawText(dc, L"\u266A", Font((r.bottom - r.top) * 0.6f, Weight::Regular, true), r, Gray(a));
        }
    }

    // Level bars like the iOS "now playing" waveform; driven by the real output peak.
    void drawBars(ID2D1DeviceContext* dc, float right, float cy, float k, float a) {
        bool playing = MusicPlaying();
        double t = NowSeconds();
        const int nb = 4;
        float bw = S(3.0f) * k, gap = S(2.6f) * k, maxH = S(15) * k, minH = S(3.0f) * k;
        float x = right - nb * bw - (nb - 1) * gap;
        float lvl = demo ? 0.55f + 0.35f * (float)std::sin(t * 2.1) : std::min(1.0f, st.peak * 1.6f);
        static const float ph[nb] = {0.0f, 1.7f, 3.1f, 4.4f}, fq[nb] = {7.3f, 9.1f, 6.2f, 8.4f};
        for (int i = 0; i < nb; ++i) {
            float wob = 0.5f + 0.5f * (float)std::sin(t * fq[i] + ph[i]) * (float)std::cos(t * fq[i] * 0.37 + ph[i] * 2);
            float hh = playing ? minH + (maxH - minH) * std::clamp(lvl * (0.35f + 0.65f * wob), 0.0f, 1.0f) : minH;
            D2D1_RECT_F r = D2D1::RectF(x, cy - hh / 2, x + bw, cy + hh / 2);
            dc->FillRoundedRectangle(D2D1::RoundedRect(r, bw / 2, bw / 2), Brush(dc, Al(artColor, a)));
            x += bw + gap;
        }
    }

    // ---- notification card ----
    void drawNotifyCard(ID2D1DeviceContext* dc, const D2D1_RECT_F& b, float a, bool live) {
        auto& n = st.notif;
        float pad = S(16);
        float ic = S(38);
        float cy = (b.top + b.bottom) / 2 + (notch() ? S(3) : 0);
        D2D1_RECT_F ir = D2D1::RectF(b.left + pad, cy - ic / 2, b.left + pad + ic, cy + ic / 2);
        DrawNotifyIcon(dc, n.icon, ir, a);
        float tx = ir.right + S(12), tr = b.right - pad - S(4);
        TextL(dc, n.app, Font(S(11.5f), Weight::Medium), tx, cy - S(17), tr - tx - S(50), Gray(a));
        TextR(dc, T(L"jetzt", L"now"), Font(S(11.5f)), tr, cy - S(17), S(60), Gray(a));
        TextL(dc, n.title, Font(S(13.5f), Weight::Semibold), tx, cy + S(0.5f), tr - tx, Al(kWhite, a));
        TextL(dc, n.text, Font(S(12.5f)), tx, cy + S(17), tr - tx, Rgba(1, 1, 1, 0.72f * a));
        if (live) btns.push_back({b, B_NOTIF, -1});
    }

    // ---- expanded card ----
    void drawExpanded(ID2D1DeviceContext* dc, const D2D1_RECT_F& b, float a, bool live) {
        float x0 = b.left + S(20), x1 = b.right - S(20);
        float y = b.top + S(14);
        auto secs = sections();
        for (size_t i = 0; i < secs.size(); ++i) {
            auto& s = secs[i];
            float h = S(s.h);
            if (y + h > b.bottom + S(6)) break;   // still growing
            if (i > 0) dc->FillRectangle(D2D1::RectF(x0, y - S(0.5f), x1, y + S(0.5f)), Brush(dc, Rgba(1, 1, 1, 0.10f * a)));
            D2D1_RECT_F r = D2D1::RectF(x0, y, x1, y + h);
            switch (s.type) {
            case S_MUSIC: secMusic(dc, r, a, live); break;
            case S_TIMER: secTimer(dc, r, a, live, false); break;
            case S_STOPWATCH: secTimer(dc, r, a, live, true); break;
            case S_COPY: secCopy(dc, r, a, s.arg); break;
            case S_PRIVACY: secPrivacy(dc, r, a); break;
            case S_TODAY: secToday(dc, r, a); break;
            case S_NOTIFS: secNotifs(dc, r, a, live, s.arg); break;
            }
            y += h;
        }
    }

    void button(ID2D1DeviceContext* dc, bool live, float cx, float cy, float half, int id, int arg = 0) {
        D2D1_RECT_F r = D2D1::RectF(cx - half, cy - half, cx + half, cy + half);
        if (live) btns.push_back({r, id, arg});
        if (pressBtn == id && pressArg == arg && live)
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), half * 0.9f, half * 0.9f), Brush(dc, Rgba(1, 1, 1, 0.14f)));
    }

    void secMusic(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, float a, bool live) {
        auto in = MusicInfo();
        float art = S(58);
        D2D1_RECT_F ar = D2D1::RectF(r.left, r.top + S(8), r.left + art, r.top + S(8) + art);
        drawArt(dc, ar, S(13), a);
        float tx = ar.right + S(14);
        float tw = r.right - tx - S(36);
        TextL(dc, in.title.empty() ? std::wstring(T(L"Unbekannter Titel", L"Unknown title")) : in.title, Font(S(15), Weight::Semibold), tx,
              r.top + S(26), tw, Al(kWhite, a));
        TextL(dc, in.artist, Font(S(13.5f)), tx, r.top + S(46), tw, Gray(a));
        drawBars(dc, r.right, r.top + S(26), 1.25f, a);
        double pos = 0, dur = 0;
        MusicTimeline(pos, dur);
        float py = r.top + S(88);
        if (dur > 1) {
            auto* f = Font(S(11), Weight::Medium);
            TextL(dc, Clock(pos), f, r.left, py, S(44), Gray(a));
            TextR(dc, L"-" + Clock(dur - pos), f, r.right, py, S(48), Gray(a));
            float bx0 = r.left + S(42), bx1 = r.right - S(46);
            drawLevel(dc, bx0, bx1, py, (float)(pos / dur), false, a);
        }
        float cy = r.top + S(124), cx = (r.left + r.right) / 2;
        D2D1_COLOR_F c = Al(kWhite, a);
        glyph::Next(dc, cx - S(66), cy, S(22), c, true);
        if (in.playing) glyph::Pause(dc, cx, cy, S(28), c); else glyph::Play(dc, cx + S(2), cy, S(28), c);
        glyph::Next(dc, cx + S(66), cy, S(22), c, false);
        button(dc, live, cx - S(66), cy, S(22), B_PREV);
        button(dc, live, cx, cy, S(24), B_PLAY);
        button(dc, live, cx + S(66), cy, S(22), B_NEXT);
    }

    void secTimer(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, float a, bool live, bool stopwatch) {
        float cy = (r.top + r.bottom) / 2;
        bool paused = stopwatch ? st.swPaused : st.timerPaused;
        float c1 = r.left + S(24), c2 = r.left + S(80);
        dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(c1, cy), S(23), S(23)), Brush(dc, Hex(kOrange, 0.26f * a)));
        if (paused) glyph::Play(dc, c1 + S(2), cy, S(18), Hex(kOrange, a));
        else glyph::Pause(dc, c1, cy, S(18), Hex(kOrange, a));
        dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(c2, cy), S(23), S(23)), Brush(dc, Rgba(1, 1, 1, 0.18f * a)));
        GlyphCross(dc, c2, cy, S(12), Al(kWhite, a), S(2.4f));
        button(dc, live, c1, cy, S(24), stopwatch ? B_SPAUSE : B_TPAUSE);
        button(dc, live, c2, cy, S(24), stopwatch ? B_SSTOP : B_TSTOP);
        std::wstring label = stopwatch ? (st.swLabel.empty() ? std::wstring(T(L"Stoppuhr", L"Stopwatch")) : st.swLabel)
                                       : (st.timerLabel.empty() ? std::wstring(L"Timer") : st.timerLabel);
        TextR(dc, label, Font(S(12.5f), Weight::Medium), r.right, cy - S(17), r.right - c2 - S(40), Gray(a));
        std::wstring time = stopwatch ? Clock(StopwatchNow(), true) : Clock(std::ceil(TimerLeft()));
        TextR(dc, time, Font(S(32), Weight::Regular), r.right, cy + S(9), S(220), Hex(kOrange, a));
    }

    void secCopy(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, float a, int idx) {
        if (idx >= (int)st.copies.size()) return;
        auto& op = st.copies[idx];
        float cy = (r.top + r.bottom) / 2;
        float cx = r.left + S(20);
        Ring(dc, cx, cy, S(18), S(3.5f), op.pct / 100.0f, Rgba(1, 1, 1, 0.16f * a), Accent(a));
        GlyphDocs(dc, cx, cy, S(15), Al(kWhite, a));
        float tx = r.left + S(52);
        TextL(dc, op.name.empty() ? std::wstring(T(L"Dateien", L"Files")) : op.name, Font(S(13.5f), Weight::Semibold), tx, cy - S(9), r.right - tx, Al(kWhite, a));
        TextL(dc, std::wstring(T(L"Kopieren … ", L"Copying… ")) + PercentText(op.pct), Font(S(12)), tx, cy + S(10), r.right - tx, Gray(a));
    }

    void secPrivacy(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, float a) {
        float y = r.top + S(20);
        int n = 0;
        auto row = [&](const std::wstring& app, bool cam) {
            if (n++ >= 3) return;
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(r.left + S(6), y), S(4), S(4)), Brush(dc, Hex(cam ? kGreen : kOrange, a)));
            std::wstring what = cam ? T(L"Kamera", L"Camera") : T(L"Mikrofon", L"Microphone");
            auto* f = Font(S(13));
            TextL(dc, what, f, r.left + S(20), y, S(100), Gray(a));
            TextL(dc, app, Font(S(13), Weight::Medium), r.left + S(20) + TextW(what, f) + S(8), y, r.right - r.left - S(130), Al(kWhite, a));
            y += S(26);
        };
        for (auto& c : st.cam) row(c, true);
        for (auto& m : st.mic) row(m, false);
    }

    void secToday(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, float a) {
        SYSTEMTIME t;
        GetLocalTime(&t);
        wchar_t tm[16];
        swprintf_s(tm, L"%02d:%02d", t.wHour, t.wMinute);
        wchar_t date[80] = {};
        // Long date in the UI language (weekday and day, the way that language writes it).
        GetDateFormatEx(LocaleName(), DATE_LONGDATE, &t, nullptr, date, 80, nullptr);
        float cy = (r.top + r.bottom) / 2;
        TextL(dc, tm, Font(S(34), Weight::Semibold), r.left, cy - S(10), S(200), Al(kWhite, a));
        TextL(dc, date, Font(S(13)), r.left + S(1), cy + S(20), r.right - r.left - S(110), Gray(a));
        if (SysHasBattery()) {
            int p = SysBatteryPercent();
            glyph::Battery(dc, r.right - S(14), cy - S(8), S(22), p <= 20 ? Hex(kRed, a) : Al(kWhite, a), p / 100.0f, false);
            TextR(dc, PercentText(p), Font(S(13), Weight::Medium), r.right - S(34), cy - S(8), S(80), Al(kWhite, a));
        }
    }

    void secNotifs(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, float a, bool live, int n) {
        TextL(dc, T(L"Mitteilungen", L"Notifications"), Font(S(12), Weight::Semibold), r.left, r.top + S(14), S(200), Gray(a));
        float y = r.top + S(28);
        for (int i = 0; i < n && i < (int)st.recent.size(); ++i) {
            auto& it = st.recent[i];
            float cy = y + S(28);
            D2D1_RECT_F ir = D2D1::RectF(r.left, cy - S(17), r.left + S(34), cy + S(17));
            DrawNotifyIcon(dc, it.icon, ir, a);
            float tx = ir.right + S(12);
            TextL(dc, it.app, Font(S(11.5f), Weight::Medium), tx, cy - S(16), r.right - tx - S(60), Gray(a));
            TextR(dc, Ago(it.at), Font(S(11.5f)), r.right, cy - S(16), S(70), Gray(a));
            TextL(dc, it.title, Font(S(13), Weight::Semibold), tx, cy + S(0.5f), r.right - tx, Al(kWhite, a));
            TextL(dc, it.text, Font(S(12.5f)), tx, cy + S(16.5f), r.right - tx, Rgba(1, 1, 1, 0.7f * a));
            if (live) btns.push_back({D2D1::RectF(r.left, y, r.right, y + S(56)), B_NOTIF, i});
            y += S(56);
        }
    }

    // ---- input ----
    bool inShape(float mx, float my) const {
        if (bub.x > 0.5f) {
            D2D1_RECT_F br = bubbleRect();
            if (PtIn(br, mx, my)) return true;
        }
        D2D1_RECT_F b = body();
        float e = notch() ? S(ear()) : 0;
        return mx >= b.left - e && mx < b.right + e && my >= b.top - S(1) && my < b.bottom + S(1);
    }

    const Btn* btnAt(float mx, float my) const {
        for (auto& b : btns)
            if (PtIn(b.r, mx, my)) return &b;
        return nullptr;
    }

    void onMouseMove(float mx, float my) override {
        bool h = inShape(mx, my);
        if (h != hovered) { hovered = h; refresh(); }
    }
    void onMouseLeave() override {
        if (hovered) { hovered = false; refresh(); }
    }

    void onMouseDown(float mx, float my, int button) override {
        if (button != 0) return;
        if (!inShape(mx, my)) { collapse(); return; }
        if (!expanded) {
            if (cur.kind == K_HUD && cur.hud == H_SHOT && !st.text.empty()) { if (!markup::Open(st.text, true)) OpenFile(st.text); return; }
            if (cur.kind == K_NOTIFY) { activateNotif(-1); return; }
            expand();
            return;
        }
        if (const Btn* b = btnAt(mx, my)) { pressBtn = b->id; pressArg = b->arg; invalidate(); }
    }

    void onMouseUp(float mx, float my, int button) override {
        if (button != 0 || pressBtn < 0) return;
        int id = pressBtn, arg = pressArg;
        pressBtn = -1;
        invalidate();
        const Btn* b = btnAt(mx, my);
        if (!b || b->id != id || b->arg != arg) return;
        switch (id) {
        case B_PREV: musicCommand(3); break;
        case B_PLAY: musicCommand(1); break;
        case B_NEXT: musicCommand(2); break;
        case B_TPAUSE: IslandPauseTimer(!st.timerPaused); break;
        case B_TSTOP: IslandStopTimer(); break;
        case B_SPAUSE: IslandPauseStopwatch(!st.swPaused); break;
        case B_SSTOP: IslandStopStopwatch(); break;
        case B_NOTIF: activateNotif(arg); break;
        }
    }

    void musicCommand(int c) {
        if (st.demoMusic) {
            if (c == 1) {
                double pos, dur;
                MusicTimeline(pos, dur);
                st.demoPos = pos;
                st.demoAt = NowSeconds();
                st.demoInfo.playing = !st.demoInfo.playing;
            }
            refresh();
            return;
        }
        media::Command(c);
    }

    void activateNotif(int idx) {
        NotifyItem n = idx < 0 ? st.notif : (idx < (int)st.recent.size() ? st.recent[idx] : NotifyItem{});
        if (idx < 0) st.notifUntil = 0;
        collapse();
        refresh();
        if (demo) return;
        if (n.onClick) n.onClick();
        else if (!n.aumid.empty()) apps::Open(L"shell:AppsFolder\\" + n.aumid);
    }

    static void OpenFile(const std::wstring& p) {
        if (demo) return;
        ShellExecuteW(nullptr, L"open", p.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }

    bool onKey(UINT vk, bool down) override {
        if (down && vk == VK_ESCAPE) { collapse(); return true; }
        return false;
    }
    void onActivate(bool active) override {
        if (!active && expanded && !demo && NowSeconds() - expandedAt > 0.3) collapse();
    }

    LRESULT onOtherMessage(UINT msg, WPARAM wp, LPARAM, bool& handled) override;
    void tick();
};

static Island* g_island = nullptr;
static bool g_started = false;
static double g_unhiddenAt = 0;
static int g_pollCount = 0;

void Island::tick() {
    double now = NowSeconds();
    if (!demo && opt.on && !g.headless) SysTrackForeground();
    // Finished timer
    if (st.timerOn && !st.timerPaused && st.timerEnd - now <= 0 && st.timerQuiet) {
        st.timerOn = false;   // the Clock app rings it (sound and a notification)
        refresh();
    } else if (st.timerOn && !st.timerPaused && st.timerEnd - now <= 0) {
        st.timerOn = false;
        st.hud = H_TIMERDONE;
        st.hudAt = now;
        st.hudUntil = now + (demo ? 60 : 6);
        if (!demo && !g.headless && opt.on && opt.timer) PlaySoundW(L"SystemExclamation", nullptr, SND_ALIAS | SND_ASYNC | SND_NODEFAULT);
    }
    // Copy operations that stopped reporting
    st.copies.erase(std::remove_if(st.copies.begin(), st.copies.end(), [&](const CopyOp& c) { return now - c.last > 90; }), st.copies.end());
    if (++g_pollCount >= 8) {   // about every 2 s
        g_pollCount = 0;
        if (!demo && opt.on) SysPoll();
        // The monitor or its size changed (WM_DISPLAYCHANGE updates g.monitor).
        RECT m = g.monitor;
        int W = Si(kMaxW + 2 * kPad);
        if (x != (m.left + m.right) / 2 - W / 2 || y != m.top) layoutWindow();
    }
    if (hovered && cur.kind == K_NOTIFY) st.notifUntil = std::max(st.notifUntil, now + 1.0);
    View wv = wanted();
    bool timeShown = cur.kind == K_TIMER || cur.kind == K_STOPWATCH || cur.kind == K_EXPANDED || (cur.kind == K_MUSIC);
    if (!(wv == cur) || timeShown) refresh();
}

LRESULT Island::onOtherMessage(UINT msg, WPARAM wp, LPARAM, bool& handled) {
    if (msg == WM_TIMER && wp == kTickTimer) { handled = true; tick(); return 0; }
    if (msg == WM_TIMER && wp == kBarsTimer) {
        handled = true;
        if (!demo) {
            float p = SysPeak();
            st.peak = std::max(p, st.peak * 0.82f);
        }
        invalidate();
        return 0;
    }
    if (msg == WM_ISL_VOLKEY) { handled = true; if (!demo) SysVolumeKey((int)wp - 1); return 0; }
    if (msg == WM_ISL_CAPS) { handled = true; OnCaps(!st.caps); return 0; }
    return 0;
}

// ---- events ---------------------------------------------------------------------------------
static void ShowHud(int hud, double secs) {
    double now = NowSeconds();
    st.hud = hud;
    st.hudAt = now;
    st.hudUntil = now + (demo ? std::max(secs, 60.0) : secs);
    if (g_island) g_island->refresh();
}

void OnVolume(float level, bool muted, bool show) {
    st.level = level;
    st.muted = muted;
    if (show && opt.on && opt.volume) ShowHud(H_VOLUME, 1.8);
}

void OnAudioDevice(const std::wstring& name, int kind) {
    if (!opt.on || !opt.audio) return;
    st.text = name;
    st.audioKind = kind;
    ShowHud(H_AUDIO, 3.0);
}

void OnCharging(bool charging, int percent, bool show) {
    if (charging && show && opt.on && opt.battery) ShowHud(H_CHARGE, 3.5);
    (void)percent;
}

void OnCaps(bool on) {
    st.caps = on;
    if (opt.on && opt.keys) ShowHud(H_CAPS, 1.6);
}

bool FocusOn() { return st.focus; }
void SetCapsQuiet(bool on) { st.caps = on; }
void SetFocusQuiet(bool on) { st.focus = on; }

void OnPrivacy(const std::vector<std::wstring>& mic, const std::vector<std::wstring>& cam) {
    if (mic == st.mic && cam == st.cam) return;
    st.mic = mic;
    st.cam = cam;
    if (g_island) g_island->refresh();
}

std::deque<NotifyEntry> g_history;   // Notification Center (see IslandNotifyHistory)

void OnNotification(const NotifyItem& n, bool popup) {
    g_history.erase(std::remove_if(g_history.begin(), g_history.end(), [&](const NotifyEntry& r) {
        return r.app == n.app && r.title == n.title && r.text == n.text;
    }), g_history.end());
    g_history.push_front(NotifyEntry{n.app, n.title, n.text, n.icon, n.at > 0 ? n.at : NowSeconds(), n.onClick});
    while (g_history.size() > 50) g_history.pop_back();
    // Apps that replace a toast (same text again) show up once, not every time.
    static std::map<std::wstring, double> lastPopup;
    std::wstring key = n.aumid + L"|" + n.app + L"|" + n.title + L"|" + n.text;
    double now = NowSeconds();
    if (lastPopup.size() > 200) lastPopup.clear();
    if (popup) {
        auto f = lastPopup.find(key);
        if (f != lastPopup.end() && now - f->second < 30) popup = false;
        else lastPopup[key] = now;
    }
    st.recent.erase(std::remove_if(st.recent.begin(), st.recent.end(), [&](const NotifyItem& r) {
        return r.app == n.app && r.title == n.title && r.text == n.text;
    }), st.recent.end());
    st.recent.push_front(n);
    while (st.recent.size() > 8) st.recent.pop_back();
    if (!opt.on || !opt.notify) return;
    if (popup && !st.focus) {
        st.notif = n;
        st.notifAt = NowSeconds();
        st.notifUntil = st.notifAt + (demo ? 600 : 4.5);
        if (opt.banners) BannerShow(n);
    }
    // Several messages from one app within a few minutes: Quasar Intelligence sums them up in one
    // notification (nothing happens when it is off or Ollama is not there).
    const wchar_t* summaryTitle = T(L"Zusammenfassung", L"Summary");
    if (popup && !demo && n.title != summaryTitle) {
        static std::map<std::wstring, double> lastSummary;
        int same = 0;
        std::wstring all;
        for (auto& r : st.recent)
            if (r.app == n.app && r.title != summaryTitle && now - r.at < 180) { ++same; all += r.title + L": " + r.text + L"\n"; }
        if (same >= 3 && now - lastSummary[n.app] > 120) {
            lastSummary[n.app] = now;
            std::wstring app = n.app, icon = n.icon;
            q::AiSummarize(all, [app, icon](std::wstring sum) {
                if (sum.empty()) return;
                NotifyItem s;
                s.app = app;
                s.title = T(L"Zusammenfassung", L"Summary");
                s.text = sum;
                s.icon = icon;
                s.at = NowSeconds();
                OnNotification(s, true);
            });
        }
    }
    if (g_island) g_island->refresh();
}

static void ApplyKeyFlags() {
    bool live = g_started && !demo && opt.on && g_island && !g_island->hidden;
    g_swallowVol = live && opt.volume;
    g_capsTrack = live && opt.keys;
}

} // namespace q::isl

namespace q {
std::vector<NotifyEntry> IslandNotifyHistory() { return std::vector<NotifyEntry>(isl::g_history.begin(), isl::g_history.end()); }
void IslandNotifyClear() { isl::g_history.clear(); }
} // namespace q

// =============================================================================================
namespace q {
using namespace isl;

// System monitors and the notification reader run only while something needs them.
static bool g_sysOn = false, g_notifyOn = false;
static void ApplySources(bool stopAll = false) {
    if (demo) return;
    bool sysWant = !stopAll && opt.on;
    bool notifyWant = !stopAll && opt.on && opt.notify;
    if (sysWant && !g_sysOn) { SysStart(); SysCapsResync(); }
    if (!sysWant && g_sysOn) SysStop();
    g_sysOn = sysWant;
    if (notifyWant && !g_notifyOn) NotifyStart();
    if (!notifyWant && g_notifyOn) NotifyStop();
    g_notifyOn = notifyWant;
    media::SetIslandPolling(!stopAll && opt.on && opt.music);
}

void IslandStart() {
    if (g_started) return;
    opt.load();
    if (!g_island) {
        g_island = new Island();
        if (!g_island->init()) { Log(L"island: layer failed"); delete g_island; g_island = nullptr; return; }
    } else {
        SetTimer(g_island->hwnd, kTickTimer, 250, nullptr);
    }
    g_started = true;
    if (!demo) g_island->hidden = BarsHidden();   // same state as the menu bar and the Dock
    ApplySources();
    ApplyKeyFlags();
    g_island->refresh();
    if (menubar) menubar->applySettings();
    Log(L"island started (on=%d style=%d)", opt.on, opt.style);
}

void IslandStop() {
    if (!g_started) return;
    g_swallowVol = false;
    g_capsTrack = false;
    ApplySources(true);
    FloatersClear();
    if (g_island) {
        KillTimer(g_island->hwnd, kTickTimer);
        KillTimer(g_island->hwnd, kBarsTimer);
        g_island->show(false);
    }
    g_started = false;
}

void IslandApplySettings() {
    if (!g_started) return;
    opt.load();
    ApplySources();
    if (!opt.on || !opt.banners) FloatersClear();
    ApplyKeyFlags();
    if (g_island) g_island->refresh();
    if (menubar) menubar->applySettings();
}

void IslandSetHidden(bool hidden) {
    if (!g_island) return;
    if (g_island->hidden && !hidden) g_unhiddenAt = NowSeconds();
    g_island->hidden = hidden;
    ApplyKeyFlags();
    g_island->refresh();
    if (!hidden) g_island->raise();   // stay above the menu bar that was just shown again
    FloatersHide(hidden);
}

bool IslandShape(D2D1_RECT_F& r, float& radius, bool& notch) {
    if (!g_island || !g_started || !opt.on || g_island->hidden) return false;
    D2D1_RECT_F b = g_island->body();
    r = D2D1::RectF(b.left + g_island->x, b.top + g_island->y, b.right + g_island->x, b.bottom + g_island->y);
    radius = S(g_island->sr.x);
    notch = g_island->notch();
    return true;
}

void IslandSetCovered(bool covered) {
    if (!g_island || g_island->covered == covered) return;
    g_island->covered = covered;
    if (covered) g_island->collapse();
    g_island->refresh();
    if (!covered) g_island->raise();
}

void IslandOnGlobalClick(POINT p) {
    if (!g_island || !g_island->expanded) return;
    float mx = (float)(p.x - g_island->x), my = (float)(p.y - g_island->y);
    if (!g_island->inShape(mx, my)) g_island->collapse();
}

bool IslandMenuGap(float& left, float& right) {
    if (!g_started || !opt.on) return false;
    // The widest compact form (music, timer, volume ...) plus a little air.
    float half = (opt.style == 1 ? 185.0f : opt.style == 2 ? 110.0f : 83.0f) / 2 + 80 + 12 + (opt.style == 1 ? 0 : 40);   // island: room for the second circle
    float cx = (g.monitor.left + g.monitor.right) / 2.0f;
    left = cx - S(half);
    right = cx + S(half);
    return true;
}

bool IslandKeyHook(DWORD vk, bool down, bool up) {
    HWND h = g_hwnd;
    if (vk == VK_VOLUME_UP || vk == VK_VOLUME_DOWN || vk == VK_VOLUME_MUTE) {
        if (!g_swallowVol || !h) return false;
        static bool muteHeld = false;
        if (down) {
            if (vk == VK_VOLUME_MUTE) {
                if (muteHeld) return true;
                muteHeld = true;
            }
            int dir = vk == VK_VOLUME_UP ? 1 : vk == VK_VOLUME_DOWN ? -1 : 0;
            PostMessageW(h, WM_ISL_VOLKEY, (WPARAM)(dir + 1), 0);
        }
        if (up && vk == VK_VOLUME_MUTE) muteHeld = false;
        return true;
    }
    if (vk == VK_CAPITAL && g_capsTrack && h) {
        static bool held = false;
        if (down && !held) { held = true; PostMessageW(h, WM_ISL_CAPS, 0, 0); }
        if (up) held = false;
    }
    return false;
}

bool IslandHandleCopyData(WPARAM, LPARAM lp) {
    auto* cds = (COPYDATASTRUCT*)lp;
    if (!cds || cds->dwData != 0x51464F50 || !cds->lpData) return false;
    std::wstring s((const wchar_t*)cds->lpData, cds->cbData / sizeof(wchar_t));
    while (!s.empty() && s.back() == 0) s.pop_back();
    std::wstring op, state, name;
    int pct = 0;
    size_t np = s.find(L"name=");
    if (np != std::wstring::npos) { name = s.substr(np + 5); s = s.substr(0, np); }
    size_t p = 0;
    while (p < s.size()) {
        size_t e = s.find(L';', p);
        if (e == std::wstring::npos) e = s.size();
        std::wstring kv = s.substr(p, e - p);
        size_t eq = kv.find(L'=');
        if (eq != std::wstring::npos) {
            std::wstring k = kv.substr(0, eq), v = kv.substr(eq + 1);
            if (k == L"op") op = v;
            else if (k == L"state") state = v;
            else if (k == L"pct") pct = std::clamp(_wtoi(v.c_str()), 0, 100);
        }
        p = e + 1;
    }
    if (op.empty()) return true;
    auto it = std::find_if(st.copies.begin(), st.copies.end(), [&](const CopyOp& c) { return c.id == op; });
    if (state == L"run") {
        if (it == st.copies.end()) { st.copies.push_back({op, name, pct, NowSeconds()}); }
        else { it->pct = pct; it->last = NowSeconds(); if (!name.empty()) it->name = name; }
    } else {
        if (it != st.copies.end()) st.copies.erase(it);
        if (opt.on && opt.copy) {
            if (state == L"done") ShowHud(H_COPYDONE, 2.2);
            else if (state == L"fail") ShowHud(H_COPYFAIL, 3.0);
        }
    }
    if (g_island) g_island->refresh();
    return true;
}

void IslandBrightness(float level) {
    st.level = std::clamp(level, 0.0f, 1.0f);
    if (opt.on && opt.volume) ShowHud(H_BRIGHT, 1.8);
}

void IslandFocusMode(bool on) {
    st.focus = on;
    // Quiet while hidden or right after a full-screen app: Windows turns Focus on and off by itself then.
    bool quiet = g_island && (g_island->hidden || NowSeconds() - g_unhiddenAt < 4.0);
    if (opt.on && opt.keys && !quiet) ShowHud(H_FOCUS, 1.8);
}

void IslandScreenshot(const std::wstring& path) {
    if (!g_started || !opt.on || !opt.shot) return;
    st.text = path;
    if (g_island) g_island->shot.Reset();
    // Small preview for the island (loaded now, the file was just written).
    if (g_island && gfx.dc) {
        ID2D1Bitmap* b = LoadPicture(gfx.dc.Get(), path, Si(120));
        g_island->shot = b;
    }
    ShowHud(H_SHOT, 3.0);
    ThumbShow(path);
}

void IslandShotBegin() {
    if (g_island) g_island->shotHide(true);
    FloatersShotHide(true);
}
void IslandShotEnd() {
    if (g_island) g_island->shotHide(false);
    FloatersShotHide(false);
}

void IslandNotify(const std::wstring& app, const std::wstring& title, const std::wstring& text, const std::wstring& icon,
                  std::function<void()> onClick) {
    NotifyItem n;
    n.app = app; n.title = title; n.text = text; n.icon = icon; n.onClick = std::move(onClick);
    n.at = NowSeconds();
    OnNotification(n, true);
}

void IslandStartTimer(int seconds, const std::wstring& label, bool quiet) {
    st.timerOn = true;
    st.timerPaused = false;
    st.timerQuiet = quiet;
    st.timerTotal = std::max(1, seconds);
    st.timerEnd = NowSeconds() + seconds;
    st.timerLabel = label;
    if (g_island) g_island->refresh();
}
void IslandPauseTimer(bool pause) {
    if (!st.timerOn || pause == st.timerPaused) return;
    if (pause && st.timerEnd - NowSeconds() <= 0.05) return;   // already over: tick() ends it
    if (pause) { st.timerLeft = st.timerEnd - NowSeconds(); st.timerPaused = true; }
    else { st.timerEnd = NowSeconds() + st.timerLeft; st.timerPaused = false; }
    if (g_island) g_island->refresh();
}
void IslandStopTimer() { st.timerOn = false; if (g_island) g_island->refresh(); }
bool IslandTimerActive() { return st.timerOn; }
bool IslandRunning() { return g_started && g_island && opt.on; }
bool IslandTimerNow(bool& paused, double& end, double& left, int& total, bool& quiet) {
    if (!st.timerOn) return false;
    quiet = st.timerQuiet;
    paused = st.timerPaused;
    end = st.timerEnd;
    left = st.timerPaused ? st.timerLeft : st.timerEnd - NowSeconds();
    total = st.timerTotal;
    return true;
}

void IslandStartStopwatch(const std::wstring& label, double already) {
    st.swOn = true;
    st.swPaused = false;
    st.swAccum = std::max(0.0, already);
    st.swStart = NowSeconds();
    st.swLabel = label;
    if (g_island) g_island->refresh();
}
void IslandPauseStopwatch(bool pause) {
    if (!st.swOn || pause == st.swPaused) return;
    if (pause) { st.swAccum += NowSeconds() - st.swStart; st.swPaused = true; }
    else { st.swStart = NowSeconds(); st.swPaused = false; }
    if (g_island) g_island->refresh();
}
void IslandStopStopwatch() { st.swOn = false; if (g_island) g_island->refresh(); }
bool IslandStopwatchActive() { return st.swOn; }
bool IslandStopwatchPaused() { return st.swOn && st.swPaused; }
double IslandStopwatchSeconds() { return StopwatchNow(); }

// ---- --island-demo ---------------------------------------------------------------------------
// Tokens (comma separated): island|notch, nobar, hover, expanded, music, paused, volume, mute,
// brightness, charging, audio, shot, copy, copydone, copyfail, timer, stopwatch, privacy, caps,
// focus, notify, notifs, live. "live" uses the real system monitors (read only) instead of data.
static std::vector<std::wstring> g_demoTokens;
static bool Has(const wchar_t* t) { return std::find(g_demoTokens.begin(), g_demoTokens.end(), t) != g_demoTokens.end(); }

static void DemoCopy(const wchar_t* text) {
    std::wstring s = text;
    COPYDATASTRUCT cds{0x51464F50, (DWORD)(s.size() * sizeof(wchar_t)), (PVOID)s.data()};
    if (g.headless) IslandHandleCopyData(0, (LPARAM)&cds);   // the headless main window has no handler
    else SendMessageW(g.mainWnd, WM_COPYDATA, 0, (LPARAM)&cds);
}

static void DemoPlay() {
    double now = NowSeconds();
    if (Has(L"music") || Has(L"paused")) {
        st.demoMusic = true;
        st.demoInfo.has = true;
        st.demoInfo.playing = !Has(L"paused");
        st.demoInfo.title = L"Midnight City Lights";
        st.demoInfo.artist = L"The Quasars";
        st.demoInfo.app = L"Spotify.exe";
        st.demoPos = 83;
        st.demoDur = 214;
        st.demoAt = now;
    }
    if (Has(L"privacy")) OnPrivacy({L"Discord"}, Has(L"camera") ? std::vector<std::wstring>{L"Teams"} : std::vector<std::wstring>{});
    if (Has(L"timer")) IslandStartTimer(4 * 60 + 59, L"Pasta");
    if (Has(L"stopwatch")) { IslandStartStopwatch(); st.swAccum = 72.4; }
    if (Has(L"copy")) {
        DemoCopy(L"op=1;state=run;pct=45;name=Urlaubsfotos 2026.zip");
        if (Has(L"copy2")) DemoCopy(L"op=2;state=run;pct=80;name=Projekt; final;v2.psd");
    }
    if (Has(L"notifs")) {
        NotifyItem a{L"Messages", L"Anna", L"Are we still on for tonight?", L"", L"", now - 120};
        NotifyItem b{L"Mail", L"Weekly report", L"The numbers for December are in. Have a look before Monday.", L"", L"", now - 900};
        NotifyItem c{L"Calendar", L"Team call in 10 minutes", L"Room 4 / online", L"", L"", now - 3000};
        OnNotification(c, false); OnNotification(b, false); OnNotification(a, false);
    }
    if (Has(L"volume") || Has(L"mute")) OnVolume(0.62f, Has(L"mute"), true);
    if (Has(L"brightness")) IslandBrightness(0.8f);
    if (Has(L"charging")) ShowHud(H_CHARGE, 60);
    if (Has(L"audio")) OnAudioDevice(L"AirPods Pro", 1);
    if (Has(L"caps")) OnCaps(true);
    if (Has(L"focus")) IslandFocusMode(true);
    if (Has(L"copydone")) DemoCopy(L"op=9;state=done;pct=100;name=x");
    if (Has(L"copyfail")) DemoCopy(L"op=9;state=fail;pct=10;name=x");
    if (Has(L"shot")) {
        std::wstring p = g.exeDir + L"\\island-demo-shot.png";
        if (TakeSnapshot(p)) IslandScreenshot(p);
    }
    if (Has(L"notify")) IslandNotify(L"Messages", L"Anna", L"Are we still on for tonight? I can bring the snacks.");
    if (Has(L"timerdone")) { IslandStartTimer(1, L"Tea"); st.timerEnd = now - 1; g_island->tick(); }
    if (Has(L"hover")) { g_island->hovered = true; g_island->refresh(); }
    if (Has(L"expanded")) g_island->expand();
    if (Has(L"settings")) {
        OpenSettings(L"island");
        // Picture of the settings window alone (other windows may cover it on screen).
        SetTimer(g.mainWnd, 0x15E, 1200, [](HWND h, UINT, UINT_PTR id, DWORD) {
            KillTimer(h, id);
            HWND sw = SettingsWindow();
            auto* l = sw ? (Layer*)GetWindowLongPtrW(sw, GWLP_USERDATA) : nullptr;
            std::vector<uint8_t> px;
            if (l && RenderLayerPixels(l, px)) SavePng(g.exeDir + L"\\snaps\\island-settings.png", px.data(), l->w, l->h, l->w * 4);
        });
    }
    if (g_island) {
        // Jump straight to the final look for snapshots unless "anim" asks for the motion.
        if (!Has(L"anim")) {
            g_island->refresh();
            Island::Tgt t = g_island->targetFor(g_island->cur);
            g_island->sw.snap(g_island->sw.t); g_island->shh.snap(g_island->shh.t); g_island->sr.snap(g_island->sr.t);
            g_island->hov.snap(g_island->hov.t);
            g_island->bub.snap(g_island->bub.target);
            g_island->fade = 1;
            (void)t;
            FloatersSettle();
        }
    }
}

// "bg": the QuasarOS wallpaper behind everything, so every snapshot has the same background.
class Backdrop : public Layer {
public:
    std::wstring file;
    bool usesGlass() const override { return false; }
    void draw(ID2D1DeviceContext* dc) override {
        if (ID2D1Bitmap* b = LoadPicture(dc, file, std::max(w, h)))
            dc->DrawBitmap(b, D2D1::RectF(0, 0, (float)w, (float)h), 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        else dc->Clear(g.dark ? Hex(0x1C2433) : Hex(0xC9D6E8));
    }
};

bool IslandDemo(const std::wstring& scenario) {
    demo = true;
    std::wstring s = scenario + L",";
    size_t p = 0, e;
    while ((e = s.find(L',', p)) != std::wstring::npos) {
        std::wstring t = s.substr(p, e - p);
        if (!t.empty()) g_demoTokens.push_back(ToLower(t));
        p = e + 1;
    }
    if (Has(L"dark")) g.dark = true;
    if (Has(L"light")) g.dark = false;
    if (Has(L"en")) g.german = false;
    if (Has(L"bg")) {
        auto* b = new Backdrop();
        b->file = sys::QuasarWallpaperFile();
        if (b->create(L"QuasarOS Island Demo Backdrop", false)) {
            RECT m = g.monitor;
            b->setBounds(m.left, m.top, m.right - m.left, m.bottom - m.top);
            shell.add(b);
            b->show(true);
        }
    }
    if (!Has(L"nobar")) {
        menubar = new MenuBar();
        if (menubar->init()) shell.add(menubar);
    }
    IslandStart();
    opt = Options();   // defaults, not the settings file
    if (Has(L"notch")) opt.style = 1;
    if (Has(L"live")) {
        notifyForceDb = Has(L"db");
        demo = false;   // real monitors, read only (no volume keys: no hook in the demo)
        SysStart();
        NotifyStart();
        media::SetIslandPolling(true);
        SysCapsResync();
    }
    g_island->refresh();
    if (menubar) menubar->applySettings();
    SetTimer(g.mainWnd, 0x15D, 300, [](HWND h, UINT, UINT_PTR id, DWORD) {
        KillTimer(h, id);
        DemoPlay();
    });
    Log(L"island demo: %s", scenario.c_str());
    return true;
}

// ---- --headless script commands (src/headless.cpp) ------------------------------------------
//   island <tokens>            start the island (synthetic data) and play the demo tokens above,
//                              plus: on, off, reset, collapse, de, en; "anim" keeps the motion
//   island-move|island-down|island-up <x> <y>   pointer on the island (screen pixels)
//   island-leave               pointer leaves the island
//   island-outside             click somewhere else (collapses the card)
//   island-hidden <0|1>        a full-screen app is in front
//   island-copy <text>         WM_COPYDATA text as Dateien sends it, with '|' instead of ';'
//   island-tick                one timer tick (expiry, polls)
//   island-probe               reads volume, output device, battery, mic/camera, Focus (read only) into the log
bool IslandHeadlessCommand(const std::wstring& op, const std::wstring& rest) {
    if (op == L"island") {
        g_demoTokens.clear();
        std::wstring t;
        for (wchar_t c : rest + L",") {
            if (c == L',' || c == L' ') { if (!t.empty()) g_demoTokens.push_back(ToLower(t)); t.clear(); }
            else t += c;
        }
        if (!g_started) {
            demo = true;
            IslandStart();
            opt = Options();
        }
        if (Has(L"reset")) {
            st = State();
            st.recent.clear();
            g_island->expanded = false;
            g_island->hovered = false;
            FloatersClear();
        }
        if (Has(L"notch")) opt.style = 1;
        if (Has(L"island")) opt.style = 0;
        if (Has(L"classic")) opt.style = 2;
        if (Has(L"off")) opt.on = false;
        if (Has(L"on")) opt.on = true;
        if (Has(L"dark")) g.dark = true;
        if (Has(L"light")) g.dark = false;
        if (Has(L"en")) g.german = false;
        if (Has(L"de")) g.german = true;
        if (Has(L"collapse")) g_island->collapse();
        DemoPlay();
        g_island->refresh();
        if (menubar) menubar->applySettings();
        return true;
    }
    if (!g_island) return false;
    std::wstringstream ws(rest);
    float sx = 0, sy = 0;
    ws >> sx >> sy;
    float lx = sx - g_island->x, ly = sy - g_island->y;
    if (op == L"island-move") { g_island->onMouseMove(lx, ly); return true; }
    if (op == L"island-down") { g_island->onMouseDown(lx, ly, 0); return true; }
    if (op == L"island-up") { g_island->onMouseUp(lx, ly, 0); return true; }
    if (op == L"island-leave") { g_island->onMouseLeave(); return true; }
    if (op == L"island-outside") { IslandOnGlobalClick(POINT{g.monitor.left + 5, g.monitor.bottom - 5}); return true; }
    if (op == L"island-hidden") { IslandSetHidden(rest == L"1"); return true; }
    if (op == L"island-tick") { g_island->tick(); return true; }
    if (op == L"island-probe") { Log(L"island probe: %s", SysProbe().c_str()); return true; }
    if (op == L"island-copy") {   // '|' stands for ';' (the script itself is split at ';')
        std::wstring text = rest;
        std::replace(text.begin(), text.end(), L'|', L';');
        COPYDATASTRUCT cds{0x51464F50, (DWORD)(text.size() * sizeof(wchar_t)), (PVOID)text.data()};
        IslandHandleCopyData(0, (LPARAM)&cds);
        return true;
    }
    return false;
}

} // namespace q
