// QuasarOS - update check and installer.
// Asks GitHub for the latest release (at most every 6 hours). When it is newer, a glass card at the
// top right says "There is a new QuasarOS version available". "Update" downloads the release zip,
// checks its SHA-256 against SHA256SUMS.txt, unpacks it and hands over to a copy of QuasarOS.exe
// started with --apply-update, which waits until this process has ended (Windows restored),
// replaces the files and starts the new version.
// "Check Now" in Settings always answers on the same card: "Checking for updates…", then the new
// version, "QuasarOS … is up to date" or "No connection to GitHub".
#include "shell.h"
#include "update.h"
#include <winhttp.h>
#include <bcrypt.h>
#include <thread>
#include <atomic>

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "bcrypt.lib")

namespace q {

const wchar_t* kQuasarVersion = L"3.1.1";

namespace {

const wchar_t* kApiHost = L"api.github.com";
const wchar_t* kApiPath = L"/repos/eronbubi/QuasarOS/releases/latest";
const char* kZipName = "QuasarOS-Windows-x64.zip";

struct Release {
    std::wstring tag, version;   // "v2.0.1", "2.0.1"
    std::string zipUrl, sumsUrl;
};

bool HttpGet(const std::wstring& url, std::string& out, size_t maxBytes = 64u * 1024 * 1024) {
    URL_COMPONENTS uc{sizeof(uc)};
    wchar_t host[256] = {}, path[2048] = {};
    uc.lpszHostName = host; uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path; uc.dwUrlPathLength = 2048;
    wchar_t extra[2048] = {};
    uc.lpszExtraInfo = extra; uc.dwExtraInfoLength = 2048;
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc)) return false;
    std::wstring fullPath = std::wstring(path) + extra;
    // A generic client name: nothing about the user is sent.
    HINTERNET s = WinHttpOpen(L"QuasarOS-Updater", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!s) return false;
    WinHttpSetTimeouts(s, 10000, 10000, 15000, 60000);
    bool ok = false;
    HINTERNET c = WinHttpConnect(s, host, uc.nPort, 0);
    if (c) {
        HINTERNET r = WinHttpOpenRequest(c, L"GET", fullPath.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                         uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
        if (r) {
            const wchar_t* hdr = L"Accept: application/vnd.github+json, application/octet-stream\r\n";
            if (WinHttpSendRequest(r, hdr, (DWORD)-1L, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) && WinHttpReceiveResponse(r, nullptr)) {
                DWORD code = 0, sz = sizeof(code);
                WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &code, &sz, nullptr);
                if (code == 200) {
                    ok = true;
                    for (;;) {
                        DWORD avail = 0;
                        if (!WinHttpQueryDataAvailable(r, &avail)) { ok = false; break; }
                        if (!avail) break;
                        size_t old = out.size();
                        if (old + avail > maxBytes) { ok = false; break; }
                        out.resize(old + avail);
                        DWORD got = 0;
                        if (!WinHttpReadData(r, out.data() + old, avail, &got)) { ok = false; break; }
                        out.resize(old + got);
                    }
                }
            }
            WinHttpCloseHandle(r);
        }
        WinHttpCloseHandle(c);
    }
    WinHttpCloseHandle(s);
    return ok;
}

std::string JsonString(const std::string& json, const std::string& key, size_t from = 0, size_t* at = nullptr) {
    size_t k = json.find("\"" + key + "\"", from);
    if (k == std::string::npos) return "";
    size_t colon = json.find(':', k);
    size_t q1 = json.find('"', colon + 1);
    if (colon == std::string::npos || q1 == std::string::npos) return "";
    size_t q2 = q1 + 1;
    while (q2 < json.size() && json[q2] != '"') q2 += json[q2] == '\\' ? 2 : 1;
    if (at) *at = q2;
    return json.substr(q1 + 1, q2 - q1 - 1);
}

bool FetchLatest(Release& rel) {
    std::string json;
    if (!HttpGet(std::wstring(L"https://") + kApiHost + kApiPath, json, 4u * 1024 * 1024)) return false;
    rel.tag = Utf8ToWide(JsonString(json, "tag_name"));
    if (rel.tag.empty()) return false;
    rel.version = rel.tag[0] == L'v' || rel.tag[0] == L'V' ? rel.tag.substr(1) : rel.tag;
    // Asset download URLs.
    size_t pos = 0;
    for (;;) {
        size_t at = 0;
        std::string u = JsonString(json, "browser_download_url", pos, &at);
        if (u.empty()) break;
        pos = at + 1;
        if (u.size() >= strlen(kZipName) && u.compare(u.size() - strlen(kZipName), std::string::npos, kZipName) == 0) rel.zipUrl = u;
        if (u.find("SHA256SUMS.txt") != std::string::npos) rel.sumsUrl = u;
    }
    return true;
}

