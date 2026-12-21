// QuasarOS - Shortcuts (3.1): small automations without code. A shortcut is a list of actions
// (open an app, a website or a file, dark or light appearance, volume, StandBy, lock the PC, a
// notification, wait) that runs by hand (the app, Spotlight), when QuasarOS starts, or every day at
// a time. The list lives in data\shortcuts.txt on this PC only: actions that start programs are not
// synced through the account.
#include "appwin.h"
#include "shortcuts.h"
#include "clock.h"
#include "notes.h"
#include "reminders.h"
#include "calendar.h"
#include "qapps.h"
#include "apps.h"
#include "shell.h"
#include "islandint.h"
#include "textfield.h"
#include "windowfx.h"
#include <mmdeviceapi.h>
#include <endpointvolume.h>
#include <sstream>
#include <memory>

namespace q {
namespace standby { void ShowNow(); }
}

namespace q::shortcuts {

enum Trigger { kManual, kStart, kDaily };
struct Action { std::wstring kind, arg; };
struct Shortcut {
    std::wstring id, name;
    int trigger = kManual;
    std::wstring time = L"08:00";
    int days = 0x7F;                   // bit 0 Monday ... bit 6 Sunday
    bool enabled = true;
    int color = 0;
    double modified = 0;
    std::vector<Action> actions;
};

static std::vector<Shortcut> g_list;
static bool g_loaded = false;
static const uint32_t kColors[] = {0x0A84FF, 0xFF9F0A, 0x30D158, 0xBF5AF2, 0xFF375F, 0x5E5CE6};
static const int kColorCount = 6;
static const wchar_t* kKindIds[] = {L"app", L"url", L"open", L"dark", L"volume", L"standby", L"lock", L"notify", L"wait", L"screenshot", L"desktop", L"timer", L"note", L"reminder", L"event", L"alarm"};
// i18n-table: {de, en} pairs below are translated with T()
static const wchar_t* kKindNames[][2] = {
    {L"App öffnen", L"Open App"},
    {L"Website öffnen", L"Open Website"},
    {L"Datei oder Ordner öffnen", L"Open File or Folder"},
    {L"Erscheinungsbild", L"Appearance"},
    {L"Lautstärke", L"Volume"},
    {L"StandBy starten", L"Start StandBy"},
    {L"PC sperren", L"Lock PC"},
    {L"Mitteilung zeigen", L"Show Notification"},
    {L"Warten", L"Wait"},
    {L"Bildschirmfoto", L"Take Screenshot"},
    {L"Schreibtisch zeigen", L"Show Desktop"},
    {L"Timer starten", L"Start Timer"},
    {L"Notiz anlegen", L"Create Note"},
    {L"Erinnerung anlegen", L"Add Reminder"},
    {L"Termin anlegen", L"Add Event"},
    {L"Wecker stellen", L"Set Alarm"},
};
static const int kKindCount = 16;
// actions without a setting
static bool NoArg(const std::wstring& k) { return k == L"standby" || k == L"lock" || k == L"screenshot" || k == L"desktop"; }
static int KindIndex(const std::wstring& k) {
    for (int i = 0; i < kKindCount; ++i) if (k == kKindIds[i]) return i;
    return -1;
}
static std::wstring KindName(const std::wstring& k) {
    int i = KindIndex(k);
    return i < 0 ? k : std::wstring(T(kKindNames[i][0], kKindNames[i][1]));
}

static std::wstring FilePath() { return store::Path(L"shortcuts.txt"); }
static std::wstring StatePath() { return store::Path(L"shortcuts-state.ini"); }

// K \t id \t name \t trigger \t time \t days \t enabled \t color \t modified \t actions
// actions: lines "kind \t arg" (arg escaped), the whole block escaped once more
static void Load() {
    if (g_loaded) return;
    g_loaded = true;
    g_list.clear();
    for (auto& line : store::ReadLines(FilePath())) {
        auto f = store::Split(line);
        if (f.size() < 10 || f[0] != L"K") continue;
        Shortcut s;
        s.id = f[1];
        s.name = store::Unesc(f[2]);
        s.trigger = std::clamp(_wtoi(f[3].c_str()), 0, 2);
        s.time = store::Unesc(f[4]).substr(0, 16);
        s.days = _wtoi(f[5].c_str()) & 0x7F;
        s.enabled = f[6] == L"1";
        s.color = std::clamp(_wtoi(f[7].c_str()), 0, kColorCount - 1);
        s.modified = _wtof(f[8].c_str());
        std::wstringstream ss(store::Unesc(f[9]));
        for (std::wstring l; std::getline(ss, l);) {
            if (l.empty()) continue;
            size_t t = l.find(L'\t');
            Action a;
            a.kind = t == std::wstring::npos ? l : l.substr(0, t);
            a.arg = t == std::wstring::npos ? L"" : store::Unesc(l.substr(t + 1));
            if (KindIndex(a.kind) >= 0) s.actions.push_back(a);
        }
        g_list.push_back(s);
    }
}

static void Save() {
    std::vector<std::wstring> lines;
    for (auto& s : g_list) {
        std::wstring acts;
        for (auto& a : s.actions) acts += a.kind + L"\t" + store::Esc(a.arg) + L"\n";
        std::wstring mod = std::isfinite(s.modified) && s.modified > 0 && s.modified < 1e15 ? std::to_wstring((long long)s.modified) : L"0";
        std::wstring num = std::to_wstring(s.trigger) + L"\t" + store::Esc(s.time.substr(0, 16)) + L"\t" + std::to_wstring(s.days) + L"\t" +
                           (s.enabled ? L"1" : L"0") + L"\t" + std::to_wstring(s.color) + L"\t" + mod;
        lines.push_back(L"K\t" + s.id + L"\t" + store::Esc(s.name) + L"\t" + num + L"\t" + store::Esc(acts));
    }
    store::WriteLines(FilePath(), lines);
}

static Shortcut* Find(const std::wstring& id) {
    for (auto& s : g_list) if (s.id == id) return &s;
    return nullptr;
}

static bool ParseTime(const std::wstring& t, int& h, int& m) {
    h = m = -1;
    if (swscanf_s(t.c_str(), L"%d:%d", &h, &m) != 2 && swscanf_s(t.c_str(), L"%d.%d", &h, &m) != 2) return false;
    return h >= 0 && h < 24 && m >= 0 && m < 60;
}

// ---- running ----
static void Notify(const std::wstring& title, const std::wstring& text) {
    isl::NotifyItem n;
    n.app = T(L"Kurzbefehle", L"Shortcuts");
    n.icon = L"quasaros:shortcuts";
    n.title = title;
    n.text = text;
    n.at = NowSeconds();
    isl::OnNotification(n, true);
}

static void SetVolume(int pct) {
    ComPtr<IMMDeviceEnumerator> en;
    ComPtr<IMMDevice> dev;
    ComPtr<IAudioEndpointVolume> vol;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en))) ||
        FAILED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev)) ||
        FAILED(dev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, (void**)vol.GetAddressOf()))) return;
    vol->SetMasterVolumeLevelScalar(std::clamp(pct, 0, 100) / 100.0f, nullptr);
    vol->SetMute(pct == 0, nullptr);
}

