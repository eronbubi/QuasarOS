// QuasarOS - Windows notifications for the Dynamic Island, macOS-style banners at the top
// right and the floating screenshot thumbnail at the bottom right.
//
// Source of notifications: first Windows.UI.Notifications.Management.UserNotificationListener
// (RequestAccessAsync on the UI thread). Without package identity that is refused, then the
// local notification database is read instead: %LOCALAPPDATA%\Microsoft\Windows\Notifications\
// wpndatabase.db, opened READ-ONLY with winsqlite3 (SQLite in WAL mode), polled every 2 s.
// Nothing is ever written to that database.
#include "islandint.h"
#include "shell.h"
#include "markup.h"
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.ApplicationModel.h>
#include <winrt/Windows.UI.Notifications.h>
#include <winrt/Windows.UI.Notifications.Management.h>
#include <winsqlite/winsqlite3.h>
#include <thread>
#include <atomic>
#include <set>

#pragma comment(lib, "winsqlite3.lib")
#pragma comment(lib, "windowsapp.lib")

namespace q::isl {

std::wstring notifySource;
bool notifyForceDb = false;   // --island-demo ...,db: test the database reader
static std::atomic<bool> g_run{false};
static std::atomic<int> g_gen{0};
static bool g_answered = false;

// ---- toast XML ----------------------------------------------------------------------------
static std::wstring Unescape(const std::wstring& s) {
    std::wstring r;
    r.reserve(s.size());
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] != L'&') { r += s[i]; continue; }
        size_t e = s.find(L';', i);
        if (e == std::wstring::npos || e - i > 10) { r += s[i]; continue; }
        std::wstring ent = s.substr(i + 1, e - i - 1);
        if (ent == L"amp") r += L'&';
        else if (ent == L"lt") r += L'<';
        else if (ent == L"gt") r += L'>';
        else if (ent == L"quot") r += L'"';
        else if (ent == L"apos") r += L'\'';
        else if (!ent.empty() && ent[0] == L'#') {
            unsigned long cp = ent.size() > 1 && (ent[1] == L'x' || ent[1] == L'X') ? wcstoul(ent.c_str() + 2, nullptr, 16) : wcstoul(ent.c_str() + 1, nullptr, 10);
            if (cp >= 0x10000) { cp -= 0x10000; r += (wchar_t)(0xD800 + (cp >> 10)); r += (wchar_t)(0xDC00 + (cp & 0x3FF)); }
            else if (cp) r += (wchar_t)cp;
        } else { r += s.substr(i, e - i + 1); }
        i = e;
    }
    return r;
}

static std::wstring Attr(const std::wstring& tag, const wchar_t* name) {
    std::wstring key = std::wstring(name) + L"=\"";
    size_t p = tag.find(key);
    if (p == std::wstring::npos) return L"";
    p += key.size();
    size_t e = tag.find(L'"', p);
    return e == std::wstring::npos ? L"" : Unescape(tag.substr(p, e - p));
}

static std::wstring FileUrlToPath(std::wstring u) {
    if (_wcsnicmp(u.c_str(), L"file:///", 8) != 0) return L"";
    u = u.substr(8);
    std::wstring r;
    for (size_t i = 0; i < u.size(); ++i) {
        if (u[i] == L'%' && i + 2 < u.size()) { r += (wchar_t)wcstoul(u.substr(i + 1, 2).c_str(), nullptr, 16); i += 2; }
        else r += u[i] == L'/' ? L'\\' : u[i];
    }
    return r;
}

