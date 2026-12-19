// QuasarOS - Quasar assistant (Quasar Intelligence): press Ctrl twice, type, get an answer.
// A glass bar at the bottom of the screen with the conversation above it, like "Type to Siri".
// Simple actions: open an app, start a timer, light/dark mode, volume. Obvious requests are
// recognised by rules here (fast and reliable); the model can also ask for an action with a
// tiny command protocol ([open: X], [timer: S | label], [dark], [light], [volume: N]), which is
// only carried out when the user's words back it up (small models invent commands).
#include "ai.h"
#include "shell.h"
#include "dock.h"
#include "system.h"
#include "island.h"
#include "textfield.h"
#include <mmdeviceapi.h>
#include <endpointvolume.h>

namespace q {

// ---- Prompts ------------------------------------------------------------------------------
static std::wstring DateText() {
    SYSTEMTIME st;
    GetLocalTime(&st);
    static const wchar_t* days[] = {L"Sunday", L"Monday", L"Tuesday", L"Wednesday", L"Thursday", L"Friday", L"Saturday"};
    static const wchar_t* months[] = {L"January", L"February", L"March", L"April", L"May", L"June", L"July", L"August",
                                      L"September", L"October", L"November", L"December"};
    wchar_t b[128];
    swprintf_s(b, L"%s, %d %s %d, %02d:%02d", days[st.wDayOfWeek % 7], st.wDay, months[(st.wMonth + 11) % 12], st.wYear, st.wHour, st.wMinute);
    return b;
}

std::wstring AiAssistantSystemPrompt(const std::wstring& lang, bool commands) {
    std::wstring s = L"You are Quasar, the assistant built into QuasarOS on this computer. Now it is " + DateText() +
                     L". Answer short, clear and friendly. Answer in " + lang + L".";
    if (commands)
        s += L"\nYou can control the computer. Write a command on its own line only when the user asks for that action:\n"
             L"[open: app name] opens an app\n"
             L"[timer: seconds | label] starts a timer\n"
             L"[dark] or [light] switches dark or light mode\n"
             L"[volume: 0-100] sets the sound volume";
    return s;
}

// ---- Actions ------------------------------------------------------------------------------
struct AiAction {
    enum Kind { None, Open, Timer, Dark, Light, Volume, VolumeUp, VolumeDown, Mute, Unmute } kind = None;
    std::wstring arg;                 // app name / timer label
    int n = 0;                        // seconds / volume
};

static std::wstring Normalize(const std::wstring& s) {
    std::wstring r = L" " + ToLower(s) + L" ";
    for (wchar_t& c : r)
        if (!(iswalnum(c) || c == L'%' || c == L'-' || c == L'.' || c == L',' || c == L':' || wcschr(L"äöüß", c))) c = L' ';
    // collapse spaces
    std::wstring o;
    for (wchar_t c : r)
        if (!(c == L' ' && !o.empty() && o.back() == L' ')) o += c;
    if (o.empty() || o[0] != L' ') o = L" " + o;
    if (o.back() != L' ') o += L' ';
    return o;
}

static bool Has(const std::wstring& n, const wchar_t* w) { return n.find(w) != std::wstring::npos; }

static int WordNumber(const std::wstring& w) {
    static const std::pair<const wchar_t*, int> nums[] = {
        {L"ein", 1}, {L"eine", 1}, {L"einen", 1}, {L"einer", 1}, {L"one", 1}, {L"a", 1}, {L"an", 1}, {L"zwei", 2}, {L"two", 2},
        {L"drei", 3}, {L"three", 3}, {L"vier", 4}, {L"four", 4}, {L"fünf", 5}, {L"five", 5}, {L"sechs", 6}, {L"six", 6},
        {L"sieben", 7}, {L"seven", 7}, {L"acht", 8}, {L"eight", 8}, {L"neun", 9}, {L"nine", 9}, {L"zehn", 10}, {L"ten", 10},
        {L"fünfzehn", 15}, {L"fifteen", 15}, {L"zwanzig", 20}, {L"twenty", 20}, {L"dreißig", 30}, {L"thirty", 30},
        {L"vierzig", 40}, {L"forty", 40}, {L"fünfzig", 50}, {L"fifty", 50}, {L"sechzig", 60}, {L"sixty", 60},
    };
    for (auto& [k, v] : nums)
        if (w == k) return v;
    if (!w.empty() && iswdigit(w[0])) return _wtoi(w.c_str());
    return -1;
}

static std::vector<std::wstring> Words(const std::wstring& n) {
    std::vector<std::wstring> out;
    size_t p = 0;
    while (p < n.size()) {
        size_t e = n.find(L' ', p);
        if (e == std::wstring::npos) e = n.size();
        if (e > p) out.push_back(n.substr(p, e - p));
        p = e + 1;
    }
    return out;
}

// Duration in seconds from "5 minuten", "1 hour 30 minutes", "eine halbe stunde", "90 s".
static int ParseDuration(const std::wstring& n) {
    if (Has(n, L" halbe stunde ") || Has(n, L" half an hour ") || Has(n, L" half hour ")) return 1800;
    if (Has(n, L" viertelstunde ") || Has(n, L" quarter of an hour ") || Has(n, L" quarter hour ")) return 900;
    auto w = Words(n);
    int total = 0;
    for (size_t i = 0; i < w.size(); ++i) {
        std::wstring tok = w[i], unit;
        int v = -1;
        // "5min" / "10s" glued together
        size_t k = 0;
        while (k < tok.size() && iswdigit(tok[k])) ++k;
        if (k > 0 && k < tok.size()) { v = _wtoi(tok.substr(0, k).c_str()); unit = tok.substr(k); }
        else {
            v = WordNumber(tok);
            if (v >= 0 && i + 1 < w.size()) unit = w[i + 1];
        }
        if (v < 0 || unit.empty()) continue;
        int mul = 0;
        if (unit.rfind(L"sek", 0) == 0 || unit.rfind(L"sec", 0) == 0 || unit == L"s") mul = 1;
        else if (unit.rfind(L"min", 0) == 0 || unit == L"m") mul = 60;
        else if (unit.rfind(L"stund", 0) == 0 || unit.rfind(L"hour", 0) == 0 || unit == L"h" || unit == L"std") mul = 3600;
        if (mul) total += v * mul;
    }
    return total;
}

static bool IsTimerRequest(const std::wstring& n) {
    return Has(n, L" timer") || Has(n, L" countdown") || Has(n, L" wecker ") || Has(n, L" erinnere mich in ") ||
           Has(n, L" remind me in ") || Has(n, L" stoppuhr ");
}

static std::wstring TimerLabel(const std::wstring& original) {
    std::wstring n = Normalize(original);
    for (const wchar_t* key : {L" für ", L" for ", L" namens ", L" called ", L" named "}) {
        size_t p = n.rfind(key);
        if (p == std::wstring::npos) continue;
        std::wstring rest = AiTrim(n.substr(p + wcslen(key)));
        // "für 5 minuten" is the duration, not a label
        auto w = Words(rest);
        if (w.empty() || WordNumber(w[0]) >= 0) continue;
        if (!rest.empty()) { rest[0] = towupper(rest[0]); return rest; }
    }
    return T(L"Timer", L"Timer");
}

static const wchar_t* kOpenVerbs[] = {L" öffne ", L" öffnen ", L" starte ", L" starten ", L" aufmachen ", L" open ", L" launch ",
                                      L" start ", L" run ", L" mach ", L" zeig ", L" show "};
static const wchar_t* kStrongOpenVerbs[] = {L" öffne ", L" öffnen ", L" starte ", L" starten ", L" aufmachen ", L" open ", L" launch "};

// The app phrase of "öffne den rechner", "open spotify please", "spotify starten", "mach spotify auf".
// strong: the user clearly asked to open something (otherwise only a matching app counts).
static std::wstring OpenTarget(const std::wstring& n, bool& strong) {
    std::wstring s = n;
    static const wchar_t* fillers[] = {L" bitte ", L" please ", L" mal ", L" kannst du ", L" könntest du ", L" can you ", L" could you ",
                                       L" für mich ", L" for me ", L" die app ", L" the app ", L" das programm ", L" app ", L" programm ",
                                       L" den ", L" die ", L" das ", L" the ", L" mir ", L" me ", L" jetzt ", L" now ", L" auf ", L" up "};
    strong = false;
    for (auto v : kStrongOpenVerbs)
        if (s.find(v) != std::wstring::npos) strong = true;
    if (s.rfind(L" mach ", 0) == 0 && s.size() >= 5 && s.compare(s.size() - 5, 5, L" auf ") == 0) strong = true;
    bool verb = false;
    for (auto v : kOpenVerbs) {
        size_t p = s.find(v);
        if (p == std::wstring::npos) continue;
        verb = true;
        s.replace(p, wcslen(v), L" ");
    }
    if (!verb) return L"";
    for (int pass = 0; pass < 2; ++pass)
        for (auto f : fillers) {
            size_t p;
            while ((p = s.find(f)) != std::wstring::npos) s.replace(p, wcslen(f), L" ");
        }
    std::wstring t = AiTrim(s);
    if (Words(t).size() > 4) return L"";   // a sentence, not an app name
    return t;
}

static int NameScore(const std::wstring& name, const std::wstring& q) {
    std::wstring n = ToLower(name);
    if (n == q) return 1000;
    size_t p = n.find(q);
    if (p == std::wstring::npos) return -1;
    if (p == 0) return 500 - (int)std::min<size_t>(n.size(), 200);
    if (n[p - 1] == L' ' || n[p - 1] == L'-') return 300 - (int)std::min<size_t>(n.size(), 200);
    return 100 - (int)std::min<size_t>(n.size(), 90);
}

// Finds an installed app by spoken name. Returns false if nothing fits.
static bool FindApp(const std::wstring& spoken, AppEntry& out) {
    std::wstring q = ToLower(AiTrim(spoken));
    if (q.empty()) return false;
    std::vector<std::wstring> tries{q};
    static const std::vector<std::vector<std::wstring>> syn = {
        {L"rechner", L"taschenrechner", L"calculator", L"calc"},
        {L"editor", L"notepad", L"texteditor", L"text editor"},
        {L"terminal", L"windows terminal", L"konsole", L"eingabeaufforderung", L"command prompt", L"cmd"},
        {L"paint", L"malen"},
        {L"browser", L"edge", L"microsoft edge"},
        {L"kamera", L"camera"},
        {L"uhr", L"clock", L"wecker"},
        {L"kalender", L"calendar"},
        {L"fotos", L"photos", L"bilder"},
        {L"mail", L"outlook", L"e-mail"},
        {L"task-manager", L"task manager", L"taskmanager"},
    };
    for (auto& group : syn)
        if (std::find(group.begin(), group.end(), q) != group.end())
            for (auto& s : group)
                if (s != q) tries.push_back(s);
    int best = -1;
    const AppEntry* hit = nullptr;
    for (auto& t : tries)
        for (auto& a : apps::All()) {
            int s = NameScore(a.name, t);
            if (t != q) s -= 50;   // a synonym counts a bit less than the exact words
            if (s > best) { best = s; hit = &a; }
        }
    if (!hit || best < 0) return false;
    out = *hit;
    return true;
}

static AiAction ParseRules(const std::wstring& text) {
    AiAction a;
    std::wstring n = Normalize(text);
    // Timer
    if (IsTimerRequest(n)) {
        int secs = ParseDuration(n);
        if (secs > 0) { a.kind = AiAction::Timer; a.n = secs; a.arg = TimerLabel(text); return a; }
    }
    // Light / dark mode
    bool modeWord = Has(n, L"modus") || Has(n, L" mode") || Has(n, L" design") || Has(n, L" theme") || Has(n, L"erscheinungsbild") ||
                    Has(n, L"appearance");
    bool imperative = false;
    for (auto v : {L" mach ", L" mache ", L" schalte ", L" schalt ", L" stell ", L" stelle ", L" aktiviere ", L" wechsle ", L" switch ",
                   L" turn ", L" make ", L" set ", L" enable ", L" activate ", L" use "})
        if (Has(n, v)) imperative = true;
    bool question = !text.empty() && (AiTrim(text).back() == L'?');
    size_t nw = Words(n).size();
    if (!question) {
        bool darkWord = Has(n, L"dunkelmodus") || Has(n, L"dark mode") || Has(n, L"darkmode") || Has(n, L"nachtmodus") || Has(n, L"night mode");
        bool lightWord = Has(n, L"hellmodus") || Has(n, L"light mode") || Has(n, L"lightmode") || Has(n, L"tagmodus") || Has(n, L"day mode");
        if (darkWord || (modeWord && (Has(n, L" dunkel") || Has(n, L" dunkl") || Has(n, L" dark "))) ||
            (imperative && nw <= 5 && (Has(n, L" dunkel ") || Has(n, L" dunkler ")))) {
            a.kind = AiAction::Dark;
            return a;
        }
        if (lightWord || (modeWord && (Has(n, L" hell") || Has(n, L" light "))) ||
            (imperative && nw <= 5 && (Has(n, L" hell ") || Has(n, L" heller ")))) {
            a.kind = AiAction::Light;
            return a;
        }
    }
    // Volume
    bool vol = Has(n, L"lautstärke") || Has(n, L"volume") || Has(n, L" lauter") || Has(n, L" leiser") || Has(n, L" louder") ||
               Has(n, L" quieter") || Has(n, L" stumm") || Has(n, L" mute") || Has(n, L" unmute") || Has(n, L" ton aus") ||
               Has(n, L" ton an ") || Has(n, L" sound off") || Has(n, L" sound on");
    if (vol && !question) {
        if (Has(n, L"unmute") || Has(n, L" ton an ") || Has(n, L" sound on") || Has(n, L"stumm aus") || Has(n, L"stummschaltung aus")) {
            a.kind = AiAction::Unmute;
            return a;
        }
        if (Has(n, L" mute") || Has(n, L" stumm") || Has(n, L" ton aus") || Has(n, L" sound off")) { a.kind = AiAction::Mute; return a; }
        for (auto& w : Words(n)) {
            std::wstring d = w;
            if (!d.empty() && d.back() == L'%') d.pop_back();
            if (!d.empty() && iswdigit(d[0])) {
                a.kind = AiAction::Volume;
                a.n = std::clamp(_wtoi(d.c_str()), 0, 100);
                return a;
            }
        }
        if (Has(n, L" lauter") || Has(n, L" louder") || Has(n, L" up ") || Has(n, L" erhöh") || Has(n, L" höher")) { a.kind = AiAction::VolumeUp; return a; }
        if (Has(n, L" leiser") || Has(n, L" quieter") || Has(n, L" down ") || Has(n, L" senk") || Has(n, L" runter") || Has(n, L" niedriger")) {
            a.kind = AiAction::VolumeDown;
            return a;
        }
    }
    // Open an app
    if (!question) {
        bool strong = false;
        std::wstring t = OpenTarget(n, strong);
        AppEntry e;
        std::wstring lt = ToLower(t);
        bool special = lt == L"einstellungen" || lt == L"settings" || lt == L"dateien" || lt == L"files" || lt == L"finder" ||
                       lt == L"explorer" || lt == L"systemeinstellungen";
        if (!t.empty() && (strong || special || FindApp(t, e))) { a.kind = AiAction::Open; a.arg = t; return a; }
    }
    return a;
}

// Commands the model wrote, kept only if the user's own words back them up.
static std::vector<AiAction> ParseModelCommands(const std::wstring& reply, const std::wstring& userText, std::wstring& cleaned) {
    std::vector<AiAction> out;
    std::wstring n = Normalize(userText);
    bool userOpen = false;
    for (auto v : kOpenVerbs)
        if (Has(n, v)) userOpen = true;
    bool userDigits = std::any_of(userText.begin(), userText.end(), [](wchar_t c) { return iswdigit(c) != 0; });
    cleaned.clear();
    size_t p = 0;
    while (p < reply.size()) {
        size_t a = reply.find(L'[', p);
        if (a == std::wstring::npos) { cleaned += reply.substr(p); break; }
        size_t b = reply.find(L']', a);
        if (b == std::wstring::npos) { cleaned += reply.substr(p); break; }
        cleaned += reply.substr(p, a - p);
        std::wstring cmd = AiTrim(reply.substr(a + 1, b - a - 1));
        std::wstring lc = ToLower(cmd);
        std::wstring arg;
        size_t colon = cmd.find(L':');
        if (colon != std::wstring::npos) arg = AiTrim(cmd.substr(colon + 1));
        AiAction x;
        if (lc.rfind(L"open", 0) == 0 && userOpen && !arg.empty()) {
            // the app name must appear in what the user wrote
            std::wstring first = Words(Normalize(arg)).empty() ? L"" : Words(Normalize(arg))[0];
            if (!first.empty() && Has(n, (L" " + first).c_str())) { x.kind = AiAction::Open; x.arg = arg; }
        } else if (lc.rfind(L"timer", 0) == 0 && userDigits && IsTimerRequest(n)) {
            size_t bar = arg.find(L'|');
            x.kind = AiAction::Timer;
            int fromUser = ParseDuration(n);   // the user's own numbers win over the model's
            x.n = fromUser > 0 ? fromUser : _wtoi(arg.c_str());
            x.arg = bar == std::wstring::npos ? std::wstring(T(L"Timer", L"Timer")) : AiTrim(arg.substr(bar + 1));
            if (x.n <= 0) x.kind = AiAction::None;
        } else if (lc == L"dark" && (Has(n, L"dunkel") || Has(n, L"dark") || Has(n, L"nacht") || Has(n, L"night"))) {
            x.kind = AiAction::Dark;
        } else if (lc == L"light" && (Has(n, L" hell") || Has(n, L"light") || Has(n, L" tag"))) {
            x.kind = AiAction::Light;
        } else if (lc.rfind(L"volume", 0) == 0 && (Has(n, L"laut") || Has(n, L"volume") || Has(n, L"leise") || Has(n, L" ton ") ||
                                                   Has(n, L"sound") || Has(n, L"louder") || Has(n, L"quiet"))) {
            x.kind = AiAction::Volume;
            x.n = std::clamp(_wtoi(arg.c_str()), 0, 100);
        }
        if (x.kind != AiAction::None) out.push_back(x);
        p = b + 1;
    }
    cleaned = AiTrim(cleaned);
    // only arrows or punctuation left between the commands
    if (std::none_of(cleaned.begin(), cleaned.end(), [](wchar_t c) { return iswalnum(c) != 0; })) cleaned.clear();
    return out;
}

static ComPtr<IAudioEndpointVolume> VolumeEndpoint() {
    ComPtr<IMMDeviceEnumerator> en;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en)))) return nullptr;
    ComPtr<IMMDevice> dev;
    if (FAILED(en->GetDefaultAudioEndpoint(eRender, eConsole, &dev))) return nullptr;
    ComPtr<IAudioEndpointVolume> v;
    dev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, (void**)v.GetAddressOf());
    return v;
}