static const AppEntry* FindApp(const std::wstring& name) {
    std::wstring want = ToLower(name);
    while (!want.empty() && iswspace(want.back())) want.pop_back();
    while (!want.empty() && iswspace(want[0])) want.erase(0, 1);
    if (want.empty()) return nullptr;
    const AppEntry* prefix = nullptr;
    const AppEntry* part = nullptr;
    for (auto& e : apps::All()) {
        std::wstring n = ToLower(e.name);
        if (n == want) return &e;
        if (!prefix && n.rfind(want, 0) == 0) prefix = &e;
        if (!part && n.find(want) != std::wstring::npos) part = &e;
    }
    return prefix ? prefix : part;
}

static std::wstring UrlOf(const std::wstring& s) {
    std::wstring u = s;
    while (!u.empty() && iswspace(u.back())) u.pop_back();
    while (!u.empty() && iswspace(u[0])) u.erase(0, 1);
    if (u.empty()) return u;
    std::wstring l = ToLower(u);
    if (l.rfind(L"https://", 0) == 0 || l.rfind(L"http://", 0) == 0) return u;
    if (l.find(L"://") != std::wstring::npos || l.find(L':') != std::wstring::npos) return L"";   // only web addresses
    return L"https://" + u;
}

struct RunState { std::wstring id, name; std::vector<Action> acts; size_t i = 0; double resumeAt = 0; };
static std::vector<RunState> g_runs;

static void Exec(RunState& r, const Action& a) {
    const std::wstring& k = a.kind;
    if (k == L"wait") {
        int s = std::clamp(_wtoi(a.arg.c_str()), 1, 3600);
        r.resumeAt = NowSeconds() + s;
        return;
    }
    // headless runs touch nothing outside QuasarOS's own data: only events and alarms run there (for tests)
    if (g.headless && k != L"event" && k != L"alarm") { Log(L"shortcuts: %s would run %s \"%s\"", r.name.c_str(), k.c_str(), a.arg.c_str()); return; }
    if (k == L"app") {
        std::wstring own = qapps::IdForName(a.arg);   // QuasarOS's own apps, in any language
        if (!own.empty()) qapps::Open(own);
        else if (const AppEntry* e = FindApp(a.arg)) apps::Launch(*e);
        else Notify(r.name, TF(L"Keine App namens „%s“ gefunden.", L"No app named “%s” was found.", a.arg));
    } else if (k == L"url") {
        std::wstring u = UrlOf(a.arg);
        if (!u.empty()) apps::Open(u);
    } else if (k == L"open") {
        if (!a.arg.empty() && GetFileAttributesW(a.arg.c_str()) != INVALID_FILE_ATTRIBUTES) apps::Open(a.arg);
        else Notify(r.name, TF(L"„%s“ gibt es nicht.", L"“%s” does not exist.", a.arg));
    } else if (k == L"dark") {
        bool d = a.arg == L"toggle" ? !g.dark : a.arg != L"0";
        if (d != g.dark) {   // the same as the Switches widget does
            SetSystemDarkMode(d);
            g.dark = d;
            ClearIconCache();
            for (Layer* l : shell.layers) l->invalidate();
        }
    } else if (k == L"volume") {
        std::wstring v = a.arg;
        while (!v.empty() && iswspace(v.back())) v.pop_back();
        while (!v.empty() && iswspace(v.front())) v.erase(v.begin());
        if (!v.empty() && v.back() == L'%') v.pop_back();
        bool num = !v.empty() && v.size() <= 3 && std::all_of(v.begin(), v.end(), [](wchar_t c) { return iswdigit(c) != 0; });
        if (num) SetVolume(std::clamp(_wtoi(v.c_str()), 0, 100));
        else Notify(r.name, TF(L"„%s“ ist keine Lautstärke (0 bis 100).", L"“%s” is not a volume (0 to 100).", a.arg));
    } else if (k == L"standby") {
        standby::ShowNow();
    } else if (k == L"lock") {
        LockWorkStation();
    } else if (k == L"screenshot") {
        TakeScreenshot(false);
    } else if (k == L"desktop") {
        fx::ToggleShowDesktop();
    } else if (k == L"notify") {
        Notify(r.name, a.arg);
    } else if (k == L"note") {
        if (!a.arg.empty()) notes::Add(a.arg);
    } else if (k == L"reminder") {
        if (!a.arg.empty()) {
            std::wstring t;
            double due = 0, end = 0;
            bool dayOnly = false;
            if (calendar::ParseQuick(a.arg, t, due, end, dayOnly)) reminders::Add(t, due, !dayOnly);   // "tomorrow 9am ..."
            else reminders::Add(a.arg);
        }
    } else if (k == L"event") {
        std::wstring t;
        double s = 0, e = 0;
        bool allDay = false;
        if (calendar::ParseQuick(a.arg, t, s, e, allDay)) calendar::AddEvent(t, s, e, allDay);   // "Friday 2pm Team"
        else Notify(r.name, TF(L"„%s“ nennt keinen Tag und keine Uhrzeit.", L"“%s” names no day or time.", a.arg));
    } else if (k == L"alarm") {
        // "07:30 Aufstehen": the time, then an optional name
        std::wstring arg = a.arg;
        while (!arg.empty() && iswspace(arg.front())) arg.erase(arg.begin());
        size_t sp = arg.find(L' ');
        std::wstring when = arg.substr(0, sp), label = sp == std::wstring::npos ? L"" : arg.substr(sp + 1);
        // "7 Uhr Aufstehen", "7:30 h": the word after the time belongs to it
        for (const wchar_t* w : {L"uhr", L"h"}) {
            size_t n = wcslen(w);
            std::wstring head = label.substr(0, n);
            for (auto& c : head) c = (wchar_t)towlower(c);
            if (head == w && (label.size() == n || label[n] == L' ')) { label.erase(0, std::min(label.size(), n + 1)); break; }
        }
        int h = 0, m = 0;
        if (!clock::AddAlarm(when, label, h, m))
            Notify(r.name, TF(L"„%s“ ist keine Uhrzeit (z. B. 07:30).", L"“%s” is not a time (e.g. 07:30).", a.arg));
    } else if (k == L"timer") {
        double secs = 0;
        if (clock::ParseDuration(a.arg, secs)) clock::StartTimer(secs);
        else Notify(r.name, TF(L"„%s“ ist keine Dauer (z. B. 10 min).", L"“%s” is not a duration (e.g. 10 min).", a.arg));
    }
}