static void ParseToast(const std::wstring& xml, std::wstring& title, std::wstring& body, std::wstring& image) {
    std::vector<std::wstring> texts;
    size_t p = 0;
    while ((p = xml.find(L"<text", p)) != std::wstring::npos) {
        wchar_t nx = p + 5 < xml.size() ? xml[p + 5] : 0;
        if (nx != L'>' && nx != L' ' && nx != L'/' && nx != L'\t' && nx != L'\r' && nx != L'\n') { p += 5; continue; }
        size_t gt = xml.find(L'>', p);
        if (gt == std::wstring::npos) break;
        std::wstring tag = xml.substr(p, gt - p);
        if (gt > 0 && xml[gt - 1] == L'/') { p = gt; continue; }
        size_t end = xml.find(L"</text>", gt);
        if (end == std::wstring::npos) break;
        std::wstring inner = Unescape(xml.substr(gt + 1, end - gt - 1));
        bool attribution = Attr(tag, L"placement") == L"attribution";
        size_t a = inner.find_first_not_of(L" \t\r\n"), b = inner.find_last_not_of(L" \t\r\n");
        if (!attribution && a != std::wstring::npos) texts.push_back(inner.substr(a, b - a + 1));
        p = end + 7;
    }
    p = 0;
    while ((p = xml.find(L"<image", p)) != std::wstring::npos) {
        size_t gt = xml.find(L'>', p);
        if (gt == std::wstring::npos) break;
        std::wstring tag = xml.substr(p, gt - p);
        if (Attr(tag, L"placement") == L"appLogoOverride") {
            std::wstring path = FileUrlToPath(Attr(tag, L"src"));
            if (!path.empty() && GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) image = path;
        }
        p = gt;
    }
    title = texts.empty() ? L"" : texts[0];
    body.clear();
    for (size_t i = 1; i < texts.size(); ++i) {
        if (!body.empty()) body += L" ";
        body += texts[i];
    }
    for (auto* s : {&title, &body}) std::replace_if(s->begin(), s->end(), [](wchar_t c) { return c == L'\r' || c == L'\n'; }, L' ');
}

static std::wstring AppName(const std::wstring& aumid) {
    static std::map<std::wstring, std::wstring> cache;
    auto it = cache.find(aumid);
    if (it != cache.end()) return it->second;
    std::wstring name;
    ComPtr<IShellItem> si;
    if (SUCCEEDED(SHCreateItemFromParsingName((L"shell:AppsFolder\\" + aumid).c_str(), nullptr, IID_PPV_ARGS(&si)))) {
        PWSTR dn = nullptr;
        if (SUCCEEDED(si->GetDisplayName(SIGDN_NORMALDISPLAY, &dn)) && dn) { name = dn; CoTaskMemFree(dn); }
    }
    if (name.empty() || name.find(L'!') != std::wstring::npos) {
        name = aumid.substr(aumid.find(L'!') == std::wstring::npos ? 0 : aumid.find(L'!') + 1);
        size_t dot = name.rfind(L'.');
        if (dot != std::wstring::npos && dot + 1 < name.size()) name = name.substr(dot + 1);
    }
    cache[aumid] = name;
    return name;
}

static std::wstring DecodePayload(const uint8_t* b, int n) {
    if (!b || n <= 0) return L"";
    if (n >= 2 && b[0] == 0xFF && b[1] == 0xFE) return std::wstring((const wchar_t*)(b + 2), (n - 2) / 2);
    if (n >= 2 && b[1] == 0 && b[0] == '<') return std::wstring((const wchar_t*)b, n / 2);
    int off = (n >= 3 && b[0] == 0xEF && b[1] == 0xBB && b[2] == 0xBF) ? 3 : 0;
    return Utf8ToWide(std::string((const char*)b + off, n - off));
}

static double FileTimeAge(long long ft) {
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    long long n = ((long long)now.dwHighDateTime << 32) | now.dwLowDateTime;
    return (n - ft) / 1e7;
}

