// QuasarOS - Writing Tools (Quasar Intelligence).
// Select text in any app and press Ctrl+Alt+W: QuasarOS copies the selection (the clipboard is
// saved first and restored right after), shows a glass panel next to the text with Proofread,
// Rewrite, Friendly, Professional, Concise, Summary, Key Points, List, Table and a free
// instruction field. The answer streams in; "Replace" pastes it over the selection (again with
// the clipboard restored afterwards), "Copy" copies it.
#include "ai.h"
#include "shell.h"
#include "textfield.h"
#include <thread>

namespace q {

// ---- Clipboard ------------------------------------------------------------------------
namespace {
struct ClipItem { UINT fmt; std::vector<uint8_t> data; };
struct ClipSave { std::vector<ClipItem> items; bool ok = false; };
}

static bool OpenClip() {
    for (int i = 0; i < 50; ++i) {
        if (OpenClipboard(g.mainWnd)) return true;
        Sleep(10);
    }
    Log(L"writing tools: clipboard busy");
    return false;
}

// Formats that keep this content out of Windows clipboard history and cloud clipboard.
static void MarkClipboardPrivate() {
    static UINT ex = RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing");
    static UINT hist = RegisterClipboardFormatW(L"CanIncludeInClipboardHistory");
    static UINT cloud = RegisterClipboardFormatW(L"CanUploadToCloudClipboard");
    auto put = [](UINT f, DWORD v) {
        HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD));
        if (!h) return;
        *(DWORD*)GlobalLock(h) = v;
        GlobalUnlock(h);
        if (!SetClipboardData(f, h)) GlobalFree(h);
    };
    put(ex, 0);
    put(hist, 0);
    put(cloud, 0);
}

static ClipSave SaveClipboard() {
    ClipSave s;
    if (!OpenClip()) return s;
    bool hasUnicode = IsClipboardFormatAvailable(CF_UNICODETEXT) != 0;
    size_t total = 0;
    UINT f = 0;
    while ((f = EnumClipboardFormats(f)) != 0) {
        if (f == CF_BITMAP || f == CF_METAFILEPICT || f == CF_PALETTE || f == CF_ENHMETAFILE || f == CF_OWNERDISPLAY ||
            f == CF_DSPBITMAP || f == CF_DSPMETAFILEPICT || f == CF_DSPENHMETAFILE)
            continue;                                            // GDI handles, not memory
        if ((f == CF_TEXT || f == CF_OEMTEXT) && hasUnicode) continue;   // Windows makes these from the Unicode text
        if ((f >= CF_PRIVATEFIRST && f <= CF_PRIVATELAST) || (f >= CF_GDIOBJFIRST && f <= CF_GDIOBJLAST)) continue;
        HANDLE h = GetClipboardData(f);
        if (!h) continue;
        SIZE_T n = GlobalSize(h);
        if (!n || total + n > (64u << 20)) continue;
        void* p = GlobalLock(h);
        if (!p) continue;
        ClipItem it;
        it.fmt = f;
        it.data.assign((uint8_t*)p, (uint8_t*)p + n);
        GlobalUnlock(h);
        total += n;
        s.items.push_back(std::move(it));
    }
    CloseClipboard();
    s.ok = true;
    return s;
}

static void RestoreClipboard(const ClipSave& s) {
    if (!s.ok || !OpenClip()) return;
    EmptyClipboard();
    for (auto& it : s.items) {
        HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, it.data.size());
        if (!h) continue;
        memcpy(GlobalLock(h), it.data.data(), it.data.size());
        GlobalUnlock(h);
        if (!SetClipboardData(it.fmt, h)) GlobalFree(h);
    }
    MarkClipboardPrivate();   // the restored content is already in the history once
    CloseClipboard();
}

static std::wstring ReadClipboardText() {
    std::wstring r;
    if (!OpenClip()) return r;
    if (HANDLE h = GetClipboardData(CF_UNICODETEXT)) {
        if (auto* p = (const wchar_t*)GlobalLock(h)) {
            r = p;
            GlobalUnlock(h);
        }
    }
    CloseClipboard();
    return r;
}

static bool WriteClipboardText(const std::wstring& s, bool priv) {
    if (!OpenClip()) return false;
    EmptyClipboard();
    size_t bytes = (s.size() + 1) * sizeof(wchar_t);
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, bytes);
    bool ok = false;
    if (h) {
        memcpy(GlobalLock(h), s.c_str(), bytes);
        GlobalUnlock(h);
        ok = SetClipboardData(CF_UNICODETEXT, h) != nullptr;
        if (!ok) GlobalFree(h);
    }
    if (priv) MarkClipboardPrivate();
    CloseClipboard();
    return ok;
}