// 2.0.10 > 2.0.9
int CompareVersions(const std::wstring& a, const std::wstring& b) {
    int va[4] = {}, vb[4] = {};
    swscanf_s(a.c_str(), L"%d.%d.%d.%d", &va[0], &va[1], &va[2], &va[3]);
    swscanf_s(b.c_str(), L"%d.%d.%d.%d", &vb[0], &vb[1], &vb[2], &vb[3]);
    for (int i = 0; i < 4; ++i)
        if (va[i] != vb[i]) return va[i] < vb[i] ? -1 : 1;
    return 0;
}

std::string Sha256Hex(const std::string& data) {
    BCRYPT_ALG_HANDLE alg = nullptr;
    BCRYPT_HASH_HANDLE h = nullptr;
    unsigned char out[32] = {};
    std::string hex;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, nullptr, 0) == 0) {
        if (BCryptCreateHash(alg, &h, nullptr, 0, nullptr, 0, 0) == 0) {
            BCryptHashData(h, (PUCHAR)data.data(), (ULONG)data.size(), 0);
            BCryptFinishHash(h, out, 32, 0);
            BCryptDestroyHash(h);
            char b[3];
            for (unsigned char c : out) { sprintf_s(b, "%02x", c); hex += b; }
        }
        BCryptCloseAlgorithmProvider(alg, 0);
    }
    return hex;
}

// ---- The card --------------------------------------------------------------------------------
class UpdateCard;
UpdateCard* g_card = nullptr;
UpdateCard* UpdateCardInstance() { return g_card; }

class UpdateCard : public Layer {
public:
    Release rel;
    Spring appear;
    std::wstring status;   // download / install progress or an error
    bool busy = false;
    bool info = false;     // only a message (searching, up to date, no connection): one OK button or none
    bool searching = false;
    std::wstring title;
    int hoverBtn = -1;     // 0 Update (or OK), 1 Later
    D2D1_RECT_F card{}, btnUpdate{}, btnLater{};

    void open(const Release& r) {
        rel = r;
        info = searching = false;
        title = L"QuasarOS " + r.version;
        place();
    }
    // A message instead of an offer; searching shows no button.
    void openInfo(const std::wstring& head, const std::wstring& body, bool search) {
        bool wasOpen = hwnd && visible();
        info = true;
        searching = search;
        title = head;
        if (!wasOpen) place();
        status = body;
        busy = false;
        invalidate();
    }
    void place() {
        if (!hwnd) {
            if (!create(L"QuasarOS Update", false)) return;
            appear.stiffness = 420; appear.damping = 28;
        }
        float W = S(380), H = S(132), m = S(24);
        RECT mon = g.monitor;
        setBounds((int)(mon.right - W - 2 * m - S(4)), (int)(mon.top + S(30)), (int)(W + 2 * m), (int)(H + 2 * m));
        card = D2D1::RectF(m, m, m + W, m + H);
        btnLater = D2D1::RectF(card.right - S(16) - S(96) - S(10) - S(96), card.bottom - S(16) - S(30), card.right - S(16) - S(96) - S(10), card.bottom - S(16));
        btnUpdate = D2D1::RectF(card.right - S(16) - S(96), card.bottom - S(16) - S(30), card.right - S(16), card.bottom - S(16));
        setHitRegion({{card, S(20)}});
        if (std::find(shell.layers.begin(), shell.layers.end(), (Layer*)this) == shell.layers.end()) shell.add(this);
        status.clear();
        busy = false;
        appear.snap(0);
        appear.target = 1;
        show(true);
    }
    void close() { show(false); }

    bool animating() const override { return !appear.settled(); }
    void update(float dt) override { appear.step(dt); }
    float appearScale() const override { return 0.9f + 0.1f * appear.x; }
    D2D1_POINT_2F appearPivot() const override { return D2D1::Point2F(card.right, card.top); }