static void Step() {
    static bool inStep = false;   // an action can open a modal box, whose loop runs the timer again
    if (inStep) return;
    inStep = true;
    double now = NowSeconds();
    for (size_t k = 0; k < g_runs.size(); ++k)
        while (g_runs[k].i < g_runs[k].acts.size() && now >= g_runs[k].resumeAt) {
            Action a = g_runs[k].acts[g_runs[k].i++];
            Exec(g_runs[k], a);
        }
    inStep = false;
    g_runs.erase(std::remove_if(g_runs.begin(), g_runs.end(), [&](const RunState& r) { return r.i >= r.acts.size() && now >= r.resumeAt; }), g_runs.end());
}

static bool Running(const std::wstring& id) {
    for (auto& r : g_runs) if (r.id == id) return true;
    return false;
}

void Run(const std::wstring& id) {
    Load();
    Shortcut* s = Find(id);
    if (!s || s->actions.empty() || Running(id) || g_runs.size() >= 4) return;
    RunState r;
    r.id = s->id;
    r.name = s->name.empty() ? T(L"Kurzbefehl", L"Shortcut") : s->name;
    r.acts = s->actions;
    g_runs.push_back(r);
    Log(L"shortcuts: run %s (%d actions)", r.name.c_str(), (int)r.acts.size());
    Step();
}

void Tick() {
    static int n = 0;
    ++n;
    Load();
    Step();
    static bool started = false;
    // QuasarOS has started (and the app list is there, so "Open App" finds the apps)
    if (!started && n >= 10 && (!apps::Loading() || n >= 120)) {
        started = true;
        std::vector<std::wstring> ids;   // Run can open a box whose message loop lets the list change
        for (auto& s : g_list) if (s.enabled && s.trigger == kStart) ids.push_back(s.id);
        for (auto& id : ids) Run(id);
    }
    if (n % 5 != 0) return;
    SYSTEMTIME st;
    GetLocalTime(&st);
    int dayBit = 1 << ((st.wDayOfWeek + 6) % 7);   // Monday = bit 0
    std::wstring today = store::DayKey(store::Now());
    KeyFile state;
    bool loaded = false;
    std::vector<std::wstring> due;   // run after the loop: an action's box could let the list change
    for (auto& s : g_list) {
        int h, m;
        if (!s.enabled || s.trigger != kDaily || !(s.days & dayBit) || !ParseTime(s.time, h, m)) continue;
        int nowMin = st.wHour * 60 + st.wMinute, at = h * 60 + m;
        if (nowMin < at || nowMin > at + 2) continue;    // a short window: a PC that wakes later skips the day
        if (!loaded) { state.load(StatePath()); loaded = true; }
        if (state.get(L"day." + s.id, L"") == today) continue;
        state.set(L"day." + s.id, today);
        state.save(StatePath());
        due.push_back(s.id);
    }
    for (auto& id : due) Run(id);
}

std::vector<Tile> Tiles(int max) {
    Load();
    std::vector<Tile> out;
    for (auto& s : g_list) {
        if (s.actions.empty()) continue;
        out.push_back({s.id, s.name.empty() ? std::wstring(T(L"Kurzbefehl", L"Shortcut")) : s.name, kColors[s.color]});
        if ((int)out.size() >= max) break;
    }
    return out;
}

std::vector<Hit> Search(const std::wstring& query, int max) {
    Load();
    std::vector<Hit> out;
    std::wstring q = ToLower(query);
    if (q.size() < 2) return out;
    for (auto& s : g_list) {
        if (s.actions.empty() || ToLower(s.name).find(q) == std::wstring::npos) continue;
        out.push_back({s.id, s.name});
        if ((int)out.size() >= max) break;
    }
    return out;
}

// ---- the window ----
static void DrawSwitchAt(ID2D1DeviceContext* dc, const D2D1_RECT_F& sw, bool on) {
    AppPal p = Pal();
    dc->FillRoundedRectangle(D2D1::RoundedRect(sw, (sw.bottom - sw.top) / 2, (sw.bottom - sw.top) / 2), Brush(dc, on ? Hex(0x34C759) : p.field));
    float r = (sw.bottom - sw.top) / 2 - S(2);
    float kx = on ? sw.right - r - S(2) : sw.left + r + S(2);
    dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(kx, (sw.top + sw.bottom) / 2), r, r), Brush(dc, Rgba(1, 1, 1, 1)));
}

