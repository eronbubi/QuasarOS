// QuasarOS - Quasar assistant (Quasar Intelligence): press Ctrl twice, type, get an answer.
// Lives in the Dynamic Island like Siri in iOS 27 (wine red and white orb) and reads its answers
// out with Qwen3-TTS (voice.h).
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
#include "voice.h"
#include "ear.h"
#include "menubar.h"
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

// ---- The assistant: Siri-like, inside the Dynamic Island -----------------------------------
// Ctrl twice (or the logo in the menu bar): the island grows into one black bubble with a Liquid
// Glass edge. On top a glowing streak of wine red and white light (listening, thinking, speaking),
// under it the question field; the answer appears below in the same bubble, which grows downward,
// and is read out (voice.h). Esc or a click elsewhere: the bubble shrinks back into the island.
static void DrawSpeaker(ID2D1DeviceContext* dc, float cx, float cy, float s, bool on, const D2D1_COLOR_F& c) {
    ComPtr<ID2D1PathGeometry> p;
    gfx.d2d->CreatePathGeometry(&p);
    ComPtr<ID2D1GeometrySink> k;
    p->Open(&k);
    float l = cx - s * 0.48f;
    k->BeginFigure(D2D1::Point2F(l, cy - s * 0.16f), D2D1_FIGURE_BEGIN_FILLED);
    k->AddLine(D2D1::Point2F(l + s * 0.22f, cy - s * 0.16f));
    k->AddLine(D2D1::Point2F(l + s * 0.5f, cy - s * 0.4f));
    k->AddLine(D2D1::Point2F(l + s * 0.5f, cy + s * 0.4f));
    k->AddLine(D2D1::Point2F(l + s * 0.22f, cy + s * 0.16f));
    k->AddLine(D2D1::Point2F(l, cy + s * 0.16f));
    k->EndFigure(D2D1_FIGURE_END_CLOSED);
    k->Close();
    dc->FillGeometry(p.Get(), Brush(dc, c));
    float x0 = l + s * 0.62f;
    if (on) {
        for (int i = 1; i <= 2; ++i) {
            float r = s * 0.16f * i;
            ComPtr<ID2D1PathGeometry> a;
            gfx.d2d->CreatePathGeometry(&a);
            ComPtr<ID2D1GeometrySink> ak;
            a->Open(&ak);
            ak->BeginFigure(D2D1::Point2F(x0, cy - r), D2D1_FIGURE_BEGIN_HOLLOW);
            ak->AddArc(D2D1::ArcSegment(D2D1::Point2F(x0, cy + r), D2D1::SizeF(r, r), 0, D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
            ak->EndFigure(D2D1_FIGURE_END_OPEN);
            ak->Close();
            dc->DrawGeometry(a.Get(), Brush(dc, c), s * 0.09f);
        }
    } else {
        float r = s * 0.2f;
        dc->DrawLine(D2D1::Point2F(x0, cy - r), D2D1::Point2F(x0 + 2 * r, cy + r), Brush(dc, c), s * 0.09f);
        dc->DrawLine(D2D1::Point2F(x0, cy + r), D2D1::Point2F(x0 + 2 * r, cy - r), Brush(dc, c), s * 0.09f);
    }
}

// The microphone of the field (speech input, ear.h): a capsule on a stand.
static void DrawMic(ID2D1DeviceContext* dc, float cx, float cy, float s, const D2D1_COLOR_F& c, bool filled) {
    float w = s * 0.34f, h = s * 0.56f, top = cy - s * 0.48f;
    D2D1_ROUNDED_RECT cap{D2D1::RectF(cx - w / 2, top, cx + w / 2, top + h), w / 2, w / 2};
    if (filled) dc->FillRoundedRectangle(cap, Brush(dc, c));
    else dc->DrawRoundedRectangle(cap, Brush(dc, c), s * 0.085f);
    ComPtr<ID2D1PathGeometry> p;
    gfx.d2d->CreatePathGeometry(&p);
    ComPtr<ID2D1GeometrySink> k;
    p->Open(&k);
    float r = s * 0.30f, ay = top + h * 0.55f;
    k->BeginFigure(D2D1::Point2F(cx - r, ay), D2D1_FIGURE_BEGIN_HOLLOW);
    k->AddArc(D2D1::ArcSegment(D2D1::Point2F(cx + r, ay), D2D1::SizeF(r, r), 0, D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
    k->EndFigure(D2D1_FIGURE_END_OPEN);
    k->Close();
    dc->DrawGeometry(p.Get(), Brush(dc, c), s * 0.085f);
    dc->DrawLine(D2D1::Point2F(cx, ay + r), D2D1::Point2F(cx, cy + s * 0.46f), Brush(dc, c), s * 0.085f);
}

// The small model likes Markdown; the bubble shows plain text (**bold** -> bold, no # headings).
static std::wstring PlainText(const std::wstring& in) {
    std::wstring out;
    out.reserve(in.size());
    bool lineStart = true;
    for (size_t i = 0; i < in.size(); ++i) {
        wchar_t c = in[i];
        if ((c == L'*' || c == L'_') && i + 1 < in.size() && in[i + 1] == c) { ++i; continue; }   // ** and __
        if (c == L'`') continue;
        if (lineStart && c == L'#') { while (i + 1 < in.size() && (in[i + 1] == L'#' || in[i + 1] == L' ')) ++i; continue; }
        out += c;
        lineStart = c == L'\n';
    }
    return out;
}

class Assistant : public Layer {
public:
    struct Msg { bool user; std::wstring text; bool pending = false; bool error = false; };
    std::vector<Msg> msgs;
    TextField field;
    bool open = false, closing = false, busy = false, showCard = false;
    double openedAt = 0, lastUse = 0, closeAt = 0;
    Spring bw, bh, br, by;      // the bubble (design px): width, height, corner radius, top
    bool notchStyle = false;
    AiRequestPtr req;
    int gen = 0;
    std::wstring lastQuestion, lang = L"English", spokenPrefix;
    size_t spoken = 0;
    bool pushToTalk = false;          // listening while Ctrl is held (Ctrl twice and hold)
    double heardNothingAt = 0;        // "Nothing heard" shows briefly in the field
    float scroll = 0;
    bool userScrolled = false;

    // One bubble that grows out of the island: the light on top, the question field under it and
    // the answer below that (design px). Black on top; the Liquid Glass shows at the bottom edge.
    static constexpr float kW = 440, kLightH = 78, kFieldH = 46, kAnswerMax = 340, kRadius = 44, kPad = 40, kTop = 4, kRim = 8;

    void init() {
        create(L"QuasarOS Assistant", true);
        shell.add(this);
    }

    void springs(bool fast) {
        for (Spring* s : {&bw, &bh, &br, &by}) { s->stiffness = fast ? 420.0f : 230.0f; s->damping = fast ? 36.0f : 20.0f; }
    }

    void place() {
        RECT m = g.monitor;
        int W = Si(kW + 2 * kPad), H = Si(kTop + kLightH + kFieldH + kAnswerMax + 30 + kPad);
        setBounds((m.left + m.right) / 2 - W / 2, m.top, W, H);
    }
    float cx() const { return (float)w / 2; }
    D2D1_RECT_F bubble() const {
        float W = S(std::max(0.0f, bw.x)), H = S(std::max(0.0f, bh.x)), top = S(by.x);
        return D2D1::RectF(cx() - W / 2, top, cx() + W / 2, top + H);
    }
    float radius() const {
        D2D1_RECT_F b = bubble();
        return std::min(S(std::max(0.0f, br.x)), std::min(b.bottom - b.top, b.right - b.left) / 2);
    }
    // How far the island has grown into the bubble (0 island, 1 bubble).
    float grow() const { return std::clamp((bw.x - 83.0f) / (kW - 83.0f), 0.0f, 1.0f); }
    // The parts sit where the full bubble puts them; while it grows they are clipped by it.
    D2D1_RECT_F fieldRect() const {
        float top = S(by.x) + S(kLightH);
        return D2D1::RectF(cx() - S(kW) / 2 + S(kRim), top, cx() + S(kW) / 2 - S(kRim), top + S(kFieldH));
    }
    D2D1_RECT_F answerRect() const {
        D2D1_RECT_F f = fieldRect();
        return D2D1::RectF(f.left, f.bottom, f.right, f.bottom + std::min(contentH(), S(kAnswerMax)));
    }

    // ---- answer content: the last question and its answer ----
    const Msg* lastUser() const {
        for (auto it = msgs.rbegin(); it != msgs.rend(); ++it) if (it->user) return &*it;
        return nullptr;
    }
    const Msg* lastAnswer() const { return !msgs.empty() && !msgs.back().user ? &msgs.back() : nullptr; }
    float textW() const { return S(kW) - S(52); }
    IDWriteTextFormat* qFont() const { return AiWrapFont(S(13), false, Weight::Medium); }
    IDWriteTextFormat* aFont() const { return AiWrapFont(S(15)); }
    bool showQuestion() const { return lastUser() && (msgs.back().user || msgs.size() >= 2); }
    float qH() const {
        auto* u = lastUser();
        if (!u) return 0;
        return std::min(AiTextHeight(u->text, qFont(), textW()), S(38));
    }
    float aH() const {
        auto* a = lastAnswer();
        if (!a || (a->pending && a->text.empty())) return S(22);
        return AiTextHeight(a->text, aFont(), textW());
    }
    float contentH() const {   // physical px
        if (!showCard || msgs.empty()) return 0;
        float h = S(14);
        if (showQuestion()) h += qH() + S(8);
        return h + aH() + S(20);
    }
    float targetH() const {
        float a = std::min(contentH(), S(kAnswerMax)) / S(1.0f);
        return kLightH + kFieldH + (a > 0 ? a : 6.0f);
    }

    void relayout() {
        if (!closing) bh.target = targetH();
        if (!userScrolled) scroll = std::max(0.0f, contentH() - S(kAnswerMax));
        invalidate();
    }

    void updateRegion() {
        D2D1_RECT_F b = bubble();
        float pad = S(6);
        float H = std::max(bh.x, bh.target);
        setHitRegion({{D2D1::RectF(b.left - pad, std::max(0.0f, b.top - pad), b.right + pad, b.top + S(H) + pad), radius() + pad}});
    }

    void islandFrom(float& W, float& H, float& R, float& T) {
        D2D1_RECT_F r;
        float rad = 16;
        bool notch = false;
        float k = S(1.0f);
        if (IslandShape(r, rad, notch)) {
            notchStyle = notch;
            W = (r.right - r.left) / k; H = (r.bottom - r.top) / k; R = rad / k; T = (r.top - y) / k;
        } else {
            W = 83; H = 32; R = 16; T = kTop;
        }
    }

    void toggle() {
        if (open && !closing) { close(); return; }
        show_(true);
    }

    void show_(bool activate) {
        if (NowSeconds() - lastUse > 600 && !busy) msgs.clear();   // a fresh start after 10 minutes
        place();
        notchStyle = false;
        float W, H, R, T;
        if (!(open && closing)) {
            islandFrom(W, H, R, T);
            bw.snap(W); bh.snap(H); br.snap(R); by.snap(T);
            showCard = false;
        } else {
            islandFrom(W, H, R, T);   // only for notchStyle
        }
        springs(false);
        open = true;
        closing = false;
        bw.target = kW; br.target = kRadius; by.target = notchStyle ? 0.0f : kTop;
        openedAt = NowSeconds();
        scroll = 0;
        userScrolled = false;
        IslandSetCovered(true);
        relayout();
        updateRegion();
        show(true, activate);
        if (activate) {
            apps::ForceForeground(hwnd);
            if (!g.headless) SetFocus(hwnd);
        }
        SetTimer(hwnd, 1, 530, nullptr);
        AiWarmUp();
        VoicePrepare();   // the voice model loads while the question is typed
        invalidate();
        if (menubar) menubar->invalidate();
    }

    void close() {
        if (!open || closing) return;
        ear::Cancel();
        pushToTalk = false;
        KillTimer(hwnd, 2);
        KillTimer(hwnd, 3);
        closing = true;
        closeAt = NowSeconds();
        lastUse = NowSeconds();
        KillTimer(hwnd, 1);
        cancelRequest();
        VoiceStop();
        float W, H, R, T;
        islandFrom(W, H, R, T);
        springs(true);
        bw.target = W; bh.target = H; br.target = R; by.target = T;
        invalidate();
    }

    void finishClose() {
        open = false;
        closing = false;
        show(false);
        IslandSetCovered(false);
        if (menubar) menubar->invalidate();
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
    }

    void notify(const std::wstring& text) {
        msgs.push_back({false, text});
        lastUse = NowSeconds();
        if (!open || closing) show_(false);
        showCard = true;
        relayout();
        if (!g_aiDryRun) VoiceSpeak(text, AiDetectLanguage(text));
    }

    // Reads the answer out: all sentences go to the voice in one batch when the answer is complete
    // (the model writes faster than Qwen3-TTS speaks; a batch is much faster than one by one).
    void speakProgress(const std::wstring& t, bool final) {
        if (g_aiDryRun || !VoiceWanted()) return;
        if (spoken > 0 && (t.size() < spoken || t.compare(0, spoken, spokenPrefix) != 0)) return;   // text was rewritten
        size_t end = spoken;
        if (final) end = t.size();
        else
            for (size_t i = t.size() - 1; i > spoken; --i) {
                wchar_t c = t[i - 1];
                if ((c == L'.' || c == L'!' || c == L'?' || c == L':' || c == L'\n') && (t[i] == L' ' || t[i] == L'\n')) { end = i; break; }
            }
        if (end > spoken) {
            VoiceSpeak(t.substr(spoken, end - spoken), lang);
            spokenPrefix = t.substr(0, end);
            spoken = end;
        }
    }

    void submit(const std::wstring& raw) {
        std::wstring text = AiTrim(raw);
        if (text.empty()) return;
        cancelRequest();
        VoiceStop();
        lastQuestion = text;
        lastUse = NowSeconds();
        field.text.clear();
        msgs.push_back({true, text});
        showCard = true;
        scroll = 0;
        userScrolled = false;
        spoken = 0;
        spokenPrefix.clear();
        lang = AiDetectLanguage(text);
        AiAction act = ParseRules(text);
        if (act.kind != AiAction::None) {
            Log(L"assistant: rule %d \"%s\"", (int)act.kind, act.arg.c_str());
            msgs.push_back({false, Execute(act)});
            if (g_aiDryRun) Log(L"assistant answer: %s", msgs.back().text.c_str());
            relayout();   // actions are not read out: the app is open before the voice would be ready
            return;
        }
        // Ask the model with the recent conversation.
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
        AiChatOptions o;
        o.temperature = 0.6f;
        o.maxTokens = 500;
        int my = ++gen;
        req = AiChat(m, o,
                     [this, my](const std::wstring& t) {
                         if (my != gen || msgs.empty()) return;
                         std::wstring cleaned;
                         ParseModelCommands(t, lastQuestion, cleaned);
                         msgs.back().text = PlainText(cleaned);
                         relayout();
                     },
                     [this, my, text](const std::wstring& t, const std::wstring& err) {
                         if (my != gen || msgs.empty()) return;
                         busy = false;
                         req.reset();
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
                             last.text = PlainText(cleaned);
                             speakProgress(last.text, true);
                         }
                         lastUse = NowSeconds();
                         if (g_aiDryRun) Log(L"assistant answer: %s", last.text.c_str());   // developer runs only
                         relayout();
                     });
        relayout();
    }

    // ---- Layer ----
    bool animating() const override {
        return visible() && (!bw.settled() || !bh.settled() || !br.settled() || !by.settled() || busy || VoiceSpeaking() || ear::Busy() || closing || open);
    }
    void update(float dt) override {
        if (!visible()) return;
        for (Spring* s : {&bw, &bh, &br, &by}) s->step(dt);
        updateRegion();
        if (closing) {
            bool done = bw.settled() && bh.settled() && by.settled();
            if (done || NowSeconds() - closeAt > 0.8) finishClose();
        }
    }

    float contentAlpha() const {
        double now = NowSeconds();
        if (closing) return (float)std::clamp(1.0 - (now - closeAt) / 0.12, 0.0, 1.0);
        return (float)std::clamp((now - openedAt - 0.12) / 0.18, 0.0, 1.0);
    }
    float energy() const {
        double t = NowSeconds();
        if (ear::Listening()) return 0.30f + 0.70f * ear::Level();
        if (ear::Busy() || busy) return 0.55f + 0.15f * (float)std::sin(t * 6.0);
        if (VoiceSpeaking()) return 0.35f + 0.65f * VoiceLevel();
        return 0.0f;
    }

    D2D1_RECT_F voiceRect() const {
        D2D1_RECT_F f = fieldRect();
        float cy = (f.top + f.bottom) / 2;
        return D2D1::RectF(f.right - S(46), cy - S(16), f.right - S(12), cy + S(16));
    }
    // The microphone sits left of the speaker (or in its place without a voice).
    D2D1_RECT_F micRect() const {
        D2D1_RECT_F v = voiceRect();
        if (!VoiceAvailable()) return v;
        return D2D1::RectF(v.left - S(34), v.top, v.left - S(2), v.bottom);
    }

    // ---- speech input (ear.h) ----
    void startListening(bool ptt) {
        if (!ear::Available() || ear::Busy()) return;
        cancelRequest();
        VoiceStop();   // the voice must not end up in the recording
        pushToTalk = ptt;
        heardNothingAt = 0;
        field.text.clear();
        int myGen = gen;
        ear::Start([this, myGen](const std::wstring& text) {
            pushToTalk = false;
            KillTimer(hwnd, 3);
            if (!open || closing || myGen != gen) return;
            if (text.empty()) { heardNothingAt = NowSeconds(); invalidate(); return; }
            field.text = text;
            submit(text);
            invalidate();
        });
        if (ptt) SetTimer(hwnd, 3, 50, nullptr);   // watches the Ctrl key
        invalidate();
    }
    void toggleListening() {
        if (ear::Listening()) ear::Finish();
        else startListening(false);
    }

    bool adaptiveInk() const override { return false; }
    bool pointerFx() const override { return false; }
    // The edge of the bubble is real Liquid Glass (the shader of the Dock); the black inside is
    // drawn over it and leaves only the rim.
    void glassShapes(std::vector<GlassShape>& out) override {
        float k = grow();
        if (k <= 0.01f) return;
        GlassShape s;
        D2D1_RECT_F b = bubble();
        float rad = radius();
        if (notchStyle) b.top -= rad;   // MacBook notch: hangs from the top edge
        s.rect = b;
        // The glass is a circular rounded rect; a larger radius keeps it inside the squircle drawn on top.
        s.radius = std::min(rad * 1.52866483f, std::min(b.bottom - b.top, b.right - b.left) / 2);
        s.opacity = k;
        s.regular = false;   // clear glass like the Dock
        s.noClamp = true;
        out.push_back(s);
    }

    void draw(ID2D1DeviceContext* dc) override {
        D2D1_RECT_F b = bubble();
        float rad = radius();
        D2D1_RECT_F bb = b;
        if (notchStyle) bb.top -= rad;
        float k = grow();
        // Like "Search or Ask" on the iPhone: black on top, and the Liquid Glass shows at the bottom,
        // where the black thins out over the last few pixels and a bright lip of light runs along the
        // lower edge. The island itself (no glass yet) is all black.
        if (k < 1.0f) dc->FillRoundedRectangle(D2D1::RoundedRect(bb, rad, rad), Brush(dc, Rgba(0, 0, 0, 1.0f - k)));
        {
            float band = S(46);
            D2D1_GRADIENT_STOP st[4] = {{0.0f, Rgba(0, 0, 0, 0.97f)}, {0.55f, Rgba(0, 0, 0, 0.86f)},
                                        {0.85f, Rgba(0, 0, 0, 0.66f)}, {1.0f, Rgba(0, 0, 0, 0.52f)}};
            ComPtr<ID2D1GradientStopCollection> gs;
            dc->CreateGradientStopCollection(st, 4, &gs);
            ComPtr<ID2D1LinearGradientBrush> fill;
            if (gs) dc->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(0, bb.bottom - band), D2D1::Point2F(0, bb.bottom)), gs.Get(), &fill);
            if (fill) {
                fill->SetOpacity(k);
                dc->FillGeometry(SquircleGeometry(bb, rad).Get(), fill.Get());
            }
            // The edge: almost invisible on top, a bright lip at the bottom.
            D2D1_GRADIENT_STOP es[4] = {{0.0f, Rgba(1, 1, 1, 0.06f)}, {0.6f, Rgba(1, 1, 1, 0.09f)},
                                        {0.88f, Rgba(1, 1, 1, 0.28f)}, {1.0f, Rgba(1, 1, 1, 0.75f)}};
            ComPtr<ID2D1GradientStopCollection> eg;
            dc->CreateGradientStopCollection(es, 4, &eg);
            ComPtr<ID2D1LinearGradientBrush> edge;
            if (eg) dc->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(0, bb.top), D2D1::Point2F(0, bb.bottom)), eg.Get(), &edge);
            if (edge) {
                edge->SetOpacity(k);
                D2D1_RECT_F o = D2D1::RectF(bb.left + S(0.6f), bb.top + S(0.6f), bb.right - S(0.6f), bb.bottom - S(0.6f));
                dc->DrawGeometry(SquircleGeometry(o, rad - S(0.6f)).Get(), edge.Get(), S(1.2f));
            }
        }
        // Everything inside is clipped by the bubble.
        auto geo = SquircleGeometry(bb, rad);
        dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), geo.Get()), nullptr);
        double now = NowSeconds();
        // The light grows from a point in the middle of the island.
        float la = closing ? contentAlpha() : (float)std::clamp((now - openedAt) / 0.22, 0.0, 1.0);
        float lk = closing ? contentAlpha() : (float)(1.0 - std::pow(1.0 - la, 3.0));
        float lightTop = S(by.x) + (notchStyle ? S(4) : 0.0f);
        float lightCy = std::min(lightTop + S(kLightH) / 2 + S(2), (b.top + b.bottom) / 2);
        float len = S(kW) * 0.48f * (0.2f + 0.8f * lk) * (0.35f + 0.65f * k);
        float thick = S(kLightH) * 0.36f * (1.0f + 0.9f * std::max(VoiceLevel(), ear::Listening() ? ear::Level() : 0.0f)) * (0.5f + 0.5f * k);
        AiDrawStreak(dc, cx(), lightCy, len, thick, now, energy(), busy, la);
        float ca = contentAlpha();
        if (ca > 0.01f) {
            drawField(dc, ca);
            if (contentH() > 0) drawAnswer(dc, ca);
        }
        dc->PopLayer();
    }

    void drawField(ID2D1DeviceContext* dc, float a) {
        D2D1_RECT_F f = fieldRect();
        float cy = (f.top + f.bottom) / 2;
        D2D1_RECT_F tr = D2D1::RectF(f.left + S(22), f.top, f.right - S(ear::Available() && VoiceAvailable() ? 88 : 52), f.bottom);
        auto* fnt = Font(S(18));
        float tw = field.text.empty() ? 0 : MeasureText(field.text, fnt).width;
        float off = std::max(0.0f, tw - (tr.right - tr.left) + S(4));   // long questions scroll left
        dc->PushAxisAlignedClip(D2D1::RectF(tr.left - S(12), f.top, tr.right, f.bottom), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        if (field.text.empty()) {
            std::wstring ph = ear::Listening() ? T(L"Hört zu …", L"Listening…")
                            : ear::Busy() ? T(L"Erkenne Sprache …", L"Recognizing…")
                            : busy ? T(L"Denkt nach …", L"Thinking…")
                            : NowSeconds() - heardNothingAt < 2.5 ? T(L"Nichts verstanden", L"Didn’t catch that")
                            : T(L"Quasar fragen", L"Ask Quasar");
            DrawText(dc, ph, fnt, D2D1::RectF(tr.left + S(3), tr.top, tr.right, tr.bottom), Rgba(1, 1, 1, 0.42f * a), true);
        }
        else
            DrawText(dc, field.text, fnt, D2D1::RectF(tr.left - off, tr.top, tr.right + S(2000), tr.bottom), Rgba(1, 1, 1, 0.95f * a), true);
        // Caret with a soft wine red glow (iOS: a white line in a coloured glow).
        bool focused = g.headless || GetForegroundWindow() == hwnd;
        if (focused && !closing) {
            float x0 = tr.left + std::min(tw, tr.right - tr.left - S(4)) - off * 0 + S(1);
            if (field.text.empty()) x0 = tr.left;
            float blink = field.caretOn ? 1.0f : 0.25f;
            AiGlowAt(dc, x0 + S(1), cy, S(7), S(16), 0xD8456A, 0.55f * a * blink);
            dc->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x0, cy - S(12), x0 + S(2.2f), cy + S(12)), S(1.1f), S(1.1f)), Brush(dc, Rgba(1, 1, 1, 0.95f * a * blink)));
        }
        dc->PopAxisAlignedClip();
        if (VoiceAvailable()) {
            D2D1_RECT_F v = voiceRect();
            DrawSpeaker(dc, (v.left + v.right) / 2 - S(4), cy, S(19), VoiceWanted(), Rgba(1, 1, 1, (VoiceWanted() ? 0.6f : 0.35f) * a));
        }
        if (ear::Available()) {
            D2D1_RECT_F m = micRect();
            float mx = (m.left + m.right) / 2;
            bool on = ear::Listening();
            if (on) AiGlowAt(dc, mx, cy, S(16), S(16), 0xD8456A, (0.35f + 0.5f * ear::Level()) * a);
            DrawMic(dc, mx, cy, S(20), on ? Rgba(1, 1, 1, 0.95f * a) : Rgba(1, 1, 1, 0.45f * a), on);
        }
    }

    void drawAnswer(ID2D1DeviceContext* dc, float a) {
        D2D1_RECT_F r = answerRect();
        dc->PushAxisAlignedClip(r, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        float x0 = cx() - S(kW) / 2 + S(26);
        float yy = r.top + S(14) - scroll;
        if (showQuestion()) {
            float h = qH();
            dc->PushAxisAlignedClip(D2D1::RectF(x0, yy, x0 + textW(), yy + h), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
            AiDrawWrapped(dc, lastUser()->text, qFont(), D2D1::RectF(x0, yy, x0 + textW(), yy + h + S(40)), D2D1::ColorF(0xF2C4D1, 0.72f * a));
            dc->PopAxisAlignedClip();
            yy += h + S(8);
        }
        auto* ans = lastAnswer();
        if (!ans || (ans->pending && ans->text.empty())) AiDrawDots(dc, x0, yy + S(11), S(7), D2D1::ColorF(0xF6D3DD, 0.8f * a));
        else AiDrawWrapped(dc, ans->text, aFont(), D2D1::RectF(x0, yy, x0 + textW(), yy + aH() + S(4)), Rgba(1, 1, 1, (ans->error ? 0.55f : 0.94f) * a));
        dc->PopAxisAlignedClip();
    }

    bool onKey(UINT vk, bool down) override {
        if (!down || closing) return true;
        if (vk == VK_ESCAPE) { close(); return true; }
        if (vk == VK_RETURN) { submit(field.text); return true; }
        if (vk == VK_UP && field.text.empty() && !lastQuestion.empty()) { field.text = lastQuestion; invalidate(); return true; }
        if (field.onKey(vk)) invalidate();
        return false;
    }
    void onChar(wchar_t c) override {
        if (closing) return;
        if (field.onChar(c)) invalidate();
    }
    void onWheel(float delta) override {
        float maxS = std::max(0.0f, contentH() - S(kAnswerMax));
        scroll = std::clamp(scroll - delta * S(48), 0.0f, maxS);
        userScrolled = scroll < maxS - 1;
        invalidate();
    }
    void onMouseUp(float mx, float my, int button) override {
        if (button != 0 || closing) return;
        if (ear::Available() && PtIn(micRect(), mx, my)) {
            toggleListening();
            return;
        }
        if (VoiceAvailable() && PtIn(voiceRect(), mx, my)) {
            bool on = !VoiceWanted();
            SetSettingI(L"aiVoice", on ? 1 : 0);
            if (!on) VoiceStop();
            invalidate();
            return;
        }
        if (!PtIn(bubble(), mx, my)) close();
    }
    void onActivate(bool active) override {
        if (!active && open && !closing && NowSeconds() - openedAt > 0.4) {
            // Which window took the focus (helps when the assistant closes "by itself").
            HWND fg = GetForegroundWindow();
            wchar_t cls[64] = L"", exe[MAX_PATH] = L"";
            DWORD pid = 0;
            if (fg) { GetClassNameW(fg, cls, 64); GetWindowThreadProcessId(fg, &pid); }
            if (HANDLE h = pid ? OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid) : nullptr) {
                DWORD n = MAX_PATH;
                QueryFullProcessImageNameW(h, 0, exe, &n);
                CloseHandle(h);
            }
            Log(L"assistant: closed, focus went to %s (%s)", cls, PathFindFileNameW(exe));
            close();
        }
        invalidate();
    }
    LRESULT onOtherMessage(UINT msg, WPARAM wp, LPARAM, bool& handled) override {
        if (msg == WM_TIMER && wp == 1) {
            field.caretOn = !field.caretOn;
            invalidate();
            handled = true;
        }
        if (msg == WM_TIMER && wp == 2) {   // Ctrl twice and still held: push to talk
            KillTimer(hwnd, 2);
            if ((GetAsyncKeyState(VK_CONTROL) & 0x8000) && open && !closing) startListening(true);
            handled = true;
        }
        if (msg == WM_TIMER && wp == 3) {   // push to talk: Ctrl released ends the recording
            if (!pushToTalk || !(GetAsyncKeyState(VK_CONTROL) & 0x8000)) {
                KillTimer(hwnd, 3);
                if (pushToTalk && ear::Listening()) ear::Finish();
                pushToTalk = false;
            }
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
    if (!g_asst || !g_asst->open || g_asst->closing) {
        if (SettingI(L"aiCtrlTwice", 1) == 0) return;
        // Games and fullscreen videos: Ctrl is often crouch, two quick presses must not open a panel.
        HWND fg = GetForegroundWindow();
        if (fg && !IsOwnWindow(fg) && sys::IsFullscreenWindow(GetAncestor(fg, GA_ROOTOWNER) ? GetAncestor(fg, GA_ROOTOWNER) : fg)) return;
    }
    bool opening = !g_asst || !g_asst->open || g_asst->closing;
    Asst()->toggle();
    // Ctrl twice and keep holding it: talk while it is down (like holding the button for Siri).
    if (opening && ear::Available() && g_asst->open && !g_asst->closing) SetTimer(g_asst->hwnd, 2, 280, nullptr);
}

// The logo in the menu bar: no Ctrl setting and no fullscreen check (it was clicked).
void AiAssistantToggleFromMenu() {
    if (!AiEnabled()) return;
    Asst()->toggle();
}

bool AiAssistantActive() { return g_asst && g_asst->open && !g_asst->closing; }

// Developer demo: opens the panel and asks a question.
void AiAssistantAsk(const std::wstring& text) {
    auto* a = Asst();
    if (!a->open || a->closing) a->show_(true);
    a->submit(text);
}

bool AiAssistantContains(POINT p) {
    if (!g_asst || !g_asst->open) return false;
    float mx = (float)(p.x - g_asst->x), my = (float)(p.y - g_asst->y);
    return PtIn(g_asst->bubble(), mx, my);
}

void AiAssistantClose() { if (g_asst) g_asst->close(); }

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