// ---- Keys -------------------------------------------------------------------------------
static void SendKeys(std::initializer_list<WORD> vks) {
    std::vector<INPUT> in;
    auto key = [&](WORD vk, bool up) {
        INPUT i{};
        i.type = INPUT_KEYBOARD;
        i.ki.wVk = vk;
        i.ki.wScan = (WORD)MapVirtualKeyW(vk, MAPVK_VK_TO_VSC);
        i.ki.dwFlags = up ? KEYEVENTF_KEYUP : 0;
        in.push_back(i);
    };
    for (WORD v : vks) key(v, false);
    std::vector<WORD> rev(vks);
    for (auto it = rev.rbegin(); it != rev.rend(); ++it) key(*it, true);
    SendInput((UINT)in.size(), in.data(), sizeof(INPUT));
}

static void WaitModifiersUp(int maxMs) {
    double t0 = NowSeconds();
    while ((NowSeconds() - t0) * 1000 < maxMs) {
        bool any = false;
        for (int vk : {VK_CONTROL, VK_MENU, VK_SHIFT, VK_LWIN, VK_RWIN})
            if (GetAsyncKeyState(vk) & 0x8000) any = true;
        if (!any) return;
        Sleep(10);
    }
}

// Terminals interrupt the running program on Ctrl+C: they copy and paste with Ctrl+Shift+C/V.
static bool IsTerminal(HWND h) {
    wchar_t cls[64] = {};
    GetClassNameW(h, cls, 64);
    return !wcscmp(cls, L"CASCADIA_HOSTING_WINDOW_CLASS") || !wcscmp(cls, L"ConsoleWindowClass") || !wcscmp(cls, L"mintty") ||
           !wcscmp(cls, L"PuTTY") || !wcscmp(cls, L"VirtualConsoleClass");
}

static bool CaretRect(HWND fg, RECT& out) {
    GUITHREADINFO gi{sizeof(gi)};
    if (!GetGUIThreadInfo(GetWindowThreadProcessId(fg, nullptr), &gi) || !gi.hwndCaret) return false;
    RECT r = gi.rcCaret;
    if (r.right <= r.left && r.bottom <= r.top) return false;
    MapWindowPoints(gi.hwndCaret, nullptr, (POINT*)&r, 2);
    if (r.right - r.left < 1) r.right = r.left + 1;
    out = r;
    return true;
}

// Developer (headless test): this hidden text field gets WM_COPY / WM_PASTE instead of key presses.
HWND g_wtDirect = nullptr;

// Background thread: copies the selection of the foreground window and puts the old clipboard
// back. Returns false if the app did not copy anything (no selection).
static bool CopySelection(HWND target, std::wstring& text) {
    if (!g_wtDirect) WaitModifiersUp(1500);
    ClipSave saved = SaveClipboard();
    DWORD seq = GetClipboardSequenceNumber();
    if (g_wtDirect) SendMessageW(g_wtDirect, WM_COPY, 0, 0);
    else if (IsTerminal(target)) SendKeys({VK_CONTROL, VK_SHIFT, 'C'});
    else SendKeys({VK_CONTROL, 'C'});
    for (int i = 0; i < 80 && GetClipboardSequenceNumber() == seq; ++i) Sleep(10);
    if (GetClipboardSequenceNumber() == seq) return false;
    Sleep(40);   // some apps put several formats on the clipboard one after the other
    text = ReadClipboardText();
    RestoreClipboard(saved);
    return true;
}

static std::wstring ToCrLf(const std::wstring& s) {
    std::wstring r;
    r.reserve(s.size() + 16);
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == L'\n' && (i == 0 || s[i - 1] != L'\r')) r += L'\r';
        r += s[i];
    }
    return r;
}

static std::wstring ToLf(const std::wstring& s) {
    std::wstring r;
    r.reserve(s.size());
    for (wchar_t c : s)
        if (c != L'\r') r += c;
    return r;
}

// Background thread: pastes text over the selection of target and restores the clipboard.
static bool PasteText(HWND target, const std::wstring& text) {
    if (g_wtDirect) {
        ClipSave saved = SaveClipboard();
        WriteClipboardText(ToCrLf(text), true);
        DWORD seq = GetClipboardSequenceNumber();
        SendMessageW(g_wtDirect, WM_PASTE, 0, 0);
        if (GetClipboardSequenceNumber() == seq) RestoreClipboard(saved);
        return true;
    }
    for (int i = 0; i < 60; ++i) {
        HWND fg = GetForegroundWindow();
        if (fg == target || (fg && GetAncestor(fg, GA_ROOTOWNER) == GetAncestor(target, GA_ROOTOWNER))) break;
        Sleep(10);
    }
    HWND fg = GetForegroundWindow();
    bool ok = fg && (fg == target || GetAncestor(fg, GA_ROOTOWNER) == GetAncestor(target, GA_ROOTOWNER));
    if (!ok) {   // never type into another window: leave the text on the clipboard instead
        WriteClipboardText(ToCrLf(text), false);
        Log(L"writing tools: target not in front, result left on the clipboard");
        return false;
    }
    WaitModifiersUp(1000);
    ClipSave saved = SaveClipboard();
    WriteClipboardText(ToCrLf(text), true);
    DWORD seq = GetClipboardSequenceNumber();
    if (IsTerminal(target)) SendKeys({VK_CONTROL, VK_SHIFT, 'V'});
    else SendKeys({VK_CONTROL, 'V'});
    Sleep(700);   // apps read the clipboard a moment after Ctrl+V
    if (GetClipboardSequenceNumber() == seq) RestoreClipboard(saved);
    return true;
}