static void DrawGlyph(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, D2D1_COLOR_F bg) {
    // a rounded square with a small lightning bolt, the app's mark
    FillSquircle(dc, r, (r.right - r.left) * 0.28f, bg);
    float s = r.right - r.left, x = r.left, y = r.top;
    ComPtr<ID2D1PathGeometry> g;
    ComPtr<ID2D1GeometrySink> k;
    if (FAILED(gfx.d2d->CreatePathGeometry(&g)) || FAILED(g->Open(&k))) return;
    k->BeginFigure(D2D1::Point2F(x + s * 0.56f, y + s * 0.16f), D2D1_FIGURE_BEGIN_FILLED);
    k->AddLine(D2D1::Point2F(x + s * 0.28f, y + s * 0.56f));
    k->AddLine(D2D1::Point2F(x + s * 0.48f, y + s * 0.56f));
    k->AddLine(D2D1::Point2F(x + s * 0.42f, y + s * 0.84f));
    k->AddLine(D2D1::Point2F(x + s * 0.72f, y + s * 0.42f));
    k->AddLine(D2D1::Point2F(x + s * 0.52f, y + s * 0.42f));
    k->EndFigure(D2D1_FIGURE_END_CLOSED);
    k->Close();
    dc->FillGeometry(g.Get(), Brush(dc, Rgba(1, 1, 1, 1)));
}

class ShortcutsApp : public AppWindow {
public:
    std::wstring sel;
    TextEdit fName, fTime;
    std::vector<std::unique_ptr<TextEdit>> fArgs;
    double dirtyAt = 0;
    float actScroll = 0;
    float sideScroll = 0;
    // layout of the last frame
    std::vector<std::pair<std::wstring, D2D1_RECT_F>> rowsRc;
    D2D1_RECT_F newRc{}, runRc{}, delRc{}, trigSeg{}, enableRc{}, addRc{}, emptyNew{}, tplA{}, tplB{}, actArea{};
    D2D1_RECT_F dayRc[7]{}, colorRc[kColorCount]{};
    std::vector<D2D1_RECT_F> removeRc, darkSeg;
    std::wstring status;

    ShortcutsApp() {
        key = L"quasaros.shortcuts";
        contentW = 880;
        contentH = 580;
        sidebarW = 232;
        fName.multiline = fTime.multiline = false;
    }
    std::wstring windowTitle() const override { return T(L"Kurzbefehle", L"Shortcuts"); }

    Shortcut* cur() { return Find(sel); }

    void opened() override {
        Load();
        if (!Find(sel)) select(g_list.empty() ? L"" : g_list.front().id);
    }
    void closed() override { commit(); focus(nullptr); }

    void select(const std::wstring& id) {
        commit();
        sel = id;
        status.clear();
        actScroll = 0;
        Shortcut* s = cur();
        fName.set(s ? s->name : L"");
        fTime.set(s ? s->time : L"");
        rebuildArgs();
        focus(nullptr);
        invalidate();
    }
    void rebuildArgs() {
        // the focused field may be one of the action fields: let go before they are freed
        for (auto& e : fArgs) if (focused == e.get()) focus(nullptr);
        fArgs.clear();
        if (Shortcut* s = cur())
            for (auto& a : s->actions) {
                auto e = std::make_unique<TextEdit>();
                e->multiline = false;
                e->set(a.arg);
                fArgs.push_back(std::move(e));
            }
    }

    // the fields into the shortcut
    void commit() {
        Shortcut* s = cur();
        if (!s) return;
        bool ch = false;
        if (s->name != fName.text) { s->name = fName.text; ch = true; }
        std::wstring tm = fTime.text.substr(0, 16);   // "08:00"; never a long pasted text
        if (s->time != tm) { s->time = tm; ch = true; }
        for (size_t i = 0; i < s->actions.size() && i < fArgs.size(); ++i) {
            auto& a = s->actions[i];
            if (a.kind == L"dark") continue;
            if (a.arg != fArgs[i]->text) { a.arg = fArgs[i]->text; ch = true; }
        }
        if (ch) { s->modified = store::Now(); Save(); }
        dirtyAt = 0;
    }
    void changed() { if (Shortcut* s = cur()) { s->modified = store::Now(); Save(); } invalidate(); }

    void tick() override {
        bool typed = fName.changed || fTime.changed;
        fName.changed = fTime.changed = false;
        for (auto& e : fArgs) { typed |= e->changed; e->changed = false; }
        if (typed) dirtyAt = NowSeconds();
        if (dirtyAt > 0 && NowSeconds() - dirtyAt > 0.6) { commit(); invalidate(); }
        if (!g_runs.empty()) invalidate();
    }

    std::wstring newShortcut(const std::wstring& name, int trigger, const std::wstring& time, std::vector<Action> acts) {
        commit();
        Shortcut s;
        s.id = store::NewId();
        s.name = name;
        s.trigger = trigger;
        s.time = time;
        s.color = (int)(g_list.size() % kColorCount);
        s.modified = store::Now();
        s.actions = std::move(acts);
        g_list.push_back(s);
        Save();
        select(s.id);
        return s.id;
    }

    std::wstring triggerText(const Shortcut& s) const {
        if (s.trigger == kStart) return s.enabled ? T(L"Beim Start", L"At start") : T(L"Beim Start (aus)", L"At start (off)");
        if (s.trigger == kDaily) return s.enabled ? TF(L"Täglich um %s", L"Daily at %s", s.time) : T(L"Täglich (aus)", L"Daily (off)");
        return T(L"Von Hand", L"By hand");
    }

    bool toolbarControl(float x, float y) const override { return PtIn(runRc, x, y) || PtIn(delRc, x, y); }