// ---- database reader (worker thread) -------------------------------------------------------
static void DbWorker(int gen) {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    wchar_t buf[MAX_PATH] = {};
    ExpandEnvironmentStringsW(L"%LOCALAPPDATA%\\Microsoft\\Windows\\Notifications\\wpndatabase.db", buf, MAX_PATH);
    std::string path = WideToUtf8(buf);
    sqlite3* db = nullptr;
    long long last = -1;
    bool loggedFail = false;
    const char* kNew =
        "SELECT n.[Order], h.PrimaryId, n.Payload, n.ArrivalTime, "
        "  (SELECT CASE WHEN t.SuppressPopup IN (1, 'TRUE', 'true') THEN 1 ELSE 0 END FROM TransientTable t WHERE t.NotificationId = n.Id LIMIT 1) "
        "FROM Notification n JOIN NotificationHandler h ON h.RecordId = n.HandlerId "
        "WHERE n.[Order] > ?1 AND n.Type = 'toast' ORDER BY n.[Order] LIMIT 25";
    const char* kLatest =
        "SELECT n.[Order], h.PrimaryId, n.Payload, n.ArrivalTime, 0 "
        "FROM Notification n JOIN NotificationHandler h ON h.RecordId = n.HandlerId "
        "WHERE n.Type = 'toast' ORDER BY n.[Order] DESC LIMIT 5";
    while (g_run && gen == g_gen) {
        if (!db) {
            int rc = sqlite3_open_v2(path.c_str(), &db, SQLITE_OPEN_READONLY | SQLITE_OPEN_NOMUTEX | SQLITE_OPEN_PRIVATECACHE, nullptr);
            if (rc != SQLITE_OK) {
                if (!loggedFail) { Log(L"island: notification database open failed (%d)", rc); loggedFail = true; }
                if (db) sqlite3_close(db);
                db = nullptr;
                for (int i = 0; i < 50 && g_run && gen == g_gen; ++i) Sleep(100);
                continue;
            }
            sqlite3_busy_timeout(db, 300);
            Log(L"island: notification database opened read-only");
        }
        bool baseline = last < 0;
        sqlite3_stmt* q = nullptr;
        int rc = sqlite3_prepare_v2(db, baseline ? kLatest : kNew, -1, &q, nullptr);
        if (rc == SQLITE_OK) {
            if (!baseline) sqlite3_bind_int64(q, 1, last);
            std::vector<std::pair<NotifyItem, bool>> found;
            long long maxOrder = std::max(last, 0LL);
            while ((rc = sqlite3_step(q)) == SQLITE_ROW) {
                long long order = sqlite3_column_int64(q, 0);
                maxOrder = std::max(maxOrder, order);
                const unsigned char* aid = sqlite3_column_text(q, 1);
                std::wstring aumid = aid ? Utf8ToWide((const char*)aid) : L"";
                std::wstring xml = DecodePayload((const uint8_t*)sqlite3_column_blob(q, 2), sqlite3_column_bytes(q, 2));
                double age = FileTimeAge(sqlite3_column_int64(q, 3));
                bool suppress = sqlite3_column_int(q, 4) != 0;
                NotifyItem n;
                ParseToast(xml, n.title, n.text, n.icon);
                if (n.title.empty() && n.text.empty()) continue;
                n.aumid = aumid;
                n.app = AppName(aumid);
                if (n.icon.empty() && !aumid.empty()) n.icon = L"shell:AppsFolder\\" + aumid;
                n.at = NowSeconds() - std::max(0.0, age);
                found.push_back({n, !baseline && !suppress && age < 120});
            }
            sqlite3_finalize(q);
            if (rc == SQLITE_DONE) {
                if (baseline) {
                    std::reverse(found.begin(), found.end());   // oldest first, newest ends up in front
                    sqlite3_stmt* m = nullptr;
                    if (sqlite3_prepare_v2(db, "SELECT IFNULL(MAX([Order]), 0) FROM Notification", -1, &m, nullptr) == SQLITE_OK) {
                        if (sqlite3_step(m) == SQLITE_ROW) maxOrder = sqlite3_column_int64(m, 0);
                        sqlite3_finalize(m);
                    }
                }
                last = maxOrder;
                if (baseline) Log(L"island: database baseline %d toast(s), order %lld", (int)found.size(), last);
                if (!found.empty() && !baseline) Log(L"island: %d new notification(s)", (int)found.size());
                if (notifyForceDb)
                    for (auto& f : found)
                        Log(L"island:   %s | title %d chars | text %d chars | icon %s", f.first.app.c_str(), (int)f.first.title.size(),
                            (int)f.first.text.size(), f.first.icon.empty() ? L"-" : (f.first.icon.rfind(L"shell:", 0) == 0 ? L"app" : L"picture"));
                for (auto& [n, popup] : found) {
                    int g0 = gen;
                    PostToMain([n, popup, g0] { if (g0 == g_gen && g_run) OnNotification(n, popup); });
                }
            } else if (rc != SQLITE_BUSY && rc != SQLITE_LOCKED) {
                Log(L"island: notification query failed (%d), reopening", rc);
                sqlite3_close(db);
                db = nullptr;
            }
        } else {
            if (q) sqlite3_finalize(q);
            if (rc != SQLITE_BUSY && rc != SQLITE_LOCKED) {
                Log(L"island: notification prepare failed (%d)", rc);
                sqlite3_close(db);
                db = nullptr;
            }
        }
        for (int i = 0; i < 20 && g_run && gen == g_gen; ++i) Sleep(100);
    }
    if (db) sqlite3_close(db);
    CoUninitialize();
}