// ---- Actions ----------------------------------------------------------------------------
enum WtAction { WA_PROOFREAD, WA_REWRITE, WA_FRIENDLY, WA_PROFESSIONAL, WA_CONCISE, WA_SUMMARY, WA_KEYPOINTS, WA_LIST, WA_TABLE, WA_CUSTOM };
struct ActionInfo { const wchar_t* de; const wchar_t* en; const wchar_t* id; const wchar_t* prompt; };
static const ActionInfo kActions[] = {
    {L"Korrekturlesen", L"Proofread", L"proofread",
     L"Correct the spelling, grammar and punctuation. Keep the wording, the tone and the line breaks. Change nothing else."},
    {L"Umschreiben", L"Rewrite", L"rewrite", L"Rewrite the text with different words. Keep the meaning, the tone and about the same length."},
    {L"Freundlich", L"Friendly", L"friendly", L"Rewrite the text so it sounds friendly and warm. Keep the meaning."},
    {L"Professionell", L"Professional", L"professional",
     L"Rewrite the text so it sounds professional and polite, like a business email. Keep the meaning. Do not use slang."},
    {L"Prägnant", L"Concise", L"concise", L"Rewrite the text shorter and clearer. Keep all important facts."},
    {L"Zusammenfassung", L"Summary", L"summary", L"Summarize the text in a few sentences."},
    {L"Kernpunkte", L"Key Points", L"keypoints", L"List the key points of the text as short bullet points. Start each line with \"- \"."},
    {L"Liste", L"List", L"list", L"Turn the text into a list. One item per line, each line starts with \"- \"."},
    {L"Tabelle", L"Table", L"table", L"Turn the text into a table in Markdown format with a header row."},
    {L"Eigene Änderung", L"Custom", L"custom", L""},
};
static const wchar_t* kWriterSystem =
    L"You are Quasar, a precise writing assistant inside QuasarOS. You only output the finished text, never explanations.";

// Removes what small models like to add around the answer.
static std::wstring CleanResult(std::wstring s, int action) {
    s = AiTrim(s);
    if (s.rfind(L"```", 0) == 0) {   // code fence around the answer (also around tables)
        size_t nl = s.find(L'\n');
        s = nl == std::wstring::npos ? L"" : s.substr(nl + 1);
        size_t end = s.rfind(L"```");
        if (end != std::wstring::npos) s = s.substr(0, end);
        s = AiTrim(s);
    }
    // "Text:" or "Here is the rewritten text:" on the first line
    size_t nl = s.find(L'\n');
    std::wstring first = ToLower(nl == std::wstring::npos ? s : s.substr(0, nl));
    if (nl != std::wstring::npos && first.size() < 70 && !first.empty() && first.back() == L':' &&
        (first.rfind(L"here", 0) == 0 || first.rfind(L"hier", 0) == 0 || first.rfind(L"text", 0) == 0 || first.rfind(L"sure", 0) == 0))
        s = AiTrim(s.substr(nl + 1));
    if (s.rfind(L"Text:", 0) == 0) s = AiTrim(s.substr(5));
    return s;
}

// ---- The panel --------------------------------------------------------------------------
AiWtDemo g_wtDemo;

class WritingTools : public Layer {
public:
    enum Mode { Menu, Result, Hint };
    Mode mode = Menu;
    bool open = false;
    double openedAt = 0;
    HWND target = nullptr;
    std::wstring source;              // selected text (\n line ends)
    TextField field;
    int hover = -1;                   // 0..8 actions, 100 back, 101 copy, 102 replace
    int action = -1;
    std::wstring custom, result, error;
    bool busy = false;
    float scroll = 0;
    AiRequestPtr req;
    int gen = 0;
    bool anchorBottom = false;
    Spring appear, panelH;
    std::vector<std::pair<int, D2D1_RECT_F>> hits;

    float M() const { return S(40); }
    float PW() const { return S(380); }
    float pad() const { return S(12); }
    float maxPanelH() const { return S(470); }

    void init() {
        create(L"QuasarOS Writing Tools", true);
        appear.stiffness = 700; appear.damping = 48;
        panelH.stiffness = 520; panelH.damping = 46;
        shell.add(this);
    }

    D2D1_RECT_F panelRect() const {
        float hgt = std::max(S(60), panelH.x);
        if (anchorBottom) return D2D1::RectF(M(), h - M() - hgt, M() + PW(), h - M());
        return D2D1::RectF(M(), M(), M() + PW(), M() + hgt);
    }