    void glassShapes(std::vector<GlassShape>& out) override {
        GlassShape s;
        s.rect = card;
        s.radius = S(20);
        s.opacity = std::clamp(appear.x, 0.0f, 1.0f);
        s.regular = true;
        s.tintBoost = 0.30f;
        s.frostScale = 1.3f;
        out.push_back(s);
    }
    void draw(ID2D1DeviceContext* dc) override {
        float a = std::clamp(appear.x, 0.0f, 1.0f);
        D2D1_COLOR_F label = g.dark ? Rgba(1, 1, 1, 0.93f * a) : Rgba(0, 0, 0, 0.88f * a);
        D2D1_COLOR_F sub = g.dark ? Rgba(1, 1, 1, 0.6f * a) : Rgba(0, 0, 0, 0.55f * a);
        float l = card.left + S(18), r = card.right - S(18);
        DrawText(dc, title, Font(S(15), Weight::Semibold), D2D1::RectF(l, card.top + S(14), r, card.top + S(36)), label);
        std::wstring body = status.empty() ? std::wstring(T(L"Eine neue QuasarOS-Version ist verfügbar.", L"There is a new QuasarOS version available.")) : status;
        DrawText(dc, body, Font(S(13)), D2D1::RectF(l, card.top + S(38), r, card.top + S(78)), sub, true);
        auto button = [&](const D2D1_RECT_F& b, const wchar_t* text, bool primary, bool hot) {
            float rad = (b.bottom - b.top) / 2;
            D2D1_COLOR_F fill = primary ? Accent(a * (hot ? 1.0f : 0.92f))
                                        : (g.dark ? Rgba(1, 1, 1, (hot ? 0.22f : 0.14f) * a) : Rgba(0, 0, 0, (hot ? 0.12f : 0.07f) * a));
            dc->FillRoundedRectangle(D2D1::RoundedRect(b, rad, rad), Brush(dc, fill));
            DrawText(dc, text, Font(S(13), Weight::Semibold, true), b, primary ? Rgba(1, 1, 1, a) : label);
        };
        if (info) {
            if (!searching) button(btnUpdate, L"OK", true, hoverBtn == 0);
        } else if (!busy) {
            button(btnLater, T(L"Später", L"Later"), false, hoverBtn == 1);
            button(btnUpdate, T(L"Aktualisieren", L"Update"), true, hoverBtn == 0);
        }
    }
    int btnAt(float x, float y) const {
        auto in = [&](const D2D1_RECT_F& r) { return x >= r.left && x < r.right && y >= r.top && y < r.bottom; };
        if (busy || searching) return -1;
        if (info) return in(btnUpdate) ? 0 : -1;
        if (in(btnUpdate)) return 0;
        if (in(btnLater)) return 1;
        return -1;
    }
    void onMouseMove(float x, float y) override {
        int b = btnAt(x, y);
        if (b != hoverBtn) { hoverBtn = b; invalidate(); }
    }
    void onMouseLeave() override { hoverBtn = -1; invalidate(); }
    void onMouseUp(float x, float y, int button) override {
        if (button != 0) return;
        int b = btnAt(x, y);
        if (info) { if (b == 0) close(); return; }
        if (b == 1) {
            SetSettingI((L"updateSkip." + rel.version).c_str(), 1);   // not shown again for this version
            close();
        }
        if (b == 0) startInstall();
    }

    void setStatus(const std::wstring& s) { status = s; invalidate(); }