// ---- UserNotificationListener (worker thread) -----------------------------------------------
static void StartDb(int gen) {
    notifySource = L"database";
    Log(L"island: notifications from the local database (read-only)");
    std::thread(DbWorker, gen).detach();
}

static void ListenerWorker(int gen) {
    using namespace winrt::Windows::UI::Notifications;
    using namespace winrt::Windows::UI::Notifications::Management;
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    try {
        auto l = UserNotificationListener::Current();
        std::set<uint32_t> seen;
        bool first = true;
        while (g_run && gen == g_gen) {
            auto list = l.GetNotificationsAsync(NotificationKinds::Toast).get();
            std::vector<std::pair<NotifyItem, bool>> found;
            for (auto const& un : list) {
                uint32_t id = un.Id();
                if (!seen.insert(id).second) continue;
                NotifyItem n;
                try {
                    n.aumid = un.AppInfo().AppUserModelId().c_str();
                    n.app = un.AppInfo().DisplayInfo().DisplayName().c_str();
                } catch (...) {}
                auto binding = un.Notification().Visual().GetBinding(KnownNotificationBindings::ToastGeneric());
                if (binding) {
                    auto texts = binding.GetTextElements();
                    for (uint32_t i = 0; i < texts.Size(); ++i) {
                        std::wstring t = texts.GetAt(i).Text().c_str();
                        if (i == 0) n.title = t;
                        else { if (!n.text.empty()) n.text += L" "; n.text += t; }
                    }
                }
                if (!n.aumid.empty()) n.icon = L"shell:AppsFolder\\" + n.aumid;
                double age = std::chrono::duration<double>(winrt::clock::now() - un.CreationTime()).count();
                n.at = NowSeconds() - std::max(0.0, age);
                found.push_back({n, !first && age < 120});
            }
            if (first) Log(L"island: notification listener works (%u toasts)", list.Size());
            if (first && found.size() > 5) found.erase(found.begin(), found.end() - 5);
            for (auto& [n, popup] : found) {
                int g0 = gen;
                PostToMain([n, popup, g0] { if (g0 == g_gen && g_run) OnNotification(n, popup); });
            }
            first = false;
            for (int i = 0; i < 20 && g_run && gen == g_gen; ++i) Sleep(100);
        }
    } catch (winrt::hresult_error const& e) {
        Log(L"island: notification listener failed 0x%08X %s", (unsigned)e.code(), e.message().c_str());
        PostToMain([gen] { if (gen == g_gen && g_run) StartDb(gen); });
    } catch (...) {
        PostToMain([gen] { if (gen == g_gen && g_run) StartDb(gen); });
    }
}

static void ListenerAnswer(int gen, int status) {
    if (gen != g_gen || !g_run || g_answered) return;
    g_answered = true;
    Log(L"island: notification listener access %d", status);
    if (status == 1) {   // Allowed
        notifySource = L"listener";
        std::thread(ListenerWorker, gen).detach();
    } else {
        StartDb(gen);
    }
}