    void drawToolbar(ID2D1DeviceContext* dc, const D2D1_RECT_F& r) override {
        AppPal p = Pal();
        float cy = (r.top + r.bottom) / 2;
        runRc = delRc = {};
        Shortcut* s = cur();
        if (s) {
            std::wstring tRun = Running(s->id) ? T(L"Läuft …", L"Running…") : T(L"Ausführen", L"Run");
            std::wstring tDel = T(L"Löschen", L"Delete");
            float wr = MeasureText(tRun, Font(S(12.5f), Weight::Medium, true)).width + S(30);
            float wd = MeasureText(tDel, Font(S(12.5f), Weight::Medium, true)).width + S(26);
            runRc = D2D1::RectF(r.right - S(14) - wr, cy - S(13), r.right - S(14), cy + S(13));
            delRc = D2D1::RectF(runRc.left - S(8) - wd, cy - S(13), runRc.left - S(8), cy + S(13));
            DrawPushButton(dc, runRc, tRun, true, hot(runRc), !s->actions.empty() && !Running(s->id));
            DrawPushButton(dc, delRc, tDel, false, hot(delRc));
        }
        std::wstring title = s ? (s->name.empty() ? T(L"Neuer Kurzbefehl", L"New Shortcut") : s->name) : windowTitle();
        DrawText(dc, title, Font(S(14), Weight::Bold), D2D1::RectF(r.left + S(18), r.top, (delRc.left > 0 ? delRc.left : r.right) - S(12), r.bottom), p.text, true);
    }

    void drawSidebar(ID2D1DeviceContext* dc, const D2D1_RECT_F& r) override {
        AppPal p = Pal();
        rowsRc.clear();
        float y = r.top + S(56), x = r.left + S(10), w = r.right - r.left - S(20);
        DrawText(dc, T(L"Meine Kurzbefehle", L"My Shortcuts"), Font(S(11.5f), Weight::Semibold), D2D1::RectF(x + S(8), y - S(22), r.right, y), p.sub, true);
        float listTop = y, listBottom = r.bottom - S(44);
        sideScroll = std::clamp(sideScroll, 0.0f, std::max(0.0f, g_list.size() * S(46) - (listBottom - listTop)));
        y -= sideScroll;
        dc->PushAxisAlignedClip(D2D1::RectF(r.left, listTop, r.right, listBottom), D2D1_ANTIALIAS_MODE_ALIASED);
        for (auto& s : g_list) {
            D2D1_RECT_F rr = D2D1::RectF(x, y, x + w, y + S(44));
            if (rr.top > listBottom) break;
            if (rr.bottom < listTop) { y += S(46); continue; }
            if (s.id == sel) dc->FillRoundedRectangle(D2D1::RoundedRect(rr, S(8), S(8)), Brush(dc, p.sel));
            else if (hot(rr)) dc->FillRoundedRectangle(D2D1::RoundedRect(rr, S(8), S(8)), Brush(dc, p.hover));
            DrawGlyph(dc, D2D1::RectF(rr.left + S(8), rr.top + S(8), rr.left + S(36), rr.top + S(36)), Hex(kColors[s.color]));
            std::wstring name = s.name.empty() ? T(L"Neuer Kurzbefehl", L"New Shortcut") : s.name;
            DrawText(dc, name, Font(S(13), Weight::Semibold), D2D1::RectF(rr.left + S(44), rr.top + S(5), rr.right - S(6), rr.top + S(24)), p.text, true);
            DrawText(dc, triggerText(s), Font(S(11.5f)), D2D1::RectF(rr.left + S(44), rr.top + S(23), rr.right - S(6), rr.top + S(40)), p.sub, true);
            rowsRc.push_back({s.id, D2D1::RectF(rr.left, std::max(rr.top, listTop), rr.right, std::min(rr.bottom, listBottom))});
            y += S(46);
        }
        dc->PopAxisAlignedClip();
        newRc = D2D1::RectF(x, r.bottom - S(38), x + w, r.bottom - S(12));
        DrawText(dc, std::wstring(L"+  ") + T(L"Neuer Kurzbefehl", L"New Shortcut"), Font(S(12.5f)), D2D1::RectF(newRc.left + S(8), newRc.top, newRc.right, newRc.bottom), hot(newRc) ? p.text : p.sub, true);
    }

    void drawEmpty(ID2D1DeviceContext* dc, const D2D1_RECT_F& b) {
        AppPal p = Pal();
        float cx = (b.left + b.right) / 2, y = b.top + S(90);
        DrawGlyph(dc, D2D1::RectF(cx - S(32), y, cx + S(32), y + S(64)), Hex(kColors[0]));
        y += S(80);
        DrawText(dc, T(L"Kurzbefehle", L"Shortcuts"), Font(S(20), Weight::Bold, true), D2D1::RectF(b.left, y, b.right, y + S(28)), p.text, true);
        y += S(34);
        DrawText(dc, T(L"Mehrere Schritte auf einmal: von Hand, beim Start oder jeden Tag zur gleichen Zeit.", L"Several steps at once: by hand, at start or every day at the same time."),
                 Font(S(13), Weight::Regular, true), D2D1::RectF(b.left + S(30), y, b.right - S(30), y + S(40)), p.sub, true);
        y += S(54);
        float bw = S(200);
        emptyNew = D2D1::RectF(cx - bw / 2, y, cx + bw / 2, y + S(32));
        DrawPushButton(dc, emptyNew, T(L"Neuer Kurzbefehl", L"New Shortcut"), true, hot(emptyNew));
        y += S(52);
        DrawText(dc, T(L"Oder mit einer Vorlage beginnen:", L"Or start from a template:"), Font(S(12), Weight::Regular, true), D2D1::RectF(b.left, y, b.right, y + S(20)), p.sub, true);
        y += S(28);
        tplA = D2D1::RectF(cx - S(170), y, cx - S(6), y + S(30));
        tplB = D2D1::RectF(cx + S(6), y, cx + S(170), y + S(30));
        DrawPushButton(dc, tplA, T(L"Arbeitsbeginn", L"Start of Work"), false, hot(tplA));
        DrawPushButton(dc, tplB, T(L"Gute Nacht", L"Good Night"), false, hot(tplB));
    }