    float bodyMaxH() const { return S(330); }
    float resultTextH() const {
        std::wstring body = !error.empty() ? error : result;
        if (body.empty()) return S(28);
        return AiTextHeight(body, AiWrapFont(S(14), action == WA_TABLE), PW() - 2 * pad() - S(16)) + S(6);
    }
    float targetHeight() const {
        if (mode == Hint) return S(64);
        if (mode == Menu) return S(12 + 32 + 36 + 10 + 58 + 8 + 3 * 30 + 9 + 4 * 30 + 10);
        float body = std::min(resultTextH(), bodyMaxH());
        return pad() + S(36) + body + S(12) + S(32) + pad();
    }

    void relayout() {
        panelH.target = targetHeight();
        updateRegion();
        invalidate();
    }

    void updateRegion() {
        float hgt = std::max(panelH.x, panelH.target);
        float top = anchorBottom ? h - M() - hgt : M();
        setHitRegion({{RectF(M() - S(4), top - S(4), PW() + S(8), hgt + S(8)), S(24)}});
    }

    void openAt(const std::wstring& text, HWND tgt, RECT anchor, bool hasText) {
        cancelRequest();
        source = ToLf(text);
        target = tgt;
        field.text.clear();
        result.clear();
        error.clear();
        action = -1;
        hover = -1;
        scroll = 0;
        mode = hasText ? Menu : Hint;
        // Next to the text: below the caret if there is room, otherwise above it.
        RECT wa{};
        SystemParametersInfoW(SPI_GETWORKAREA, 0, &wa, 0);
        if (wa.right <= wa.left) wa = g.monitor;
        float maxH = maxPanelH();
        int left = std::clamp((int)anchor.left - Si(24), (int)wa.left + Si(8), (int)(wa.right - Si(8) - PW()));
        int below = anchor.bottom + Si(10);
        anchorBottom = below + maxH > wa.bottom - Si(8) && anchor.top - Si(10) - maxH > wa.top + Si(8);
        if (!anchorBottom) below = std::min(below, (int)(wa.bottom - Si(8) - targetHeight()));
        int lx = left - (int)M();
        int ly = anchorBottom ? (int)(anchor.top - Si(10) - maxH - M()) : (int)(below - M());
        setBounds(lx, ly, (int)(PW() + 2 * M()), (int)(maxH + 2 * M()));
        appear.snap(0);
        appear.target = 1;
        panelH.snap(targetHeight());
        updateRegion();
        open = true;
        openedAt = NowSeconds();
        show(true, true);
        apps::ForceForeground(hwnd);
        if (!g.headless) SetFocus(hwnd);
        SetTimer(hwnd, 1, 530, nullptr);
        if (mode == Hint) SetTimer(hwnd, 2, 2600, nullptr);
        invalidate();
        if (hasText && !g_wtDemo.autoAction.empty()) {
            std::wstring a = g_wtDemo.autoAction;
            for (int i = 0; i <= WA_CUSTOM; ++i)
                if (a == kActions[i].id) run(i);
            if (a.rfind(L"custom:", 0) == 0) run(WA_CUSTOM, a.substr(7));
        }
    }

    void close() {
        if (!open) return;
        open = false;
        cancelRequest();
        KillTimer(hwnd, 1);
        KillTimer(hwnd, 2);
        show(false);
    }

    void cancelRequest() {
        ++gen;
        if (req) AiCancel(req);
        req.reset();
        busy = false;
        GlowSet(this, false);
    }

    void run(int a, const std::wstring& instruction = L"") {
        cancelRequest();
        mode = Result;
        action = a;
        custom = instruction;
        result.clear();
        error.clear();
        scroll = 0;
        hover = -1;
        busy = true;
        std::wstring src = source.size() > 12000 ? source.substr(0, 12000) : source;
        std::wstring lang = AiDetectLanguage(src);
        std::wstring task = a == WA_CUSTOM ? L"Change the text like this: " + instruction + L". Keep everything else the same."
                                           : std::wstring(kActions[a].prompt);
        std::vector<AiMessage> m = {{L"system", kWriterSystem},
                                    {L"user", L"Task: " + task + L"\nLanguage of the answer: " + lang + L"\n\nText:\n" + src}};
        AiChatOptions o;
        o.temperature = a == WA_PROOFREAD ? 0.1f : (a == WA_TABLE || a == WA_LIST || a == WA_KEYPOINTS) ? 0.2f : 0.5f;
        o.maxTokens = std::clamp((int)src.size() / 2 + 200, 300, 3000);
        int my = ++gen;
        GlowSet(this, true);
        Log(L"writing tools: %s (%d chars, %s)", kActions[a].id, (int)src.size(), lang.c_str());
        req = AiChat(m, o,
                     [this, my](const std::wstring& t) {
                         if (my != gen) return;
                         result = CleanResult(t, action);
                         relayout();
                     },
                     [this, my](const std::wstring& t, const std::wstring& err) {
                         if (my != gen) return;
                         busy = false;
                         req.reset();
                         GlowSet(this, false);
                         result = CleanResult(t, action);
                         if (!err.empty()) error = AiFriendlyError(err);
                         else if (result.empty()) error = T(L"Keine Antwort erhalten.", L"No answer.");
                         if (g_aiDryRun) Log(L"writing tools result: %s%s", result.c_str(), error.c_str());   // developer runs only
                         relayout();
                         if (g_wtDemo.autoReplace && error.empty()) SetTimer(hwnd, 3, 400, nullptr);
                     });
        relayout();
    }