void NotifyStart() {
    if (g_run) return;
    g_run = true;
    int gen = ++g_gen;
    g_answered = false;
    notifySource.clear();
    using namespace winrt::Windows::UI::Notifications::Management;
    using namespace winrt::Windows::Foundation;
    if (notifyForceDb) { g_answered = true; StartDb(gen); return; }
    try {
        auto l = UserNotificationListener::Current();
        auto op = l.RequestAccessAsync();
        op.Completed([gen](IAsyncOperation<UserNotificationListenerAccessStatus> const& o, AsyncStatus s) {
            int r = 0;
            try { if (s == AsyncStatus::Completed) r = (int)o.GetResults(); } catch (...) { r = -1; }
            PostToMain([gen, r] { ListenerAnswer(gen, r); });
        });
        // No answer (e.g. a consent prompt nobody answers): use the database after a while.
        std::thread([gen] {
            Sleep(10000);
            PostToMain([gen] { ListenerAnswer(gen, -2); });
        }).detach();
    } catch (winrt::hresult_error const& e) {
        Log(L"island: UserNotificationListener unavailable 0x%08X", (unsigned)e.code());
        g_answered = true;
        StartDb(gen);
    } catch (...) {
        g_answered = true;
        StartDb(gen);
    }
}

void NotifyStop() {
    g_run = false;
    ++g_gen;
}

// =============================================================================================
// Banners at the top right (glass cards that slide in from the screen edge).
class Banners : public Layer {
public:
    struct B {
        NotifyItem n;
        Spring slide;
        float y = 0, vy = 0, ty = 0;
        double until = 0;
        bool leaving = false;
    };
    std::vector<B> items;   // newest first
    int hot = -1;
    bool shotWas = false;
    void shotHide(bool hide) { if (hide) { shotWas = visible_; visible_ = false; } else visible_ = shotWas; }
    bool hidden = false;
    int press = -1;

    float CW() const { return S(344); }
    float CH() const { return S(70); }
    float Gap() const { return S(8); }
    float Pad() const { return S(22); }

    bool init() {
        if (!create(L"QuasarOS Banners", false)) return false;
        RECT m = g.monitor;
        int W = (int)(CW() + S(14) + Pad()), H = (int)(3 * (CH() + Gap()) + 2 * Pad());
        setBounds(m.right - W, m.top + Si(26) + Si(6) - (int)Pad(), W, H);
        shell.add(this);
        return true;
    }

    D2D1_RECT_F card(const B& b) const {
        float off = (1.0f - std::clamp(b.slide.x, 0.0f, 1.2f)) * (CW() + S(14) + Pad());
        float x0 = Pad() + off, y0 = Pad() + b.y;
        return D2D1::RectF(x0, y0, x0 + CW(), y0 + CH());
    }

    void add(const NotifyItem& n) {
        B b;
        b.n = n;
        b.slide.stiffness = 300; b.slide.damping = 30;
        b.slide.snap(0);
        b.slide.target = 1;
        b.until = NowSeconds() + 5.5;
        items.insert(items.begin(), b);
        int alive = 0;
        for (auto& it : items) {
            if (it.leaving) continue;
            if (++alive > 3) { it.leaving = true; it.slide.target = 0; }
        }
        restack(false);
        if (!hidden) show(true);
        SetTimer(hwnd, 1, 200, nullptr);
        invalidate();
    }

    void restack(bool snap) {
        float yy = 0;
        for (auto& it : items) {
            if (it.leaving) continue;
            it.ty = yy;
            if (snap || it.slide.x < 0.01f) it.y = yy;
            yy += CH() + Gap();
        }
    }

    void settle() {
        for (auto& it : items) { it.slide.snap(it.slide.target); it.y = it.ty; it.vy = 0; }
        invalidate();
    }

    bool animating() const override {
        for (auto& it : items)
            if (!it.slide.settled() || it.y != it.ty) return true;
        return false;
    }