    void startInstall() {
        busy = true;
        setStatus(T(L"Wird geladen …", L"Downloading…"));
        Release r = rel;
        std::thread([r] {
            std::wstring err;
            std::wstring dir;
            do {
                if (r.zipUrl.empty()) { err = T(L"Im Release fehlt das Zip.", L"The release has no zip."); break; }
                std::string zip, sums;
                if (!HttpGet(Utf8ToWide(r.zipUrl), zip)) { err = T(L"Download fehlgeschlagen.", L"Download failed."); break; }
                if (r.sumsUrl.empty() || !HttpGet(Utf8ToWide(r.sumsUrl), sums, 64 * 1024)) {
                    err = T(L"Prüfsumme nicht gefunden.", L"Checksum not found.");
                    break;
                }
                std::string hash = Sha256Hex(zip);
                if (hash.empty() || sums.find(hash) == std::string::npos) {
                    err = T(L"Prüfsumme stimmt nicht – Update abgebrochen.", L"Checksum does not match – update cancelled.");
                    break;
                }
                wchar_t tmp[MAX_PATH];
                GetTempPathW(MAX_PATH, tmp);
                dir = std::wstring(tmp) + L"QuasarOS-update-" + r.version;
                SHFILEOPSTRUCTW del{};
                std::wstring dz = dir + L'\0';
                del.wFunc = FO_DELETE; del.pFrom = dz.c_str(); del.fFlags = FOF_NO_UI;
                SHFileOperationW(&del);
                CreateDirectoryW(dir.c_str(), nullptr);
                std::wstring zipPath = dir + L"\\update.zip";
                {
                    HANDLE f = CreateFileW(zipPath.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, 0, nullptr);
                    DWORD wr = 0;
                    bool ok = f != INVALID_HANDLE_VALUE && WriteFile(f, zip.data(), (DWORD)zip.size(), &wr, nullptr) && wr == zip.size();
                    if (f != INVALID_HANDLE_VALUE) CloseHandle(f);
                    if (!ok) { err = T(L"Konnte das Update nicht speichern.", L"Could not save the update."); break; }
                }
                PostToMain([] { if (UpdateCardInstance()) UpdateCardInstance()->setStatus(T(L"Wird installiert …", L"Installing…")); });
                // Unpack with the tar.exe that ships with Windows.
                std::wstring cmd = L"tar.exe -xf \"" + zipPath + L"\" -C \"" + dir + L"\"";
                STARTUPINFOW si{sizeof(si)};
                PROCESS_INFORMATION pi{};
                DWORD exit = 1;
                if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
                    WaitForSingleObject(pi.hProcess, 60000);
                    GetExitCodeProcess(pi.hProcess, &exit);
                    CloseHandle(pi.hThread);
                    CloseHandle(pi.hProcess);
                }
                std::wstring newExe = dir + L"\\QuasarOS\\QuasarOS.exe";
                if (exit != 0 || GetFileAttributesW(newExe.c_str()) == INVALID_FILE_ATTRIBUTES) {
                    err = T(L"Entpacken fehlgeschlagen.", L"Unpacking failed.");
                    break;
                }
            } while (false);
            PostToMain([err, dir] {
                if (!err.empty()) {
                    if (auto* c = UpdateCardInstance()) { c->busy = false; c->setStatus(err); }
                    Log(L"update: %s", err.c_str());
                    return;
                }
                // Hand over to the new QuasarOS.exe, then quit (Windows is restored on the way out).
                std::wstring src = dir + L"\\QuasarOS";
                std::wstring helper = src + L"\\QuasarOS.exe";
                std::wstring args = L"\"" + helper + L"\" --apply-update \"" + src + L"\" \"" + g.exeDir + L"\" " + std::to_wstring(GetCurrentProcessId());
                STARTUPINFOW si{sizeof(si)};
                PROCESS_INFORMATION pi{};
                if (CreateProcessW(nullptr, args.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
                    CloseHandle(pi.hThread);
                    CloseHandle(pi.hProcess);
                    Log(L"update: handing over to %s", helper.c_str());
                    QuitQuasar();
                } else if (auto* c = UpdateCardInstance()) {
                    c->busy = false;
                    c->setStatus(T(L"Installation konnte nicht starten.", L"The installer could not start."));
                }
            });
        }).detach();
    }
};

std::atomic<bool> g_checking{false};
bool g_userWaiting = false;   // "Check Now" was clicked: the next result is shown whatever it is

} // namespace

// Offscreen tests: the card for a made-up newer version.
void HeadlessUpdateInfo(int which) {
    if (!g_card) g_card = new UpdateCard();
    if (which == 0) g_card->openInfo(T(L"Softwareupdate", L"Software Update"), T(L"Nach Updates suchen …", L"Checking for updates…"), true);
    else g_card->openInfo(T(L"Softwareupdate", L"Software Update"), TF(L"QuasarOS %s ist aktuell.", L"QuasarOS %s is up to date.", kQuasarVersion), false);
}

void HeadlessUpdateCard() {
    Release r;
    r.tag = L"v2.6.2";
    r.version = L"2.6.2";
    if (!g_card) g_card = new UpdateCard();
    g_card->open(r);
}