static std::wstring DurationText(int secs) {
    int h = secs / 3600, m = (secs % 3600) / 60, s = secs % 60;
    wchar_t b[64];
    if (h && m) swprintf_s(b, L"%d h %d min", h, m);
    else if (h) swprintf_s(b, L"%d h", h);
    else if (m && s) swprintf_s(b, L"%d min %d s", m, s);
    else if (m) swprintf_s(b, L"%d min", m);
    else swprintf_s(b, L"%d s", s);
    return b;
}

static void AssistantNotify(const std::wstring& text);

// Built-in timer, used until the shell wires AiTimerHook to the Dynamic Island.
static std::map<UINT_PTR, std::wstring> g_timers;
static void CALLBACK FallbackTimerProc(HWND, UINT, UINT_PTR id, DWORD) {
    KillTimer(nullptr, id);
    std::wstring label = g_timers[id];
    g_timers.erase(id);
    MessageBeep(MB_ICONASTERISK);
    AssistantNotify(std::wstring(T(L"Timer abgelaufen: ", L"Timer done: ")) + label);
}

// Carries out an action. Returns the line the assistant shows.
static std::wstring Execute(const AiAction& a) {
    wchar_t b[256];
    switch (a.kind) {
    case AiAction::Open: {
        std::wstring q = ToLower(AiTrim(a.arg));
        if (q == L"einstellungen" || q == L"settings" || q == L"quasaros einstellungen" || q == L"quasaros settings" ||
            q == L"systemeinstellungen" || q == L"system settings") {
            Log(L"assistant: open settings%s", g_aiDryRun ? L" (dry run)" : L"");
            if (!g_aiDryRun) OpenSettings();
            return T(L"Öffne die Einstellungen.", L"Opening Settings.");
        }
        if (q == L"dateien" || q == L"files" || q == L"finder" || q == L"explorer" || q == L"datei-explorer" || q == L"file explorer") {
            Log(L"assistant: open files%s", g_aiDryRun ? L" (dry run)" : L"");
            if (!g_aiDryRun) apps::OpenInFiles(L"");
            return T(L"Öffne Dateien.", L"Opening Files.");
        }
        AppEntry e;
        if (!FindApp(a.arg, e)) {
            swprintf_s(b, T(L"Ich finde keine App namens „%s“.", L"I can't find an app called “%s”."), a.arg.c_str());
            return b;
        }
        Log(L"assistant: open %s%s", e.name.c_str(), g_aiDryRun ? L" (dry run)" : L"");
        if (!g_aiDryRun) apps::Launch(e);
        swprintf_s(b, T(L"Öffne %s.", L"Opening %s."), e.name.c_str());
        return b;
    }
    case AiAction::Timer: {
        int secs = std::clamp(a.n, 1, 24 * 3600);
        Log(L"assistant: timer %d s \"%s\"%s", secs, a.arg.c_str(), g_aiDryRun ? L" (dry run)" : L"");
        if (!g_aiDryRun) {
            if (AiTimerHook) AiTimerHook(secs, a.arg);
            else if (g.shellRunning && SettingI(L"islandOn", 1) && SettingI(L"islandTimer", 1)) IslandStartTimer(secs, a.arg);
            else {   // Dynamic Island switched off: a small built-in timer
                UINT_PTR id = SetTimer(nullptr, 0, (UINT)secs * 1000, FallbackTimerProc);
                if (id) g_timers[id] = a.arg;
            }
        }
        swprintf_s(b, T(L"Timer läuft: %s (%s).", L"Timer started: %s (%s)."), DurationText(secs).c_str(), a.arg.c_str());
        return b;
    }
    case AiAction::Dark:
    case AiAction::Light: {
        bool d = a.kind == AiAction::Dark;
        Log(L"assistant: %s mode%s", d ? L"dark" : L"light", g_aiDryRun ? L" (dry run)" : L"");
        if (!g_aiDryRun && d != g.dark) {
            SetSystemDarkMode(d);
            g.dark = d;
            ClearIconCache();
            for (Layer* l : shell.layers) l->invalidate();
        }
        return d ? T(L"Dunkelmodus ist an.", L"Dark mode is on.") : T(L"Hellmodus ist an.", L"Light mode is on.");
    }
    case AiAction::Volume:
    case AiAction::VolumeUp:
    case AiAction::VolumeDown:
    case AiAction::Mute:
    case AiAction::Unmute: {
        auto ep = VolumeEndpoint();
        float cur = 0.5f;
        if (ep) ep->GetMasterVolumeLevelScalar(&cur);
        if (a.kind == AiAction::Mute || a.kind == AiAction::Unmute) {
            bool m = a.kind == AiAction::Mute;
            Log(L"assistant: mute %d%s", m, g_aiDryRun ? L" (dry run)" : L"");
            if (ep && !g_aiDryRun) ep->SetMute(m, nullptr);
            return m ? T(L"Ton aus.", L"Sound off.") : T(L"Ton an.", L"Sound on.");
        }
        float v = a.kind == AiAction::Volume ? a.n / 100.0f : std::clamp(cur + (a.kind == AiAction::VolumeUp ? 0.1f : -0.1f), 0.0f, 1.0f);
        Log(L"assistant: volume %.0f%%%s", v * 100, g_aiDryRun ? L" (dry run)" : L"");
        if (ep && !g_aiDryRun) {
            ep->SetMasterVolumeLevelScalar(v, nullptr);
            if (v > 0) ep->SetMute(FALSE, nullptr);
        }
        if (!ep) return T(L"Ich finde kein Audiogerät.", L"No audio device found.");
        swprintf_s(b, T(L"Lautstärke: %d %%.", L"Volume: %d%%."), (int)std::lround(v * 100));
        return b;
    }
    default: return L"";
    }
}