    void update(float dt) override {
        for (auto& it : items) {
            it.slide.step(dt);
            float a = -320.0f * (it.y - it.ty) - 34.0f * it.vy;
            it.vy += a * dt;
            it.y += it.vy * dt;
            if (std::fabs(it.y - it.ty) < 0.3f && std::fabs(it.vy) < 2) { it.y = it.ty; it.vy = 0; }
        }
        size_t before = items.size();
        items.erase(std::remove_if(items.begin(), items.end(), [](const B& b) { return b.leaving && b.slide.x < 0.02f; }), items.end());
        if (items.size() != before) { restack(false); invalidate(); }
        if (items.empty() && visible()) { show(false); KillTimer(hwnd, 1); }
        std::vector<RegionRect> rr;
        for (auto& it : items) {
            D2D1_RECT_F r = card(it);
            rr.push_back({D2D1::RectF(r.left - S(2), r.top - S(2), std::min(r.right + S(2), (float)w), r.bottom + S(2)), S(18)});
        }
        if (rr.empty()) rr.push_back({D2D1::RectF(0, 0, 1, 1), 0});
        setHitRegion(rr);
    }

    void glassShapes(std::vector<GlassShape>& out) override {
        // Cards that move past each other flow together, at rest they are apart.
        float melt = 0;
        for (auto& it : items) melt = std::max({melt, std::fabs(it.y - it.ty) / S(18), (1.0f - it.slide.x) * 2});
        melt = std::clamp(melt, 0.0f, 1.0f) * 1.3f;
        for (auto& it : items) {
            GlassShape s;
            s.rect = card(it);
            s.radius = S(18);
            s.opacity = std::clamp(it.slide.x * 1.4f, 0.0f, 1.0f);
            s.regular = true;
            s.tintBoost = 0.24f;
            s.frostScale = 1.3f;
            s.melt = melt;
            out.push_back(s);
        }
    }

    void draw(ID2D1DeviceContext* dc) override {
        D2D1_COLOR_F text = g.dark ? Rgba(1, 1, 1, 0.95f) : Rgba(0, 0, 0, 0.88f);
        D2D1_COLOR_F sub = g.dark ? Rgba(1, 1, 1, 0.62f) : Rgba(0, 0, 0, 0.58f);
        for (int i = 0; i < (int)items.size(); ++i) {
            auto& it = items[i];
            float a = std::clamp(it.slide.x * 1.4f, 0.0f, 1.0f);
            if (a <= 0.01f) continue;
            D2D1_RECT_F r = card(it);
            D2D1_COLOR_F t = text, s = sub;
            t.a *= a; s.a *= a;
            float ic = S(36);
            D2D1_RECT_F ir = D2D1::RectF(r.left + S(14), (r.top + r.bottom) / 2 - ic / 2, r.left + S(14) + ic, (r.top + r.bottom) / 2 + ic / 2);
            DrawNotifyIcon(dc, it.n.icon, ir, a);
            float tx = ir.right + S(12), tr = r.right - S(14);
            float cy = (r.top + r.bottom) / 2;
            auto line = [&](const std::wstring& str, IDWriteTextFormat* f, float y, D2D1_COLOR_F c, float maxW) {
                DrawText(dc, str, f, D2D1::RectF(tx, y - S(10), tx + maxW, y + S(10)), c, true);
            };
            line(it.n.app, Font(S(11.5f), Weight::Medium), cy - S(17), s, tr - tx - S(56));
            if (i == hot) {
                // close button instead of the time while the pointer is on the card
                float cx = tr - S(8), ccy = cy - S(17);
                dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, ccy), S(8), S(8)), Brush(dc, g.dark ? Rgba(1, 1, 1, 0.18f * a) : Rgba(0, 0, 0, 0.10f * a)));
                GlyphCross(dc, cx, ccy, S(6), s, S(1.4f));
            } else {
                std::wstring ago = Ago(it.n.at);
                float aw = MeasureText(ago, Font(S(11.5f))).width + S(1);
                DrawText(dc, ago, Font(S(11.5f)), D2D1::RectF(tr - aw, cy - S(27), tr, cy - S(7)), s, true);
            }
            line(it.n.title, Font(S(13), Weight::Semibold), cy + S(0.5f), t, tr - tx);
            line(it.n.text, Font(S(12.5f)), cy + S(17), s, tr - tx);
        }
    }

    int cardAt(float mx, float my) const {
        for (int i = 0; i < (int)items.size(); ++i)
            if (!items[i].leaving && PtIn(card(items[i]), mx, my)) return i;
        return -1;
    }
    bool onClose(int i, float mx, float my) const {
        D2D1_RECT_F r = card(items[i]);
        float cy = (r.top + r.bottom) / 2 - S(17), cx = r.right - S(22);
        return std::fabs(mx - cx) < S(11) && std::fabs(my - cy) < S(11);
    }

    void dismiss(int i) {
        if (i < 0 || i >= (int)items.size()) return;
        items[i].leaving = true;
        items[i].slide.target = 0;
        restack(false);
        invalidate();
    }

    void onMouseMove(float mx, float my) override {
        int h = cardAt(mx, my);
        if (h != hot) { hot = h; invalidate(); }
        if (h >= 0) items[h].until = std::max(items[h].until, NowSeconds() + 2.5);
    }
    void onMouseLeave() override { if (hot >= 0) { hot = -1; invalidate(); } }
    void onMouseDown(float mx, float my, int button) override { press = button == 0 ? cardAt(mx, my) : -1; }
    void onMouseUp(float mx, float my, int button) override {
        int i = cardAt(mx, my);
        if (button != 0 || i < 0 || i != press) return;
        press = -1;
        NotifyItem n = items[i].n;
        bool close = onClose(i, mx, my);
        dismiss(i);
        if (close || demo) return;
        if (n.onClick) n.onClick();
        else if (!n.aumid.empty()) apps::Open(L"shell:AppsFolder\\" + n.aumid);
    }

    LRESULT onOtherMessage(UINT msg, WPARAM wp, LPARAM, bool& handled) override {
        if (msg == WM_TIMER && wp == 1) {
            handled = true;
            double now = NowSeconds();
            for (int i = 0; i < (int)items.size(); ++i)
                if (!items[i].leaving && now > items[i].until && i != hot) dismiss(i);
            invalidate();   // "now" -> "1 min ago"
        }
        return 0;
    }
};