void CheckForUpdates(bool userAsked) {
    if (!userAsked && !SettingI(L"updateCheck", 1)) return;
    if (userAsked) {
        if (g_card && g_card->busy) return;   // an update is being installed
        g_userWaiting = true;
        if (!g_card) g_card = new UpdateCard();
        g_card->openInfo(T(L"Softwareupdate", L"Software Update"), T(L"Nach Updates suchen …", L"Checking for updates…"), true);
    }
    if (g_checking.exchange(true)) return;   // the running check answers
    std::thread([userAsked] {
        Release rel;
        bool ok = FetchLatest(rel);
        g_checking = false;
        PostToMain([ok, rel, userAsked] {
            bool asked = userAsked || g_userWaiting;
            g_userWaiting = false;
            if (!ok) {
                Log(L"update check: no answer");
                if (asked && g_card)
                    g_card->openInfo(T(L"Softwareupdate", L"Software Update"),
                                     T(L"Keine Verbindung zu GitHub. Bitte später erneut versuchen.", L"No connection to GitHub. Please try again later."), false);
                return;
            }
            bool newer = CompareVersions(rel.version, kQuasarVersion) > 0;
            Log(L"update check: latest %s, this %s%s", rel.version.c_str(), kQuasarVersion, asked ? L" (asked)" : L"");
            if (!newer) {
                if (asked && g_card)
                    g_card->openInfo(T(L"Softwareupdate", L"Software Update"), TF(L"QuasarOS %s ist aktuell.", L"QuasarOS %s is up to date.", kQuasarVersion), false);
                return;
            }
            if (!asked && SettingI((L"updateSkip." + rel.version).c_str(), 0)) return;
            if (!g.shellRunning) return;
            if (!g_card) g_card = new UpdateCard();
            g_card->open(rel);
        });
    }).detach();
}

// Runs in the copy of QuasarOS.exe from the downloaded release.
int ApplyUpdate(const std::wstring& src, const std::wstring& dst, DWORD pid) {
    if (HANDLE p = OpenProcess(SYNCHRONIZE, FALSE, pid)) {
        WaitForSingleObject(p, 60000);
        CloseHandle(p);
    }
    // Dateien windows of the old version keep its exe locked: ask them to close.
    EnumWindows([](HWND h, LPARAM) -> BOOL {
        wchar_t cls[64] = {};
        GetClassNameW(h, cls, 64);
        if (!wcscmp(cls, L"QuasarFilesWindow")) PostMessageW(h, WM_CLOSE, 0, 0);
        return TRUE;
    }, 0);
    Sleep(800);
    bool ok = true;
    for (const wchar_t* f : {L"QuasarOS.exe", L"QuasarFiles.exe", L"LICENSE.txt", L"LIESMICH.txt"}) {
        std::wstring from = src + L"\\" + f, to = dst + L"\\" + f;
        if (GetFileAttributesW(from.c_str()) == INVALID_FILE_ATTRIBUTES) continue;
        bool copied = false;
        for (int i = 0; i < 40 && !copied; ++i) {
            copied = CopyFileW(from.c_str(), to.c_str(), FALSE) != 0;
            if (!copied) Sleep(250);
        }
        ok &= copied;
    }
    // The scripts for Quasar Intelligence and the voice (voice\*.ps1, *.py) come with each release.
    {
        std::wstring vsrc = src + L"\\voice", vdst = dst + L"\\voice";
        WIN32_FIND_DATAW fd{};
        HANDLE fh = FindFirstFileW((vsrc + L"\\*").c_str(), &fd);
        if (fh != INVALID_HANDLE_VALUE) {
            CreateDirectoryW(vdst.c_str(), nullptr);
            do {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                std::wstring from = vsrc + L"\\" + fd.cFileName, to = vdst + L"\\" + fd.cFileName;
                bool copied = false;
                for (int i = 0; i < 40 && !copied; ++i) {
                    copied = CopyFileW(from.c_str(), to.c_str(), FALSE) != 0;
                    if (!copied) Sleep(250);
                }
                ok &= copied;
            } while (FindNextFileW(fh, &fd));
            FindClose(fh);
        }
    }
    if (!ok) {
        MessageBoxW(nullptr, T(L"Das Update konnte nicht alle Dateien ersetzen. Bitte QuasarOS schließen und erneut versuchen.",
                               L"The update could not replace all files. Please close QuasarOS and try again."),
                    L"QuasarOS", MB_ICONWARNING | MB_TOPMOST);
    }
    std::wstring exe = L"\"" + dst + L"\\QuasarOS.exe\"";
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    if (CreateProcessW(nullptr, exe.data(), nullptr, nullptr, FALSE, 0, nullptr, dst.c_str(), &si, &pi)) {
        CloseHandle(pi.hThread);
        CloseHandle(pi.hProcess);
    }
    return ok ? 0 : 1;
}

// Small downloads for other parts (weather widget), with the same proxy handling as the updater.
bool WebGet(const std::wstring& url, std::string& out) { return HttpGet(url, out, 1u << 20); }

} // namespace q