    void back() {
        cancelRequest();
        mode = Menu;
        hover = -1;
        relayout();
    }

    void copyResult() {
        if (result.empty() || busy) return;
        WriteClipboardText(ToCrLf(result), false);
        close();
    }

    void replace() {
        if (result.empty() || busy) return;
        std::wstring text = result;
        HWND tgt = target;
        close();
        if (!tgt || !IsWindow(tgt)) {
            Log(L"writing tools: no target window, result copied");
            WriteClipboardText(ToCrLf(text), false);
            if (g_wtDemo.afterReplace) g_wtDemo.afterReplace(false);
            return;
        }
        if (!g_wtDirect) apps::ForceForeground(tgt);
        std::thread([tgt, text] {
            bool ok = PasteText(tgt, text);
            Log(L"writing tools: replace %s", ok ? L"ok" : L"skipped");
            PostToMain([ok] { if (g_wtDemo.afterReplace) g_wtDemo.afterReplace(ok); });
        }).detach();
    }

    // ---- Layer ----
    bool animating() const override { return !appear.settled() || !panelH.settled() || busy; }
    void update(float dt) override {
        appear.step(dt);
        bool was = panelH.settled();
        panelH.step(dt);
        if (!was || !panelH.settled()) updateRegion();
    }

    void glassShapes(std::vector<GlassShape>& out) override {
        GlassShape s;
        s.rect = panelRect();
        s.radius = S(22);
        s.opacity = std::clamp(appear.x, 0.0f, 1.0f);
        s.regular = true;
        s.tintBoost = 0.55f;
        s.blurPx = 9;
        out.push_back(s);
    }