// Floating screenshot thumbnail at the bottom right (like macOS).
class Thumb : public Layer {
public:
    std::wstring path;
    ComPtr<ID2D1Bitmap> bmp;
    Spring slide;
    bool shotWas = false;
    void shotHide(bool hide) { if (hide) { shotWas = visible_; visible_ = false; } else visible_ = shotWas; }
    double until = 0;
    bool hovered = false, hidden = false;
    float iw = 0, ih = 0;

    float Pad() const { return S(24); }

    bool init() {
        if (!create(L"QuasarOS Screenshot Thumbnail", false)) return false;
        slide.stiffness = 260; slide.damping = 28;
        shell.add(this);
        return true;
    }

    void showShot(const std::wstring& p) {
        path = p;
        bmp = LoadPicture(gfx.dc.Get(), p, Si(440));
        if (!bmp) return;
        auto sz = bmp->GetSize();
        float maxW = S(220), maxH = S(150);
        float sc = std::min(maxW / sz.width, maxH / sz.height);
        iw = sz.width * sc; ih = sz.height * sc;
        RECT m = g.monitor;
        int W = (int)(iw + Pad() + S(18)), H = (int)(ih + 2 * Pad());
        setBounds(m.right - W, m.bottom - H - Si(18) + (int)Pad(), W, H);
        slide.snap(0);
        slide.target = 1;
        until = NowSeconds() + 5;
        if (!hidden) show(true);
        SetTimer(hwnd, 1, 250, nullptr);
        invalidate();
    }

    D2D1_RECT_F imgRect() const {
        float off = (1.0f - std::clamp(slide.x, 0.0f, 1.2f)) * (iw + Pad() + S(18));
        return D2D1::RectF(Pad() + off, Pad(), Pad() + off + iw, Pad() + ih);
    }

    bool usesGlass() const override { return false; }
    bool animating() const override { return !slide.settled(); }
    void update(float dt) override {
        slide.step(dt);
        if (slide.target == 0 && slide.x < 0.02f && visible()) { show(false); KillTimer(hwnd, 1); }
        D2D1_RECT_F r = imgRect();
        setHitRegion({{D2D1::RectF(r.left - S(2), r.top - S(2), std::min(r.right + S(2), (float)w), r.bottom + S(2)), S(8)}});
    }