// ---- The panel ----------------------------------------------------------------------------
class Assistant : public Layer {
public:
    struct Msg { bool user; std::wstring text; bool pending = false; bool error = false; };
    std::vector<Msg> msgs;
    TextField field;
    bool open = false, busy = false;
    double openedAt = 0, lastUse = 0;
    Spring appear, convH;
    AiRequestPtr req;
    int gen = 0;
    std::wstring lastQuestion;
    float scroll = 0;   // 0 = newest at the bottom

    float M() const { return S(40); }
    float BW() const { return S(640); }
    float barH() const { return S(52); }
    float maxConv() const { return S(430); }

    void init() {
        create(L"QuasarOS Assistant", true);
        appear.stiffness = 640; appear.damping = 46;
        convH.stiffness = 520; convH.damping = 46;
        shell.add(this);
    }

    void place() {
        RECT m = g.monitor;
        int dockH = dock ? dock->reservedHeight() : Si(84);
        int W = (int)(BW() + 2 * M());
        int H = (int)(barH() + S(12) + maxConv() + 2 * M());
        int bottom = m.bottom - dockH - Si(18);
        setBounds(m.left + (m.right - m.left - W) / 2, bottom - H + (int)M(), W, H);
    }

    D2D1_RECT_F barRect() const { return D2D1::RectF(M(), h - M() - barH(), M() + BW(), h - M()); }
    D2D1_RECT_F convRect() const {
        auto b = barRect();
        float ch = std::max(0.0f, convH.x);
        return D2D1::RectF(M(), b.top - S(12) - ch, M() + BW(), b.top - S(12));
    }