    void glyphFor(ID2D1DeviceContext* dc, int a, float cx, float cy, float sz, const D2D1_COLOR_F& c) {
        auto* b = Brush(dc, c);
        float k = sz / 2, sw = std::max(1.0f, sz * 0.09f);
        auto line = [&](float x0, float y0, float x1, float y1) {
            dc->DrawLine(D2D1::Point2F(cx + x0 * k, cy + y0 * k), D2D1::Point2F(cx + x1 * k, cy + y1 * k), b, sw);
        };
        switch (a) {
        case WA_PROOFREAD:
            dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), k * 0.9f, k * 0.9f), b, sw);
            line(-0.4f, 0.02f, -0.1f, 0.32f);
            line(-0.1f, 0.32f, 0.42f, -0.3f);
            break;
        case WA_REWRITE: {
            ComPtr<ID2D1PathGeometry> p;
            gfx.d2d->CreatePathGeometry(&p);
            ComPtr<ID2D1GeometrySink> s;
            p->Open(&s);
            s->BeginFigure(D2D1::Point2F(cx + k * 0.8f, cy), D2D1_FIGURE_BEGIN_HOLLOW);
            s->AddArc(D2D1::ArcSegment(D2D1::Point2F(cx, cy - k * 0.8f), D2D1::SizeF(k * 0.8f, k * 0.8f), 0,
                                       D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE, D2D1_ARC_SIZE_LARGE));
            s->EndFigure(D2D1_FIGURE_END_OPEN);
            s->Close();
            dc->DrawGeometry(p.Get(), b, sw);
            line(0.0f, -0.8f, -0.32f, -1.05f);
            line(0.0f, -0.8f, -0.3f, -0.52f);
            break;
        }
        case WA_FRIENDLY:
            dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), k * 0.9f, k * 0.9f), b, sw);
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx - k * 0.3f, cy - k * 0.22f), sw, sw), b);
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx + k * 0.3f, cy - k * 0.22f), sw, sw), b);
            line(-0.38f, 0.22f, 0.0f, 0.45f);
            line(0.0f, 0.45f, 0.38f, 0.22f);
            break;
        case WA_PROFESSIONAL:
            dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - k * 0.85f, cy - k * 0.45f, cx + k * 0.85f, cy + k * 0.75f), sw * 1.5f, sw * 1.5f), b, sw);
            dc->DrawRectangle(D2D1::RectF(cx - k * 0.32f, cy - k * 0.8f, cx + k * 0.32f, cy - k * 0.45f), b, sw);
            break;
        case WA_CONCISE:
            line(-0.8f, -0.5f, 0.8f, -0.5f);
            line(-0.8f, 0.0f, 0.4f, 0.0f);
            line(-0.8f, 0.5f, 0.0f, 0.5f);
            break;
        case WA_SUMMARY:
            line(-0.8f, -0.6f, 0.8f, -0.6f);
            line(-0.8f, -0.2f, 0.8f, -0.2f);
            line(-0.8f, 0.2f, 0.8f, 0.2f);
            line(-0.8f, 0.6f, 0.3f, 0.6f);
            break;
        case WA_KEYPOINTS:
        case WA_LIST:
            for (int i = 0; i < 3; ++i) {
                float y = (i - 1) * 0.55f;
                if (a == WA_KEYPOINTS) dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx - k * 0.7f, cy + y * k), sw * 1.2f, sw * 1.2f), b);
                else line(-0.85f, y, -0.55f, y);
                line(-0.35f, y, 0.85f, y);
            }
            break;
        case WA_TABLE:
            dc->DrawRectangle(D2D1::RectF(cx - k * 0.85f, cy - k * 0.7f, cx + k * 0.85f, cy + k * 0.7f), b, sw);
            line(-0.85f, -0.2f, 0.85f, -0.2f);
            line(-0.85f, 0.25f, 0.85f, 0.25f);
            line(-0.1f, -0.7f, -0.1f, 0.7f);
            break;
        default:
            AiDrawSparkle(dc, cx, cy, sz, c);
            break;
        }
    }

    void draw(ID2D1DeviceContext* dc) override {
        hits.clear();
        float a = std::clamp(appear.x, 0.0f, 1.0f);
        D2D1_RECT_F P = panelRect();
        D2D1_COLOR_F label = g.dark ? Rgba(1, 1, 1, 0.92f * a) : Rgba(0, 0, 0, 0.86f * a);
        D2D1_COLOR_F sub = g.dark ? Rgba(1, 1, 1, 0.5f * a) : Rgba(0, 0, 0, 0.45f * a);
        D2D1_COLOR_F fill = g.dark ? Rgba(1, 1, 1, 0.08f * a) : Rgba(0, 0, 0, 0.05f * a);
        D2D1_COLOR_F white = Rgba(1, 1, 1, a);
        dc->PushAxisAlignedClip(P, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        float L = P.left + pad(), R = P.right - pad();
        float y = P.top + pad();
        if (mode == Hint) {
            AiDrawSparkle(dc, L + S(12), (P.top + P.bottom) / 2, S(18), Accent(a));
            DrawText(dc, T(L"Wähle zuerst Text aus, dann Strg+Alt+W.", L"Select some text first, then Ctrl+Alt+W."), Font(S(13)),
                     D2D1::RectF(L + S(30), P.top, R, P.bottom), label, true);
            dc->PopAxisAlignedClip();
            return;
        }
        if (mode == Menu) {
            AiDrawSparkle(dc, L + S(10), y + S(13), S(16), Accent(a));
            DrawText(dc, T(L"Schreibwerkzeuge", L"Writing Tools"), Font(S(13), Weight::Semibold), D2D1::RectF(L + S(26), y, R, y + S(26)), label, true);
            y += S(32);
            // instruction field
            D2D1_RECT_F fr = D2D1::RectF(L, y, R, y + S(36));
            dc->FillRoundedRectangle(D2D1::RoundedRect(fr, S(10), S(10)), Brush(dc, fill));
            D2D1_RECT_F tr = D2D1::RectF(fr.left + S(12), fr.top, fr.right - S(12), fr.bottom);
            auto* f13 = Font(S(13));
            if (field.text.empty()) DrawText(dc, T(L"Beschreibe deine Änderung", L"Describe your change"), f13, tr, sub, true);
            else DrawText(dc, field.text, f13, tr, label, true);
            if (field.caretOn) {
                float tw = field.text.empty() ? 0 : MeasureText(field.text, f13).width;
                float cx = std::min(tr.left + tw + S(1), tr.right);
                dc->FillRectangle(D2D1::RectF(cx, fr.top + S(9), cx + S(1.5f), fr.bottom - S(9)), Brush(dc, Accent(a)));
            }
            y = fr.bottom + S(10);
            // two big buttons
            float tw2 = (R - L - S(8)) / 2;
            for (int i = 0; i < 2; ++i) {
                D2D1_RECT_F t = D2D1::RectF(L + i * (tw2 + S(8)), y, L + i * (tw2 + S(8)) + tw2, y + S(58));
                bool hot = hover == i;
                dc->FillRoundedRectangle(D2D1::RoundedRect(t, S(12), S(12)), Brush(dc, hot ? Accent(a) : fill));
                glyphFor(dc, i, (t.left + t.right) / 2, t.top + S(20), S(16), hot ? white : label);
                DrawText(dc, T(kActions[i].de, kActions[i].en), Font(S(12), Weight::Medium, true), D2D1::RectF(t.left, t.top + S(32), t.right, t.bottom - S(4)),
                         hot ? white : label, true);
                hits.push_back({i, t});
            }
            y += S(58) + S(8);
            for (int i = 2; i <= WA_TABLE; ++i) {
                if (i == WA_SUMMARY) {
                    dc->FillRectangle(D2D1::RectF(L + S(8), y + S(4), R - S(8), y + S(4) + 1),
                                      Brush(dc, g.dark ? Rgba(1, 1, 1, 0.12f * a) : Rgba(0, 0, 0, 0.10f * a)));
                    y += S(9);
                }
                D2D1_RECT_F rr = D2D1::RectF(L, y, R, y + S(30));
                bool hot = hover == i;
                if (hot) dc->FillRoundedRectangle(D2D1::RoundedRect(rr, S(8), S(8)), Brush(dc, Accent(a)));
                glyphFor(dc, i, L + S(16), y + S(15), S(14), hot ? white : label);
                DrawText(dc, T(kActions[i].de, kActions[i].en), f13, D2D1::RectF(L + S(36), y, R - S(8), y + S(30)), hot ? white : label, true);
                hits.push_back({i, rr});
                y += S(30);
            }
            dc->PopAxisAlignedClip();
            return;
        }
        // Result
        D2D1_RECT_F backR = D2D1::RectF(L, y, L + S(28), y + S(28));
        bool hb = hover == 100;
        if (hb) dc->FillRoundedRectangle(D2D1::RoundedRect(backR, S(8), S(8)), Brush(dc, fill));
        {
            float cx = backR.left + S(13), cy = backR.top + S(14);
            auto* b = Brush(dc, label);
            dc->DrawLine(D2D1::Point2F(cx + S(3), cy - S(6)), D2D1::Point2F(cx - S(3), cy), b, S(2));
            dc->DrawLine(D2D1::Point2F(cx - S(3), cy), D2D1::Point2F(cx + S(3), cy + S(6)), b, S(2));
        }
        hits.push_back({100, backR});
        std::wstring title = action == WA_CUSTOM ? custom : std::wstring(T(kActions[action].de, kActions[action].en));
        glyphFor(dc, action, L + S(42), y + S(14), S(14), Accent(a));
        DrawText(dc, title, Font(S(13), Weight::Semibold), D2D1::RectF(L + S(56), y, R, y + S(28)), label, true);
        y += S(36);
        float bodyH = std::min(resultTextH(), bodyMaxH());
        D2D1_RECT_F body = D2D1::RectF(L, y, R, y + bodyH);
        std::wstring text = !error.empty() ? error : result;
        if (text.empty()) {
            AiDrawDots(dc, L + S(8), y + S(14), S(6), sub);
        } else {
            dc->PushAxisAlignedClip(body, D2D1_ANTIALIAS_MODE_ALIASED);
            float th = resultTextH();
            float maxScroll = std::max(0.0f, th - bodyH);
            if (busy) scroll = maxScroll;   // follow the text while it streams in
            scroll = std::clamp(scroll, 0.0f, maxScroll);
            AiDrawWrapped(dc, text, AiWrapFont(S(14), action == WA_TABLE), D2D1::RectF(L + S(8), y - scroll, R - S(8), y - scroll + th + S(4)),
                          error.empty() ? label : sub);
            dc->PopAxisAlignedClip();
        }
        y = body.bottom + S(12);
        // buttons
        bool can = !busy && !result.empty();
        float bw = std::max(S(92), MeasureText(T(L"Ersetzen", L"Replace"), Font(S(13))).width + S(32));
        D2D1_RECT_F repR = D2D1::RectF(R - bw, y, R, y + S(32));
        float cw = std::max(S(80), MeasureText(T(L"Kopieren", L"Copy"), Font(S(13))).width + S(32));
        D2D1_RECT_F copR = D2D1::RectF(repR.left - S(8) - cw, y, repR.left - S(8), y + S(32));
        float dim = can ? 1.0f : 0.4f;
        D2D1_COLOR_F acc = Accent(a * dim);
        if (hover == 102 && can) { acc.r *= 0.9f; acc.g *= 0.9f; acc.b *= 0.9f; }
        dc->FillRoundedRectangle(D2D1::RoundedRect(repR, S(16), S(16)), Brush(dc, acc));
        DrawText(dc, T(L"Ersetzen", L"Replace"), Font(S(13), Weight::Medium, true), repR, Rgba(1, 1, 1, a * dim), true);
        D2D1_COLOR_F cf = fill;
        if (hover == 101 && can) cf.a *= 2.0f;
        dc->FillRoundedRectangle(D2D1::RoundedRect(copR, S(16), S(16)), Brush(dc, cf));
        D2D1_COLOR_F cl = label;
        cl.a *= dim;
        DrawText(dc, T(L"Kopieren", L"Copy"), Font(S(13), Weight::Medium, true), copR, cl, true);
        hits.push_back({101, copR});
        hits.push_back({102, repR});
        if (busy) DrawText(dc, T(L"Quasar schreibt …", L"Quasar is writing…"), Font(S(12)), D2D1::RectF(L + S(4), y, copR.left - S(8), y + S(32)), sub, true);
        dc->PopAxisAlignedClip();
    }

    int hitAt(float mx, float my) const {
        for (auto& [id, r] : hits)
            if (PtIn(r, mx, my)) return id;
        return -1;
    }

    void activate(int id) {
        if (id >= 0 && id <= WA_TABLE) { run(id); return; }
        if (id == 100) back();
        if (id == 101) copyResult();
        if (id == 102) replace();
    }

    void onMouseMove(float mx, float my) override {
        int hv = hitAt(mx, my);
        if (hv != hover) { hover = hv; invalidate(); }
    }
    void onMouseLeave() override {
        if (hover != -1) { hover = -1; invalidate(); }
    }
    void onMouseUp(float mx, float my, int button) override {
        if (button != 0 || !open) return;
        if (!PtIn(panelRect(), mx, my)) { close(); return; }
        int id = hitAt(mx, my);
        if (id >= 0) activate(id);
    }
    void onWheel(float delta) override {
        if (mode != Result) return;
        scroll -= delta * S(48);
        invalidate();
    }
    bool onKey(UINT vk, bool down) override {
        if (!down) return true;
        bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        if (vk == VK_ESCAPE) { close(); return true; }
        if (mode == Hint) { close(); return true; }
        if (mode == Result) {
            if (vk == VK_RETURN) { replace(); return true; }
            if (ctrl && vk == 'C') { copyResult(); return true; }
            if (vk == VK_BACK || (vk == VK_LEFT && (GetKeyState(VK_MENU) & 0x8000))) { back(); return true; }
            return true;
        }
        if (vk == VK_RETURN) {
            std::wstring t = AiTrim(field.text);
            if (!t.empty()) run(WA_CUSTOM, t);
            else if (hover >= 0 && hover <= WA_TABLE) run(hover);
            return true;
        }
        if (vk == VK_DOWN || vk == VK_UP) {
            int n = WA_TABLE + 1;
            hover = hover < 0 || hover > WA_TABLE ? (vk == VK_DOWN ? 0 : n - 1) : (hover + (vk == VK_DOWN ? 1 : n - 1)) % n;
            invalidate();
            return true;
        }
        if (field.onKey(vk)) invalidate();
        return false;
    }
    void onChar(wchar_t c) override {
        if (mode != Menu) return;
        if (field.onChar(c)) invalidate();
    }
    void onActivate(bool active) override {
        if (!active && open && NowSeconds() - openedAt > 0.4) close();
    }
    LRESULT onOtherMessage(UINT msg, WPARAM wp, LPARAM, bool& handled) override {
        if (msg != WM_TIMER) return 0;
        handled = true;
        if (wp == 1) { field.caretOn = !field.caretOn; if (mode == Menu) invalidate(); }
        if (wp == 2) { KillTimer(hwnd, 2); if (mode == Hint) close(); }
        if (wp == 3) { KillTimer(hwnd, 3); replace(); }
        return 0;
    }
};