    void drawBody(ID2D1DeviceContext* dc, const D2D1_RECT_F& b) override {
        AppPal p = Pal();
        emptyNew = tplA = tplB = trigSeg = enableRc = addRc = {};
        for (auto& r : dayRc) r = {};
        for (auto& r : colorRc) r = {};
        removeRc.clear();
        darkSeg.clear();
        Shortcut* s = cur();
        if (!s) { drawEmpty(dc, b); return; }
        float x = b.left + S(28), w = b.right - x - S(28), y = b.top + S(22);
        DrawField(dc, RectF(x, y, w - S(190), S(32)), fName, T(L"Name des Kurzbefehls", L"Shortcut name"), 15);
        // colour
        float cxp = x + w - S(180);
        for (int i = 0; i < kColorCount; ++i) {
            D2D1_POINT_2F c = D2D1::Point2F(cxp + S(14) + i * S(28), y + S(16));
            colorRc[i] = D2D1::RectF(c.x - S(12), c.y - S(12), c.x + S(12), c.y + S(12));
            dc->FillEllipse(D2D1::Ellipse(c, S(9), S(9)), Brush(dc, Hex(kColors[i])));
            if (i == s->color) dc->DrawEllipse(D2D1::Ellipse(c, S(12), S(12)), Brush(dc, Hex(kColors[i])), S(2));
        }
        y += S(50);
        // when
        DrawText(dc, T(L"Wann", L"When"), Font(S(12), Weight::Semibold), D2D1::RectF(x, y, x + w, y + S(18)), p.sub, true);
        y += S(24);
        trigSeg = RectF(x, y, S(360), S(28));
        DrawSegments(dc, trigSeg, {T(L"Von Hand", L"By Hand"), T(L"Beim Start", L"At Start"), T(L"Täglich", L"Daily")}, s->trigger);
        if (s->trigger != kManual) {
            enableRc = RectF(x + w - S(44), y + S(3), S(44), S(24));
            DrawSwitchAt(dc, enableRc, s->enabled);
            DrawText(dc, T(L"Aktiv", L"On"), Font(S(12.5f)), D2D1::RectF(enableRc.left - S(80), y, enableRc.left - S(8), y + S(28)), p.sub, true);
        }
        y += S(40);
        if (s->trigger == kDaily) {
            DrawField(dc, RectF(x, y, S(80), S(30)), fTime, L"08:00", 14);
            int h, m;
            if (!ParseTime(fTime.text, h, m))
                DrawText(dc, T(L"Uhrzeit wie 07:30", L"Time like 07:30"), Font(S(11.5f)), D2D1::RectF(x, y + S(32), x + S(200), y + S(48)), Hex(0xFF3B30), true);
            // i18n-table: {de, en} pairs below are translated with T()
            const wchar_t* days[7][2] = {{L"Mo", L"Mo"}, {L"Di", L"Tu"}, {L"Mi", L"We"}, {L"Do", L"Th"}, {L"Fr", L"Fr"}, {L"Sa", L"Sa"}, {L"So", L"Su"}};
            for (int i = 0; i < 7; ++i) {
                D2D1_POINT_2F c = D2D1::Point2F(x + S(110) + i * S(36), y + S(15));
                dayRc[i] = D2D1::RectF(c.x - S(15), c.y - S(15), c.x + S(15), c.y + S(15));
                bool on = (s->days >> i) & 1;
                dc->FillEllipse(D2D1::Ellipse(c, S(14), S(14)), Brush(dc, on ? Accent() : p.field));
                DrawText(dc, T(days[i][0], days[i][1]), Font(S(11.5f), Weight::Semibold, true), dayRc[i], on ? Rgba(1, 1, 1, 1) : p.text, true);
            }
            y += S(52);
        }
        // actions
        DrawText(dc, T(L"Aktionen", L"Actions"), Font(S(12), Weight::Semibold), D2D1::RectF(x, y, x + w, y + S(18)), p.sub, true);
        y += S(24);
        float rowH = S(46), bottom = b.bottom - S(60);
        actArea = D2D1::RectF(x, y, x + w, bottom);
        float total = s->actions.size() * (rowH + S(6));
        actScroll = std::clamp(actScroll, 0.0f, std::max(0.0f, total - (bottom - y)));
        dc->PushAxisAlignedClip(actArea, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        float ry = y - actScroll;
        for (size_t i = 0; i < s->actions.size(); ++i) {
            auto& a = s->actions[i];
            D2D1_RECT_F rr = D2D1::RectF(x, ry, x + w, ry + rowH);
            dc->FillRoundedRectangle(D2D1::RoundedRect(rr, S(10), S(10)), Brush(dc, p.card));
            DrawText(dc, std::to_wstring(i + 1), Font(S(12), Weight::Semibold, true), D2D1::RectF(rr.left + S(6), rr.top, rr.left + S(30), rr.bottom), p.sub, true);
            DrawText(dc, KindName(a.kind), Font(S(13), Weight::Semibold), D2D1::RectF(rr.left + S(34), rr.top, rr.left + S(220), rr.bottom), p.text, true);
            float ax = rr.left + S(226), aw = rr.right - S(44) - ax;
            D2D1_RECT_F field = RectF(ax, rr.top + S(8), aw, S(30));
            if (a.kind == L"dark") {
                int selIx = a.arg == L"0" ? 1 : a.arg == L"toggle" ? 2 : 0;
                DrawSegments(dc, field, {T(L"Dunkel", L"Dark"), T(L"Hell", L"Light"), T(L"Wechseln", L"Toggle")}, selIx);
                darkSeg.push_back(field);
            } else {
                darkSeg.push_back({});
                if (NoArg(a.kind)) {
                    DrawText(dc, T(L"Ohne Einstellung", L"No setting needed"), Font(S(12)), field, p.sub, true);
                } else if (i < fArgs.size()) {
                    std::wstring ph = a.kind == L"app" ? T(L"Name der App, z. B. Spotify", L"App name, e.g. Spotify")
                                    : a.kind == L"url" ? L"https://…"
                                    : a.kind == L"open" ? T(L"Pfad, z. B. C:\\Users\\…\\Dokumente", L"Path, e.g. C:\\Users\\…\\Documents")
                                    : a.kind == L"volume" ? T(L"0 bis 100", L"0 to 100")
                                    : a.kind == L"wait" ? T(L"Sekunden", L"Seconds")
                                    : a.kind == L"timer" ? T(L"Dauer, z. B. 10 min", L"Duration, e.g. 10 min")
                                    : a.kind == L"note" ? T(L"Text der Notiz", L"Note text")
                                    : a.kind == L"reminder" ? T(L"z. B. morgen 9 Uhr Zahnarzt anrufen", L"e.g. tomorrow 9am call the dentist")
                                    : a.kind == L"event" ? T(L"z. B. Freitag 14 Uhr Team-Meeting", L"e.g. Friday 2pm Team Meeting")
                                    : a.kind == L"alarm" ? T(L"Uhrzeit und Name, z. B. 07:30 Aufstehen", L"Time and name, e.g. 07:30 Wake up")
                                    : T(L"Text der Mitteilung", L"Notification text");
                    DrawField(dc, field, *fArgs[i], ph, 13);
                    if (a.kind == L"app" && !fArgs[i]->text.empty() && !fArgs[i]->focus) {
                        std::wstring own = qapps::IdForName(fArgs[i]->text);
                        const AppEntry* e = own.empty() ? FindApp(fArgs[i]->text) : nullptr;
                        bool found = !own.empty() || e;
                        std::wstring hint = !own.empty() ? L"→ " + qapps::NameOf(own) : e ? L"→ " + e->name : std::wstring(T(L"nicht gefunden", L"not found"));
                        float hw = MeasureText(hint, Font(S(11))).width;
                        DrawText(dc, hint, Font(S(11)), D2D1::RectF(field.right - hw - S(10), field.top, field.right - S(8), field.bottom), found ? p.sub : Hex(0xFF3B30), true);
                    }
                }
            }
            D2D1_RECT_F rm = D2D1::RectF(rr.right - S(36), rr.top + S(11), rr.right - S(12), rr.top + S(35));
            removeRc.push_back(rm);
            auto* xb = Brush(dc, hot(rm) ? p.text : p.sub);
            float c1 = (rm.left + rm.right) / 2, c2 = (rm.top + rm.bottom) / 2, k = S(5);
            dc->DrawLine(D2D1::Point2F(c1 - k, c2 - k), D2D1::Point2F(c1 + k, c2 + k), xb, S(1.6f));
            dc->DrawLine(D2D1::Point2F(c1 - k, c2 + k), D2D1::Point2F(c1 + k, c2 - k), xb, S(1.6f));
            ry += rowH + S(6);
        }
        dc->PopAxisAlignedClip();
        if (s->actions.empty())
            DrawText(dc, T(L"Noch keine Aktion. Füge unten eine hinzu.", L"No action yet. Add one below."), Font(S(12.5f)), D2D1::RectF(x, y, x + w, y + S(30)), p.sub, true);
        float by = b.bottom - S(48);
        std::wstring tAdd = std::wstring(L"+  ") + T(L"Aktion hinzufügen", L"Add Action");
        addRc = RectF(x, by, MeasureText(tAdd, Font(S(13))).width + S(32), S(30));
        DrawPushButton(dc, addRc, tAdd, false, hot(addRc));
        if (!status.empty()) DrawText(dc, status, Font(S(12)), D2D1::RectF(addRc.right + S(16), by, x + w, by + S(30)), p.sub, true);
    }

    void wheel(float delta) override {
        if (mx >= 0 && mx < sidebar().right) sideScroll -= delta * S(40);
        else actScroll -= delta * S(40);
        invalidate();
    }

    void addAction(const std::wstring& kind) {
        Shortcut* s = cur();
        if (!s) return;
        commit();
        Action a;
        a.kind = kind;
        if (kind == L"dark") a.arg = L"1";
        if (kind == L"volume") a.arg = L"30";
        if (kind == L"wait") a.arg = L"5";
        if (kind == L"timer") a.arg = L"10 min";
        s->actions.push_back(a);
        changed();
        rebuildArgs();
        if (!fArgs.empty() && kind != L"dark" && !NoArg(kind)) focus(fArgs.back().get());
        actScroll = 1e6f;
    }

    void down(float px, float py, int button) override {
        if (button != 0) return;
        for (auto& [id, rr] : rowsRc)
            if (PtIn(rr, px, py)) { select(id); return; }
        if (PtIn(newRc, px, py) || PtIn(emptyNew, px, py)) { newShortcut(L"", kManual, L"08:00", {}); focus(&fName); return; }
        if (PtIn(tplA, px, py)) {
            newShortcut(T(L"Arbeitsbeginn", L"Start of Work"), kManual, L"08:00",
                        {{L"app", T(L"Kalender", L"Calendar")}, {L"app", T(L"Notizen", L"Notes")}, {L"notify", T(L"Guten Start in den Tag!", L"Have a good start to the day!")}});
            return;
        }
        if (PtIn(tplB, px, py)) {
            newShortcut(T(L"Gute Nacht", L"Good Night"), kDaily, L"22:00", {{L"dark", L"1"}, {L"volume", L"20"}, {L"standby", L""}});
            return;
        }
        Shortcut* s = cur();
        if (!s) return;
        if (PtIn(runRc, px, py)) { commit(); if (!s->actions.empty()) { Run(s->id); status = T(L"Ausgeführt.", L"Done."); } return; }
        if (PtIn(delRc, px, py)) {
            std::vector<MenuItem> m;
            m.push_back(MenuItem::Header(T(L"Der Kurzbefehl wird gelöscht.", L"The shortcut will be deleted.")));
            MenuItem del;
            del.text = T(L"Löschen", L"Delete");
            std::wstring id = s->id;
            del.action = [this, id] {
                g_list.erase(std::remove_if(g_list.begin(), g_list.end(), [&](const Shortcut& x) { return x.id == id; }), g_list.end());
                Save();
                sel.clear();
                select(g_list.empty() ? L"" : g_list.front().id);
            };
            m.push_back(del);
            popup(m, delRc.left, delRc.bottom + S(4));
            return;
        }
        if (PtIn(fName.box, px, py)) { focus(&fName); fName.mouseDown(px, py, false); return; }
        for (int i = 0; i < kColorCount; ++i) if (PtIn(colorRc[i], px, py)) { s->color = i; changed(); return; }
        int t = SegmentAt(trigSeg, 3, px, py);
        if (t >= 0) { commit(); s->trigger = t; changed(); return; }
        if (PtIn(enableRc, px, py)) { s->enabled = !s->enabled; changed(); return; }
        if (s->trigger == kDaily) {
            if (PtIn(fTime.box, px, py)) { focus(&fTime); fTime.mouseDown(px, py, false); return; }
            for (int i = 0; i < 7; ++i) if (PtIn(dayRc[i], px, py)) { s->days ^= 1 << i; if (!s->days) s->days = 1 << i; changed(); return; }
        }
        if (PtIn(addRc, px, py)) {
            std::vector<MenuItem> m;
            for (int i = 0; i < kKindCount; ++i) {
                MenuItem it;
                it.text = T(kKindNames[i][0], kKindNames[i][1]);
                std::wstring k = kKindIds[i];
                it.action = [this, k] { addAction(k); invalidate(); };
                m.push_back(it);
            }
            popup(m, addRc.left, addRc.bottom + S(4));
            return;
        }
        if (!PtIn(actArea, px, py)) { focus(nullptr); return; }
        for (size_t i = 0; i < s->actions.size(); ++i) {
            if (i < removeRc.size() && PtIn(removeRc[i], px, py)) {
                commit();
                s->actions.erase(s->actions.begin() + i);
                changed();
                rebuildArgs();
                focus(nullptr);
                return;
            }
            if (i < darkSeg.size() && s->actions[i].kind == L"dark") {
                int d = SegmentAt(darkSeg[i], 3, px, py);
                if (d >= 0) { s->actions[i].arg = d == 0 ? L"1" : d == 1 ? L"0" : L"toggle"; changed(); return; }
            }
            if (i < fArgs.size() && PtIn(fArgs[i]->box, px, py)) { focus(fArgs[i].get()); fArgs[i]->mouseDown(px, py, false); return; }
        }
        focus(nullptr);
    }

    bool keyDown(UINT vk) override {
        if (vk == VK_RETURN && focused) { commit(); focus(nullptr); return true; }
        if (vk == VK_TAB) {
            std::vector<TextEdit*> order{&fName};
            Shortcut* s = cur();
            if (s && s->trigger == kDaily) order.push_back(&fTime);
            for (auto& e : fArgs) order.push_back(e.get());
            size_t i = 0;
            while (i < order.size() && order[i] != focused) ++i;
            bool back = GetKeyState(VK_SHIFT) < 0;
            focus(order[(i + (back ? order.size() - 1 : 1)) % order.size()]);
            return true;
        }
        return false;
    }
};

static ShortcutsApp* g_app = nullptr;

void Open(const std::wstring& arg) {
    if (!g_app) g_app = new ShortcutsApp();
    g_app->openApp();
    if (!arg.empty() && Find(arg)) g_app->select(arg);
}
bool IsOpen() { return g_app && g_app->isOpen(); }
void Close() { if (g_app) g_app->closeApp(); }
HWND Window() { return g_app ? g_app->hwnd : nullptr; }

// headless: "demo", "empty", "new <name>", "add <kind> [arg]", "trigger <n>", "run", "select <n>"
void TestCmd(const std::wstring& cmd) {
    if (!g_app) g_app = new ShortcutsApp();
    std::wistringstream ws(cmd);
    std::wstring op;
    ws >> op;
    std::wstring rest;
    std::getline(ws, rest);
    if (!rest.empty() && rest[0] == L' ') rest.erase(0, 1);
    Load();
    if (op == L"demo") {
        g_list.clear();
        g_app->openApp();
        g_app->newShortcut(T(L"Gute Nacht", L"Good Night"), kDaily, L"22:00", {{L"dark", L"1"}, {L"volume", L"20"}, {L"standby", L""}});
        g_app->newShortcut(T(L"Arbeitsbeginn", L"Start of Work"), kManual, L"08:00",
                           {{L"app", T(L"Kalender", L"Calendar")}, {L"url", L"github.com"}, {L"wait", L"3"}, {L"notify", T(L"Guten Start in den Tag!", L"Have a good start to the day!")}});
        g_app->newShortcut(T(L"Fokus-Musik", L"Focus Music"), kStart, L"08:00", {{L"app", L"Spotify"}, {L"volume", L"35"}});
        g_app->select(g_list[1].id);
    } else if (op == L"empty") {
        g_list.clear();
        g_app->sel.clear();
        g_app->openApp();
        g_app->select(L"");
    } else if (op == L"select") {
        int n = _wtoi(rest.c_str());
        g_app->openApp();
        if (n >= 0 && n < (int)g_list.size()) g_app->select(g_list[n].id);
    } else if (op == L"add") {
        std::wistringstream a(rest);
        std::wstring kind, arg;
        a >> kind;
        std::getline(a, arg);
        if (!arg.empty() && arg[0] == L' ') arg.erase(0, 1);
        g_app->addAction(kind);
        if (Shortcut* s = g_app->cur()) { s->actions.back().arg = arg; g_app->rebuildArgs(); Save(); }
        g_app->focus(nullptr);
    } else if (op == L"run") {
        if (Shortcut* s = g_app->cur()) Run(s->id);
    } else if (op == L"tick") {
        Step();
    } else if (op == L"close") {
        g_app->closeApp();
    }
    g_app->invalidate();
}

} // namespace q::shortcuts