    float msgWidth() const { return BW() - S(48); }
    float msgHeight(const Msg& m) const {
        if (m.pending && m.text.empty()) return S(30);
        float wmax = m.user ? msgWidth() * 0.75f - S(24) : msgWidth();
        return AiTextHeight(m.text, AiWrapFont(S(14)), wmax) + (m.user ? S(16) : S(4));
    }
    float contentHeight() const {
        if (msgs.empty()) return 0;
        float hgt = S(14);
        for (auto& m : msgs) hgt += msgHeight(m) + S(10);
        return hgt + S(4);
    }

    void relayout() {
        convH.target = std::min(contentHeight(), maxConv());
        updateRegion();
        invalidate();
    }

    void updateRegion() {
        auto b = barRect();
        std::vector<RegionRect> rr{{D2D1::RectF(b.left - S(4), b.top - S(4), b.right + S(4), b.bottom + S(4)), barH() / 2 + S(4)}};
        float ch = std::max(convH.x, convH.target);
        if (ch > 1) rr.push_back({D2D1::RectF(M() - S(4), b.top - S(12) - ch - S(4), M() + BW() + S(4), b.top - S(8)), S(26)});
        setHitRegion(rr);
    }

    void toggle() {
        if (open) { close(); return; }
        show_(true);
    }