    void draw(ID2D1DeviceContext* dc) override {
        if (!bmp) return;
        D2D1_RECT_F r = imgRect();
        float rad = S(8);
        for (int i = 8; i >= 1; --i) {
            float t = i / 8.0f, gr = S(12) * t;
            D2D1_RECT_F s = D2D1::RectF(r.left - gr, r.top - gr + S(4) * t, r.right + gr, r.bottom + gr + S(4) * t);
            dc->FillRoundedRectangle(D2D1::RoundedRect(s, rad + gr, rad + gr), Brush(dc, Rgba(0, 0, 0, 0.035f * (1 - t * 0.8f))));
        }
        ComPtr<ID2D1RoundedRectangleGeometry> clip;
        gfx.d2d->CreateRoundedRectangleGeometry(D2D1::RoundedRect(r, rad, rad), &clip);
        dc->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), clip.Get()), nullptr);
        dc->DrawBitmap(bmp.Get(), r, 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        dc->PopLayer();
        dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.left + 0.5f, r.top + 0.5f, r.right - 0.5f, r.bottom - 0.5f), rad, rad),
                                 Brush(dc, Rgba(1, 1, 1, 0.55f)), 1.0f);
        dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.left - 0.5f, r.top - 0.5f, r.right + 0.5f, r.bottom + 0.5f), rad + 0.5f, rad + 0.5f),
                                 Brush(dc, Rgba(0, 0, 0, 0.22f)), 1.0f);
    }

    void onMouseMove(float, float) override { hovered = true; until = std::max(until, NowSeconds() + 2); }
    void onMouseLeave() override { hovered = false; }
    void onMouseUp(float mx, float my, int button) override {
        if (button != 0 || !PtIn(imgRect(), mx, my)) return;
        slide.target = 0;
        // QuasarOS 3.1: the thumbnail opens Markup, as on a Mac
        if (!demo && !markup::Open(path, true)) ShellExecuteW(nullptr, L"open", path.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }
    LRESULT onOtherMessage(UINT msg, WPARAM wp, LPARAM, bool& handled) override {
        if (msg == WM_TIMER && wp == 1) {
            handled = true;
            if (!hovered && NowSeconds() > until && slide.target > 0) { slide.target = 0; invalidate(); }
        }
        return 0;
    }
};

static Banners* g_banners = nullptr;
static Thumb* g_thumb = nullptr;

void BannerShow(const NotifyItem& n) {
    if (!g_banners) { g_banners = new Banners(); if (!g_banners->init()) { delete g_banners; g_banners = nullptr; return; } }
    g_banners->add(n);
}

void ThumbShow(const std::wstring& p) {
    if (!g_thumb) { g_thumb = new Thumb(); if (!g_thumb->init()) { delete g_thumb; g_thumb = nullptr; return; } }
    g_thumb->showShot(p);
}

void FloatersHide(bool hidden) {
    if (g_banners) {
        g_banners->hidden = hidden;
        if (hidden) g_banners->show(false);
        else if (!g_banners->items.empty()) g_banners->show(true);
    }
    if (g_thumb) {
        g_thumb->hidden = hidden;
        if (hidden) g_thumb->show(false);
        else if (g_thumb->slide.target > 0) g_thumb->show(true);
    }
}

void FloatersClear() {
    if (g_banners) { g_banners->items.clear(); g_banners->show(false); }
    if (g_thumb) { g_thumb->slide.snap(0); g_thumb->show(false); }
}

void FloatersShotHide(bool hide) {
    if (g_banners) g_banners->shotHide(hide);
    if (g_thumb) g_thumb->shotHide(hide);
}

void FloatersSettle() {
    if (g_banners) g_banners->settle();
    if (g_thumb) { g_thumb->slide.snap(g_thumb->slide.target); g_thumb->invalidate(); }
}

} // namespace q::isl