static WritingTools* g_wt = nullptr;

static WritingTools* Wt() {
    if (!g_wt) { g_wt = new WritingTools(); g_wt->init(); }
    return g_wt;
}

// Opens the panel for text that is already known (developer demo, other modules).
void AiWritingToolsOpenText(const std::wstring& text, HWND target, RECT anchor) {
    Wt()->openAt(text, target, anchor, !AiTrim(text).empty());
}

// Runs an action on the open panel (developer tests): an action id or "custom:<instruction>".
void AiWritingToolsRun(const std::wstring& a) {
    if (!g_wt || !g_wt->open) return;
    for (int i = 0; i <= WA_CUSTOM; ++i)
        if (a == kActions[i].id) { g_wt->run(i); return; }
    if (a.rfind(L"custom:", 0) == 0) g_wt->run(WA_CUSTOM, a.substr(7));
}

bool AiWritingToolsOpen() { return g_wt && g_wt->open; }
void AiWritingToolsClose() { if (g_wt) g_wt->close(); }
bool AiWritingToolsContains(POINT p) {
    if (!g_wt || !g_wt->open) return false;
    D2D1_RECT_F r = g_wt->panelRect();
    return PtIn(r, (float)(p.x - g_wt->x), (float)(p.y - g_wt->y));
}

void AiWritingToolsFor(HWND fg);

void AiWritingTools() {
    if (!AiEnabled()) return;
    if (g_wt && g_wt->open) { g_wt->close(); return; }
    HWND fg = GetForegroundWindow();
    if (!fg || IsOwnWindow(fg)) return;   // QuasarOS's own windows are not supported
    AiWritingToolsFor(fg);
}

// Copies the selection of fg and opens the panel next to it.
void AiWritingToolsFor(HWND fg) {
    AiWarmUp();
    RECT anchor{};
    if (!CaretRect(fg, anchor)) {
        POINT pt;
        GetCursorPos(&pt);
        anchor = RECT{pt.x, pt.y - Si(10), pt.x + 1, pt.y + Si(10)};
    }
    std::thread([fg, anchor] {
        std::wstring text;
        bool copied = CopySelection(fg, text);
        Log(L"writing tools: copied=%d chars=%d", copied, (int)text.size());
        PostToMain([fg, anchor, text] { Wt()->openAt(text, fg, anchor, !AiTrim(text).empty()); });
    }).detach();
}

} // namespace q