    void show_(bool activate) {
        if (NowSeconds() - lastUse > 600 && !busy) msgs.clear();   // a fresh start after 10 minutes
        place();
        open = true;
        openedAt = NowSeconds();
        appear.snap(0);
        appear.target = 1;
        convH.snap(std::min(contentHeight(), maxConv()));
        convH.target = convH.x;
        scroll = 0;
        updateRegion();
        show(true, activate);
        if (activate) {
            apps::ForceForeground(hwnd);
            if (!g.headless) SetFocus(hwnd);
        }
        SetTimer(hwnd, 1, 530, nullptr);
        AiWarmUp();
        invalidate();
    }

    void close() {
        if (!open) return;
        open = false;
        lastUse = NowSeconds();
        KillTimer(hwnd, 1);
        show(false);
    }

    void cancelRequest() {
        ++gen;
        if (req) AiCancel(req);
        req.reset();
        if (busy && !msgs.empty() && msgs.back().pending) {
            msgs.back().pending = false;
            if (msgs.back().text.empty()) msgs.pop_back();
        }
        busy = false;
        GlowSet(this, false);
    }

    void notify(const std::wstring& text) {
        msgs.push_back({false, text});
        lastUse = NowSeconds();
        if (!open) show_(false);
        relayout();
    }

    void submit(const std::wstring& raw) {
        std::wstring text = AiTrim(raw);
        if (text.empty()) return;
        cancelRequest();
        lastQuestion = text;
        lastUse = NowSeconds();
        field.text.clear();
        msgs.push_back({true, text});
        scroll = 0;
        AiAction act = ParseRules(text);
        if (act.kind != AiAction::None) {
            Log(L"assistant: rule %d \"%s\"", (int)act.kind, act.arg.c_str());
            msgs.push_back({false, Execute(act)});
            if (g_aiDryRun) Log(L"assistant answer: %s", msgs.back().text.c_str());
            relayout();
            return;
        }
        // Ask the model with the recent conversation.
        std::wstring lang = AiDetectLanguage(text);
        std::vector<AiMessage> m{{L"system", AiAssistantSystemPrompt(lang, true)}};
        // Earlier turns only while they are in the same language: a small model keeps answering in
        // the language of the history otherwise.
        size_t start = msgs.size() - 1;
        while (start >= 2 && msgs.size() - start < 9 && msgs[start - 2].user && !msgs[start - 1].user &&
               AiDetectLanguage(msgs[start - 2].text) == lang)
            start -= 2;
        for (size_t i = start; i < msgs.size(); ++i)
            if (!msgs[i].error) m.push_back({msgs[i].user ? L"user" : L"assistant", msgs[i].text});
        msgs.push_back({false, L"", true});
        busy = true;
        GlowSet(this, true);
        AiChatOptions o;
        o.temperature = 0.6f;
        o.maxTokens = 500;
        int my = ++gen;
        req = AiChat(m, o,
                     [this, my](const std::wstring& t) {
                         if (my != gen || msgs.empty()) return;
                         std::wstring cleaned;
                         ParseModelCommands(t, lastQuestion, cleaned);
                         msgs.back().text = cleaned;
                         relayout();
                     },
                     [this, my, text](const std::wstring& t, const std::wstring& err) {
                         if (my != gen || msgs.empty()) return;
                         busy = false;
                         req.reset();
                         GlowSet(this, false);
                         Msg& last = msgs.back();
                         last.pending = false;
                         if (!err.empty()) {
                             last.text = AiFriendlyError(err);
                             last.error = true;
                         } else {
                             std::wstring cleaned;
                             auto acts = ParseModelCommands(t, text, cleaned);
                             std::wstring done;
                             for (auto& a : acts) {
                                 Log(L"assistant: model command %d \"%s\"", (int)a.kind, a.arg.c_str());
                                 std::wstring line = Execute(a);
                                 if (!line.empty()) done += (done.empty() ? L"" : L"\n") + line;
                             }
                             if (!done.empty()) cleaned = cleaned.empty() ? done : cleaned + L"\n" + done;
                             if (cleaned.empty()) cleaned = T(L"Das kann ich leider noch nicht.", L"Sorry, I can't do that yet.");
                             last.text = cleaned;
                         }
                         lastUse = NowSeconds();
                         if (g_aiDryRun) Log(L"assistant answer: %s", last.text.c_str());   // developer runs only
                         relayout();
                     });
        relayout();
    }

    // ---- Layer ----
    bool animating() const override { return !appear.settled() || !convH.settled() || busy; }
    void update(float dt) override {
        appear.step(dt);
        bool was = convH.settled();
        convH.step(dt);
        if (!was || !convH.settled()) updateRegion();
    }

    void glassShapes(std::vector<GlassShape>& out) override {
        float a = std::clamp(appear.x, 0.0f, 1.0f);
        GlassShape b;
        b.rect = barRect();
        b.radius = barH() / 2;
        b.opacity = a;
        b.regular = true;
        b.tintBoost = 0.42f;
        b.blurPx = 7;
        b.group = 0;
        out.push_back(b);
        if (convH.x > 4) {
            GlassShape c;
            c.rect = convRect();
            c.radius = S(24);
            c.opacity = a;
            c.regular = true;
            c.tintBoost = 0.55f;
            c.blurPx = 9;
            c.group = 1;
            out.push_back(c);
        }
    }

    void draw(ID2D1DeviceContext* dc) override {
        float a = std::clamp(appear.x, 0.0f, 1.0f);
        D2D1_COLOR_F label = g.dark ? Rgba(1, 1, 1, 0.92f * a) : Rgba(0, 0, 0, 0.86f * a);
        D2D1_COLOR_F sub = g.dark ? Rgba(1, 1, 1, 0.5f * a) : Rgba(0, 0, 0, 0.45f * a);
        auto b = barRect();
        AiDrawSparkle(dc, b.left + S(30), (b.top + b.bottom) / 2, S(20), Accent(a));
        D2D1_RECT_F tr = D2D1::RectF(b.left + S(52), b.top, b.right - S(60), b.bottom);
        auto* f = Font(S(17));
        if (field.text.empty()) DrawText(dc, T(L"Quasar fragen", L"Ask Quasar"), f, tr, sub, true);
        else DrawText(dc, field.text, f, tr, label, true);
        if (field.caretOn && GetForegroundWindow() == hwnd) {
            float tw = field.text.empty() ? 0 : MeasureText(field.text, f).width;
            float cx = std::min(tr.left + tw + S(1), tr.right);
            dc->FillRectangle(D2D1::RectF(cx, b.top + S(15), cx + S(2), b.bottom - S(15)), Brush(dc, Accent(a)));
        }
        DrawText(dc, L"esc", Font(S(11), Weight::Medium, true), D2D1::RectF(b.right - S(52), b.top, b.right - S(18), b.bottom), sub, true);
        if (convH.x < 6) return;
        auto c = convRect();
        dc->PushAxisAlignedClip(D2D1::RectF(c.left, c.top + S(12), c.right, c.bottom - S(4)), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        // newest message at the bottom; older ones scroll out at the top
        float total = contentHeight();
        float yy = c.bottom - total + S(14) + scroll;
        float x0 = c.left + S(24);
        auto* wf = AiWrapFont(S(14));
        for (auto& m : msgs) {
            float mh = msgHeight(m);
            if (yy + mh > c.top - S(40) && yy < c.bottom) {
                if (m.user) {
                    float wmax = msgWidth() * 0.75f - S(24);
                    float tw = std::min(wmax, MeasureText(m.text, Font(S(14))).width + S(2));
                    D2D1_RECT_F bub = D2D1::RectF(c.right - S(24) - tw - S(24), yy, c.right - S(24), yy + mh);
                    dc->FillRoundedRectangle(D2D1::RoundedRect(bub, S(16), S(16)), Brush(dc, Accent(a)));
                    AiDrawWrapped(dc, m.text, wf, D2D1::RectF(bub.left + S(12), yy + S(8), bub.right - S(10), yy + mh), Rgba(1, 1, 1, a));
                } else if (m.pending && m.text.empty()) {
                    AiDrawDots(dc, x0, yy + S(15), S(7), sub);
                } else {
                    AiDrawWrapped(dc, m.text, wf, D2D1::RectF(x0, yy, x0 + msgWidth(), yy + mh + S(4)), m.error ? sub : label);
                }
            }
            yy += mh + S(10);
        }
        dc->PopAxisAlignedClip();
    }

    bool onKey(UINT vk, bool down) override {
        if (!down) return true;
        if (vk == VK_ESCAPE) {
            if (busy) cancelRequest();
            close();
            return true;
        }
        if (vk == VK_RETURN) { submit(field.text); return true; }
        if (vk == VK_UP && field.text.empty() && !lastQuestion.empty()) { field.text = lastQuestion; invalidate(); return true; }
        if (field.onKey(vk)) invalidate();
        return false;
    }
    void onChar(wchar_t c) override {
        if (field.onChar(c)) invalidate();
    }
    void onWheel(float delta) override {
        float maxS = std::max(0.0f, contentHeight() - maxConv());
        scroll = std::clamp(scroll + delta * S(48), 0.0f, maxS);
        invalidate();
    }
    void onMouseUp(float mx, float my, int button) override {
        if (button != 0) return;
        auto b = barRect();
        auto c = convRect();
        if (!PtIn(b, mx, my) && !PtIn(c, mx, my)) close();
    }
    void onActivate(bool active) override {
        if (!active && open && NowSeconds() - openedAt > 0.4) close();
        invalidate();
    }
    LRESULT onOtherMessage(UINT msg, WPARAM wp, LPARAM, bool& handled) override {
        if (msg == WM_TIMER && wp == 1) {
            field.caretOn = !field.caretOn;
            invalidate();
            handled = true;
        }
        return 0;
    }
};

static Assistant* g_asst = nullptr;
static Assistant* Asst() {
    if (!g_asst) { g_asst = new Assistant(); g_asst->init(); }
    return g_asst;
}

static void AssistantNotify(const std::wstring& text) { Asst()->notify(text); }

void AiToggleAssistant() {
    if (!AiEnabled()) return;
    if (!g_asst || !g_asst->open) {
        if (SettingI(L"aiCtrlTwice", 1) == 0) return;
        // Games and fullscreen videos: Ctrl is often crouch, two quick presses must not open a panel.
        HWND fg = GetForegroundWindow();
        if (fg && !IsOwnWindow(fg) && sys::IsFullscreenWindow(GetAncestor(fg, GA_ROOTOWNER) ? GetAncestor(fg, GA_ROOTOWNER) : fg)) return;
    }
    Asst()->toggle();
}

// Developer demo: opens the panel and asks a question.
void AiAssistantAsk(const std::wstring& text) {
    auto* a = Asst();
    if (!a->open) a->show_(true);
    a->submit(text);
}

bool AiAssistantContains(POINT p) {
    if (!g_asst || !g_asst->open) return false;
    float mx = (float)(p.x - g_asst->x), my = (float)(p.y - g_asst->y);
    return PtIn(g_asst->barRect(), mx, my) || PtIn(g_asst->convRect(), mx, my);
}

void AiAssistantClose() { if (g_asst) { g_asst->cancelRequest(); g_asst->close(); } }

// Rule check for the developer self-test: action kind, argument and number.
std::wstring AiRuleDebug(const std::wstring& text) {
    AiAction a = ParseRules(text);
    static const wchar_t* names[] = {L"none", L"open", L"timer", L"dark", L"light", L"volume", L"volume+", L"volume-", L"mute", L"unmute"};
    wchar_t b[300];
    swprintf_s(b, L"%s | %s | %d", names[a.kind], a.arg.c_str(), a.n);
    return b;
}
std::wstring AiModelCommandDebug(const std::wstring& reply, const std::wstring& user) {
    std::wstring cleaned;
    auto acts = ParseModelCommands(reply, user, cleaned);
    std::wstring r = L"[" + std::to_wstring(acts.size()) + L"] ";
    for (auto& a : acts) r += std::to_wstring((int)a.kind) + L":" + a.arg + L":" + std::to_wstring(a.n) + L" ";
    return r + L"| " + cleaned;
}

// ---- Shared entry points ----------------------------------------------------------------
void AiWritingToolsClose();
bool AiWritingToolsContains(POINT p);
bool AiWritingToolsOpen();

void AiCloseAll() {
    AiAssistantClose();
    AiWritingToolsClose();
}

void AiOnGlobalClick(POINT p) {
    HWND under = WindowFromPoint(p);
    if (g_asst && g_asst->open && under != g_asst->hwnd && !AiAssistantContains(p)) g_asst->close();
    if (AiWritingToolsOpen() && !AiWritingToolsContains(p)) {
        // the panel itself handles clicks on its own window
        bool own = false;
        for (Layer* l : shell.layers)
            if (l->hwnd == under) own = true;
        if (!own) AiWritingToolsClose();
    }
}

} // namespace q
