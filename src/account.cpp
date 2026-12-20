// QuasarOS - QuasarOS Account (3.0).
//
// Sign in with e-mail and password; settings, Dock, glass, widgets, notes, reminders and calendars
// follow you to every PC. End-to-end encrypted, the same scheme as the website (public/qcrypto.js):
//   password -> PBKDF2-SHA256(salt, 600000) -> 64 bytes: [0..32) wraps the data key, [32..64) is the
//   authentication key the server checks (it never sees the password).
//   recovery key -> PBKDF2-SHA256("quasaros-recovery:" + email, 100000) -> the same split.
//   data key: 32 random bytes made at registration; every file is AES-256-GCM with the file name as
//   additional data. Blob: base64(nonce 12 | ciphertext | tag 16).
// The sign-in (e-mail, device token, data key) is kept in account.dat, protected with DPAPI for the
// Windows user. Sync works per file with a three-way merge against the last synced copy
// (data\sync\*.base): ini files key by key, the apps' record files record by record. Device-specific
// settings (AI, voice, first-start flags) never leave the PC.
#include "appwin.h"
#include "account.h"
#include "qapps.h"
#include "net.h"
#include "shell.h"
#include "dock.h"
#include "notes.h"
#include "reminders.h"
#include "calendar.h"
#include "textfield.h"
#include "apps.h"
#include <algorithm>
#include <bcrypt.h>
#include <wincrypt.h>
#include <thread>
#include <mutex>
#include <atomic>
#include <array>
#include <set>
#include <map>
#include <fstream>
#include <sstream>
#include <functional>
#pragma comment(lib, "bcrypt.lib")
#pragma comment(lib, "crypt32.lib")

namespace q {
void ReloadDesktopWidgets();
namespace wk { void ReloadData(); }
}

namespace q::account {

static const wchar_t* kDefaultServer = L"https://quasaros-account.vercel.app";
static const ULONGLONG kIter = 600000;

// ---- small helpers ----------------------------------------------------------------------------
static std::string ToHex(const uint8_t* p, size_t n) {
    static const char* d = "0123456789abcdef";
    std::string s;
    for (size_t i = 0; i < n; ++i) { s += d[p[i] >> 4]; s += d[p[i] & 15]; }
    return s;
}
static std::vector<uint8_t> Unhex(const std::string& s) {
    std::vector<uint8_t> out;
    auto v = [](char c) { return c >= '0' && c <= '9' ? c - '0' : c >= 'a' && c <= 'f' ? c - 'a' + 10 : c >= 'A' && c <= 'F' ? c - 'A' + 10 : -1; };
    for (size_t i = 0; i + 1 < s.size(); i += 2) {
        int a = v(s[i]), b = v(s[i + 1]);
        if (a < 0 || b < 0) return {};
        out.push_back((uint8_t)(a * 16 + b));
    }
    return out;
}
static const char* kB64 = "ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
static std::string B64(const std::string& in) {
    std::string out;
    size_t i = 0;
    for (; i + 2 < in.size(); i += 3) {
        uint32_t n = ((uint8_t)in[i] << 16) | ((uint8_t)in[i + 1] << 8) | (uint8_t)in[i + 2];
        out += kB64[n >> 18]; out += kB64[(n >> 12) & 63]; out += kB64[(n >> 6) & 63]; out += kB64[n & 63];
    }
    if (i + 1 == in.size()) {
        uint32_t n = (uint8_t)in[i] << 16;
        out += kB64[n >> 18]; out += kB64[(n >> 12) & 63]; out += "==";
    } else if (i + 2 == in.size()) {
        uint32_t n = ((uint8_t)in[i] << 16) | ((uint8_t)in[i + 1] << 8);
        out += kB64[n >> 18]; out += kB64[(n >> 12) & 63]; out += kB64[(n >> 6) & 63]; out += '=';
    }
    return out;
}
static bool Unb64(const std::string& in, std::string& out) {
    int map[256];
    for (int& m : map) m = -1;
    for (int i = 0; i < 64; ++i) map[(uint8_t)kB64[i]] = i;
    out.clear();
    uint32_t acc = 0;
    int bits = 0;
    for (char c : in) {
        if (c == '=') break;
        int v = map[(uint8_t)c];
        if (v < 0) return false;
        acc = (acc << 6) | (uint32_t)v;
        bits += 6;
        if (bits >= 8) { bits -= 8; out += (char)((acc >> bits) & 0xFF); }
    }
    return true;
}
static uint64_t Fnv(const std::string& s) {
    uint64_t h = 1469598103934665603ull;
    for (unsigned char c : s) { h ^= c; h *= 1099511628211ull; }
    return h;
}
static std::string HashText(const std::string& s) {
    uint8_t b[8];
    uint64_t h = Fnv(s);
    for (int i = 0; i < 8; ++i) b[i] = (uint8_t)(h >> (56 - 8 * i));
    return ToHex(b, 8);
}
static void Random(uint8_t* p, size_t n) { BCryptGenRandom(nullptr, p, (ULONG)n, BCRYPT_USE_SYSTEM_PREFERRED_RNG); }

static std::string ReadBytes(const std::wstring& path, bool* exists = nullptr) {
    std::ifstream f(path, std::ios::binary);
    if (exists) *exists = (bool)f;
    if (!f) return {};
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}
static bool WriteBytes(const std::wstring& path, const std::string& data) {
    std::wstring tmp = path + L".synctmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f.write(data.data(), (std::streamsize)data.size());
        if (!f) return false;
    }
    return MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
}

// ---- crypto (BCrypt) --------------------------------------------------------------------------
struct Keys { uint8_t kek[32]; std::string authKey; };

static bool Pbkdf2(const std::string& secret, const std::string& salt, ULONGLONG iter, Keys& k) {
    BCRYPT_ALG_HANDLE h = nullptr;
    if (BCryptOpenAlgorithmProvider(&h, BCRYPT_SHA256_ALGORITHM, nullptr, BCRYPT_ALG_HANDLE_HMAC_FLAG) != 0) return false;
    uint8_t out[64];
    NTSTATUS s = BCryptDeriveKeyPBKDF2(h, (PUCHAR)secret.data(), (ULONG)secret.size(), (PUCHAR)salt.data(), (ULONG)salt.size(), iter, out, 64, 0);
    BCryptCloseAlgorithmProvider(h, 0);
    if (s != 0) return false;
    memcpy(k.kek, out, 32);
    k.authKey = ToHex(out + 32, 32);
    SecureZeroMemory(out, sizeof(out));
    return true;
}
static bool PasswordKeys(const std::wstring& pw, const std::string& saltHex, Keys& k) {
    std::vector<uint8_t> salt = Unhex(saltHex);
    if (salt.empty()) return false;
    return Pbkdf2(WideToUtf8(pw), std::string(salt.begin(), salt.end()), kIter, k);
}
static std::wstring NormEmail(const std::wstring& e) {
    std::wstring s = ToLower(e);
    while (!s.empty() && iswspace(s.back())) s.pop_back();
    while (!s.empty() && iswspace(s[0])) s.erase(0, 1);
    return s;
}
static std::string NormRecovery(const std::wstring& code) {
    std::string s;
    for (wchar_t c : code) {
        wchar_t u = towupper(c);
        if ((u >= L'A' && u <= L'Z') || (u >= L'2' && u <= L'7')) s += (char)u;
    }
    return s;
}
static bool RecoveryKeys(const std::wstring& code, const std::wstring& email, Keys& k) {
    return Pbkdf2(NormRecovery(code), "quasaros-recovery:" + WideToUtf8(NormEmail(email)), 100000, k);
}
static std::wstring NewRecoveryCode() {
    static const char* a = "ABCDEFGHIJKLMNOPQRSTUVWXYZ234567";
    uint8_t r[32];
    Random(r, sizeof(r));
    std::wstring s;
    for (int i = 0; i < 32; ++i) {
        if (i && i % 4 == 0) s += L'-';
        s += (wchar_t)a[r[i] & 31];
    }
    return s;
}

static bool Gcm(BCRYPT_ALG_HANDLE& alg, BCRYPT_KEY_HANDLE& key, const uint8_t k[32]) {
    alg = nullptr; key = nullptr;
    if (BCryptOpenAlgorithmProvider(&alg, BCRYPT_AES_ALGORITHM, nullptr, 0) != 0) return false;
    if (BCryptSetProperty(alg, BCRYPT_CHAINING_MODE, (PUCHAR)BCRYPT_CHAIN_MODE_GCM, sizeof(BCRYPT_CHAIN_MODE_GCM), 0) != 0 ||
        BCryptGenerateSymmetricKey(alg, &key, nullptr, 0, (PUCHAR)k, 32, 0) != 0) {
        BCryptCloseAlgorithmProvider(alg, 0);
        return false;
    }
    return true;
}
static std::string Seal(const uint8_t k[32], const std::string& data, const std::string& aad) {
    BCRYPT_ALG_HANDLE alg; BCRYPT_KEY_HANDLE key;
    if (!Gcm(alg, key, k)) return {};
    std::string out(12 + data.size() + 16, '\0');
    uint8_t* o = (uint8_t*)out.data();
    Random(o, 12);
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
    BCRYPT_INIT_AUTH_MODE_INFO(info);
    info.pbNonce = o; info.cbNonce = 12;
    info.pbAuthData = (PUCHAR)aad.data(); info.cbAuthData = (ULONG)aad.size();
    info.pbTag = o + 12 + data.size(); info.cbTag = 16;
    ULONG got = 0;
    uint8_t dummy = 0;
    NTSTATUS s = BCryptEncrypt(key, data.empty() ? &dummy : (PUCHAR)data.data(), (ULONG)data.size(), &info, nullptr, 0,
                               data.empty() ? &dummy : o + 12, (ULONG)data.size(), &got, 0);
    BCryptDestroyKey(key);
    BCryptCloseAlgorithmProvider(alg, 0);
    return s == 0 ? B64(out) : std::string();
}
static bool Open(const uint8_t k[32], const std::string& blob, const std::string& aad, std::string& plain) {
    std::string raw;
    if (!Unb64(blob, raw) || raw.size() < 28) return false;
    BCRYPT_ALG_HANDLE alg; BCRYPT_KEY_HANDLE key;
    if (!Gcm(alg, key, k)) return false;
    size_t n = raw.size() - 28;
    plain.assign(n, '\0');
    uint8_t* r = (uint8_t*)raw.data();
    BCRYPT_AUTHENTICATED_CIPHER_MODE_INFO info;
    BCRYPT_INIT_AUTH_MODE_INFO(info);
    info.pbNonce = r; info.cbNonce = 12;
    info.pbAuthData = (PUCHAR)aad.data(); info.cbAuthData = (ULONG)aad.size();
    info.pbTag = r + 12 + n; info.cbTag = 16;
    ULONG got = 0;
    uint8_t dummy = 0;
    NTSTATUS s = BCryptDecrypt(key, n ? r + 12 : &dummy, (ULONG)n, &info, nullptr, 0, n ? (PUCHAR)plain.data() : &dummy, (ULONG)n, &got, 0);
    BCryptDestroyKey(key);
    BCryptCloseAlgorithmProvider(alg, 0);
    return s == 0;
}

// ---- the signed-in account ----------------------------------------------------------------------
struct Acct {
    std::wstring email;
    std::string token;
    std::array<uint8_t, 32> mk{};
    bool in = false;
};
static Acct g_acct;
static std::mutex g_mx;
static std::wstring g_status;          // shown in the window ("" = fine)
static bool g_statusError = false;
static double g_lastSync = 0;          // store::Now of the last good sync
static std::atomic<bool> g_busy{false};
static std::atomic<bool> g_stop{false};
static bool g_started = false;
static DWORD g_mainTid = 0;
static HWND g_msgWnd = nullptr;
static class AccountApp* g_app = nullptr;

static std::wstring DatPath() { return g.dataDir + L"\\account.dat"; }
static std::wstring SyncDir() { return g.dataDir + L"\\sync"; }
static std::wstring Server() { return SettingS(L"accountServer", kDefaultServer); }

static void SaveAcct() {
    Acct a;
    { std::lock_guard<std::mutex> l(g_mx); a = g_acct; }
    if (!a.in) { DeleteFileW(DatPath().c_str()); return; }
    std::string plain = "QA1\n" + WideToUtf8(a.email) + "\n" + a.token + "\n" + ToHex(a.mk.data(), 32) + "\n";
    DATA_BLOB in{(DWORD)plain.size(), (BYTE*)plain.data()}, out{};
    if (CryptProtectData(&in, L"QuasarOS Account", nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) {
        WriteBytes(DatPath(), std::string((char*)out.pbData, out.cbData));
        LocalFree(out.pbData);
    }
    SecureZeroMemory(plain.data(), plain.size());
}
static void LoadAcct() {
    std::string raw = ReadBytes(DatPath());
    if (raw.empty()) return;
    DATA_BLOB in{(DWORD)raw.size(), (BYTE*)raw.data()}, out{};
    if (!CryptUnprotectData(&in, nullptr, nullptr, nullptr, nullptr, CRYPTPROTECT_UI_FORBIDDEN, &out)) { Log(L"account: account.dat cannot be read"); return; }
    std::string plain((char*)out.pbData, out.cbData);
    SecureZeroMemory(out.pbData, out.cbData);
    LocalFree(out.pbData);
    std::vector<std::string> f;
    std::stringstream ss(plain);
    for (std::string line; std::getline(ss, line);) f.push_back(line);
    SecureZeroMemory(plain.data(), plain.size());
    if (f.size() < 4 || f[0] != "QA1") return;
    std::vector<uint8_t> mk = Unhex(f[3]);
    if (mk.size() != 32) return;
    std::lock_guard<std::mutex> l(g_mx);
    g_acct.email = Utf8ToWide(f[1]);
    g_acct.token = f[2];
    memcpy(g_acct.mk.data(), mk.data(), 32);
    g_acct.in = true;
}

static void SetStatus(const std::wstring& s, bool error) {
    std::lock_guard<std::mutex> l(g_mx);
    g_status = s;
    g_statusError = error;
}

// ---- running code on the shell thread -------------------------------------------------------------
static LRESULT CALLBACK MsgProc(HWND h, UINT m, WPARAM w, LPARAM lp) {
    if (m == WM_APP + 1) { (*(std::function<void()>*)lp)(); return 1; }
    return DefWindowProcW(h, m, w, lp);
}
static void InitMain() {
    if (g_mainTid) return;
    g_mainTid = GetCurrentThreadId();
    if (g.headless) return;
    WNDCLASSW wc{};
    wc.lpfnWndProc = MsgProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"QuasarOSAccountMsg";
    RegisterClassW(&wc);
    g_msgWnd = CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, nullptr);
}
// Files of the apps are only read and written on the shell thread, between the apps' own saves.
static bool OnMain(std::function<void()> fn) {
    if (g_stop) return false;
    if (GetCurrentThreadId() == g_mainTid || !g_msgWnd) { fn(); return true; }
    return SendMessageW(g_msgWnd, WM_APP + 1, 0, (LPARAM)&fn) == 1;
}
static void Redraw();

// ---- what is synced ---------------------------------------------------------------------------
struct SyncFile { const wchar_t* name; int cat; bool ini; };
static const SyncFile kFiles[] = {
    {L"settings.ini", 0, true}, {L"glass.ini", 0, true}, {L"dock.ini", 0, true},
    {L"widgets.ini", 1, true}, {L"widgets-data.ini", 1, true},
    {L"notes.txt", 2, false}, {L"reminders.txt", 3, false}, {L"calendar.txt", 4, false},
};
static const wchar_t* kCatKey[5] = {L"syncSettings", L"syncWidgets", L"syncNotes", L"syncReminders", L"syncCalendar"};
static bool CatOn(int c) { return SettingI(kCatKey[c], 1) != 0; }

// Settings that belong to this PC: what is installed, first-start flags, the sync itself.
static bool DeviceKey(const std::wstring& k) {
    static const wchar_t* prefix[] = {L"ai", L"voice", L"piper", L"account", L"sync", L"seen"};
    for (auto* p : prefix) if (k.rfind(p, 0) == 0) return true;
    static const wchar_t* exact[] = {L"dark", L"setupDone", L"remMigrated", L"wallpaperSlotTest", L"calAlerts", L"standbyPage",
                                     L"captureVisible", L"filesRedirect", L"updateCheck"};
    for (auto* e : exact) if (k == e) return true;
    return false;
}

using Map = std::map<std::wstring, std::wstring>;
static Map ParseIni(const std::string& bytes) {
    Map m;
    std::wstringstream ws(Utf8ToWide(bytes));
    std::wstring line;
    while (std::getline(ws, line)) {
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        if (line.empty() || line[0] == L'#' || line[0] == L';') continue;
        size_t eq = line.find(L'=');
        if (eq == std::wstring::npos) continue;
        m[line.substr(0, eq)] = line.substr(eq + 1);
    }
    return m;
}
static std::string IniText(const Map& m) {   // the same as KeyFile::save
    std::wstring t;
    for (auto& [k, v] : m) t += k + L"=" + v + L"\n";
    return WideToUtf8(t);
}
struct Records { std::vector<std::wstring> order; Map lines; };
static Records ParseRecords(const std::string& bytes) {
    Records r;
    std::wstringstream ws(Utf8ToWide(bytes));
    std::wstring line;
    while (std::getline(ws, line)) {
        if (!line.empty() && line.back() == L'\r') line.pop_back();
        if (line.empty()) continue;
        size_t a = line.find(L'\t');
        size_t b = a == std::wstring::npos ? a : line.find(L'\t', a + 1);
        std::wstring key = a == std::wstring::npos ? line : line.substr(0, b);
        if (!r.lines.count(key)) r.order.push_back(key);
        r.lines[key] = line;
    }
    return r;
}

// Three-way merge. Without a base (the first sync of this PC) the account wins where both differ,
// and nothing that exists on only one side is lost.
static Map Merge3(const Map& base, const Map& local, const Map& remote, bool haveBase) {
    std::set<std::wstring> keys;
    for (auto& m : {&base, &local, &remote}) for (auto& kv : *m) keys.insert(kv.first);
    Map out;
    auto get = [](const Map& m, const std::wstring& k) -> const std::wstring* { auto it = m.find(k); return it == m.end() ? nullptr : &it->second; };
    auto same = [](const std::wstring* a, const std::wstring* b) { return (!a && !b) || (a && b && *a == *b); };
    for (auto& k : keys) {
        const std::wstring *l = get(local, k), *r = get(remote, k), *b = get(base, k);
        const std::wstring* win;
        if (same(l, r)) win = l;
        else if (!haveBase) win = r ? r : l;
        else if (same(l, b)) win = r;          // only the account changed it
        else if (same(r, b)) win = l;          // only this PC changed it
        else win = !l ? r : !r ? l : l;        // both: a change beats a deletion, else this PC
        if (win) out[k] = *win;
    }
    return out;
}

// The text of a file as it is synced (device settings left out), canonical so that equal content
// compares equal.
static std::string SyncText(const SyncFile& f, const std::string& bytes) {
    if (f.ini) {
        Map m = ParseIni(bytes);
        if (std::wstring(f.name) == L"settings.ini")
            for (auto it = m.begin(); it != m.end();) it = DeviceKey(it->first) ? m.erase(it) : std::next(it);
        return IniText(m);
    }
    Records r = ParseRecords(bytes);
    std::wstring t;
    for (auto& k : r.order) t += r.lines[k] + L"\n";
    return WideToUtf8(t);
}
// Order does not count when comparing record files (each PC keeps its own order of new records),
// so two PCs never send the same content back and forth.
static std::string Canon(const SyncFile& f, const std::string& text) {
    if (f.ini) return text;
    std::vector<std::string> lines;
    std::stringstream ss(text);
    for (std::string l; std::getline(ss, l);) if (!l.empty()) lines.push_back(l);
    std::sort(lines.begin(), lines.end());
    std::string out;
    for (auto& l : lines) out += l + "\n";
    return out;
}
static std::string MergeText(const SyncFile& f, const std::string& base, const std::string& local, const std::string& remote, bool haveBase) {
    if (f.ini) return IniText(Merge3(ParseIni(base), ParseIni(local), ParseIni(remote), haveBase));
    Records b = ParseRecords(base), l = ParseRecords(local), r = ParseRecords(remote);
    Map m = Merge3(b.lines, l.lines, r.lines, haveBase);
    std::wstring t;
    std::set<std::wstring> done;
    for (auto* order : {&l.order, &r.order})
        for (auto& k : *order) {
            auto it = m.find(k);
            if (it == m.end() || done.count(k)) continue;
            done.insert(k);
            t += it->second + L"\n";
        }
    return WideToUtf8(t);
}

// The local file with the synced text put in (settings keep this PC's own keys).
static std::string LocalWith(const SyncFile& f, const std::string& oldLocal, const std::string& synced) {
    if (std::wstring(f.name) != L"settings.ini") return synced;
    Map m = ParseIni(synced);
    for (auto& [k, v] : ParseIni(oldLocal)) if (DeviceKey(k)) m[k] = v;
    return IniText(m);
}

// After a file came from the account: the running parts of QuasarOS pick it up.
static void Reload(const SyncFile& f, const std::string& oldLocal, const std::string& now) {
    std::wstring n = f.name;
    if (n == L"settings.ini") {
        Map a = ParseIni(oldLocal), b = ParseIni(now);
        std::set<std::wstring> keys;
        for (auto& kv : a) keys.insert(kv.first);
        for (auto& kv : b) keys.insert(kv.first);
        for (auto& k : keys) {
            auto ia = a.find(k), ib = b.find(k);
            if (ia != a.end() && ib != b.end() && ia->second == ib->second) continue;
            if (g.headless) continue;
            if (k == L"language") SetLanguage(LangFromCode(ib != b.end() ? ib->second : L"en"));
            ApplySettingChange(k);
        }
        if (!g.headless) {
            ClearIconCache();
            for (Layer* l : shell.layers) l->invalidate();
        }
    } else if (n == L"dock.ini") { if (dock && !g.headless) dock->reloadPins(); }
    else if (n == L"widgets.ini") { if (!g.headless) ReloadDesktopWidgets(); }
    else if (n == L"widgets-data.ini") { if (!g.headless) wk::ReloadData(); }
    else if (n == L"notes.txt") notes::Reload();
    else if (n == L"reminders.txt") reminders::Reload();
    else if (n == L"calendar.txt") calendar::Reload();
    // glass.ini: the shell reloads it by itself when the file time changes
}

// ---- talking to the server --------------------------------------------------------------------
static net::Response Call(const std::wstring& method, const std::wstring& path, const std::string& body, const std::string& token) {
    std::wstring h = L"Content-Type: application/json\r\n";
    if (!token.empty()) h += L"Authorization: Bearer " + Utf8ToWide(token) + L"\r\n";
    return net::Request(method, Server() + path, body, h, 8u * 1024 * 1024);
}
static std::wstring NetError(const net::Response& r) {
    if (r.status == 0) return T(L"Keine Verbindung zum Server.", L"No connection to the server.");
    if (r.status == 429) return T(L"Zu viele Versuche. Bitte später noch einmal.", L"Too many attempts. Please try again later.");
    if (r.status == 401) return T(L"E-Mail oder Passwort stimmt nicht.", L"Email or password is wrong.");
    if (r.status == 409) return T(L"Für diese E-Mail gibt es schon einen Account.", L"There is already an account for this email.");
    if (r.status == 413) return T(L"Der Speicher des Accounts ist voll (25 MB).", L"The account's storage is full (25 MB).");
    return TF(L"Der Server meldet einen Fehler (%s).", L"The server reports an error (%s).", std::to_wstring(r.status));
}
static std::wstring DeviceName() {
    wchar_t n[64] = L"";
    DWORD len = 64;
    GetComputerNameW(n, &len);
    return n[0] ? n : L"PC";
}

static void SignedOutRemotely() {
    {
        std::lock_guard<std::mutex> l(g_mx);
        g_acct.token.clear();
        g_acct.in = false;
    }
    SaveAcct();
    SetStatus(T(L"Dieser PC wurde abgemeldet. Bitte melde dich wieder an.", L"This PC was signed out. Please sign in again."), true);
    Log(L"account: the server no longer accepts this PC's sign-in");
}

// ---- sync ---------------------------------------------------------------------------------------
static std::wstring BasePath(const SyncFile& f) { return SyncDir() + L"\\" + f.name + L".base"; }
static KeyFile LoadState() { KeyFile k; k.load(SyncDir() + L"\\state.ini"); return k; }
static void SaveState(const KeyFile& k) { CreateDirectoryW(SyncDir().c_str(), nullptr); k.save(SyncDir() + L"\\state.ini"); }

static void WipeSyncState() {
    for (auto& f : kFiles) DeleteFileW(BasePath(f).c_str());
    DeleteFileW((SyncDir() + L"\\state.ini").c_str());
}

// One file. Returns false when the sync has to stop (signed out, no connection).
static bool SyncFileOnce(const SyncFile& f, int remoteVer, const Acct& a, KeyFile& st) {
    std::string name = WideToUtf8(f.name);
    std::wstring path = g.dataDir + L"\\" + f.name;
    int knownVer = st.geti(std::wstring(L"ver.") + f.name, 0);
    bool haveBase = false;
    std::string base = ReadBytes(BasePath(f), &haveBase);
    std::string local;
    bool localExists = false;
    if (!OnMain([&] { local = ReadBytes(path, &localExists); })) return false;
    std::string localSync = SyncText(f, local);
    bool localChanged = !haveBase || Utf8ToWide(HashText(Canon(f, localSync))) != st.get(std::wstring(L"hash.") + f.name, L"");
    bool remoteChanged = remoteVer != knownVer;
    if (!localChanged && !remoteChanged) return true;
    if (remoteVer == 0 && !localExists) return true;   // nothing anywhere

    std::string remote = haveBase ? base : std::string();
    int ver = remoteVer;
    if (remoteVer > 0 && (remoteChanged || !haveBase)) {
        net::Response r = Call(L"GET", L"/api/items?name=" + std::wstring(f.name), "", a.token);
        if (r.status == 401) { SignedOutRemotely(); return false; }
        if (r.status != 200) { SetStatus(NetError(r), true); return false; }
        if (!Open(a.mk.data(), net::JsonGet(r.body, "blob"), name, remote)) {
            Log(L"account: %s cannot be decrypted, left alone", f.name);
            return true;
        }
        ver = (int)net::JsonNum(r.body, "version", remoteVer);
        remote = SyncText(f, remote);
    }
    bool remoteExists = ver > 0;

    for (int attempt = 0; attempt < 4; ++attempt) {
        std::string merged;
        bool wrote = false;
        if (!OnMain([&] {
                std::string now = ReadBytes(path);   // again: an app may have saved meanwhile
                std::string nowSync = SyncText(f, now);
                merged = remoteExists ? MergeText(f, haveBase ? SyncText(f, base) : std::string(), nowSync, remote, haveBase) : nowSync;
                if (Canon(f, merged) != Canon(f, nowSync)) {
                    std::string full = LocalWith(f, now, merged);
                    if (WriteBytes(path, full)) { Reload(f, now, full); wrote = true; }
                }
            })) return false;
        if (wrote) Log(L"account: %s updated from the account", f.name);
        if (remoteExists && Canon(f, merged) == Canon(f, remote)) {
            knownVer = ver;
        } else {
            std::string blob = Seal(a.mk.data(), merged, name);
            if (blob.empty()) return false;
            std::string body = "{\"name\":\"" + name + "\",\"blob\":\"" + blob + "\",\"base\":" + std::to_string(remoteExists ? ver : 0) + "}";
            net::Response r = Call(L"PUT", L"/api/items", body, a.token);
            if (r.status == 401) { SignedOutRemotely(); return false; }
            if (r.status == 409) {
                // another PC was faster: merge its version in and try again
                std::string plain;
                ver = (int)net::JsonNum(r.body, "version", 0);
                remoteExists = ver > 0;
                if (remoteExists && Open(a.mk.data(), net::JsonGet(r.body, "blob"), name, plain)) remote = SyncText(f, plain);
                continue;
            }
            if (r.status != 200) { SetStatus(NetError(r), true); return false; }
            knownVer = (int)net::JsonNum(r.body, "version", ver + 1);
            Log(L"account: %s uploaded (version %d)", f.name, knownVer);
        }
        CreateDirectoryW(SyncDir().c_str(), nullptr);
        WriteBytes(BasePath(f), merged);
        st.seti(std::wstring(L"ver.") + f.name, knownVer);
        st.set(std::wstring(L"hash.") + f.name, Utf8ToWide(HashText(Canon(f, merged))));
        SaveState(st);
        return true;
    }
    return true;
}

static void SyncNow() {
    Acct a;
    { std::lock_guard<std::mutex> l(g_mx); a = g_acct; }
    if (!a.in) return;
    SetStatus(T(L"Wird synchronisiert …", L"Syncing…"), false);
    OnMain([] { Redraw(); });
    net::Response r = Call(L"GET", L"/api/items", "", a.token);
    if (r.status == 401) { SignedOutRemotely(); OnMain([] { Redraw(); }); return; }
    if (r.status != 200) { SetStatus(NetError(r), true); OnMain([] { Redraw(); }); return; }
    std::map<std::wstring, int> remote;
    for (auto& o : net::JsonArrayObjects(r.body, "items")) remote[Utf8ToWide(net::JsonGet(o, "name"))] = (int)net::JsonNum(o, "version", 0);
    KeyFile st = LoadState();
    if (st.get(L"email", L"") != a.email) {
        WipeSyncState();
        st = KeyFile();
        st.set(L"email", a.email);
        SaveState(st);
    }
    bool ok = true;
    for (auto& f : kFiles) {
        if (g_stop) return;
        if (!CatOn(f.cat)) continue;
        if (!SyncFileOnce(f, remote.count(f.name) ? remote[f.name] : 0, a, st)) { ok = false; break; }
    }
    if (ok) {
        std::lock_guard<std::mutex> l(g_mx);
        g_lastSync = store::Now();
        g_status.clear();
        g_statusError = false;
    }
    OnMain([] { Redraw(); });
}

static void SyncAsync() {
    if (g_busy.exchange(true)) return;
    if (g.headless) { SyncNow(); g_busy = false; return; }
    std::thread([] { SyncNow(); g_busy = false; }).detach();
}

// ---- sign in, create, sign out --------------------------------------------------------------------
// Runs on a worker (the key derivation takes a moment); the result comes back on the shell thread.
static bool DoSignIn(const std::wstring& emailIn, const std::wstring& pw, std::wstring& err) {
    std::wstring email = NormEmail(emailIn);
    std::string e8 = net::JsonEscape(WideToUtf8(email));
    net::Response pre = Call(L"POST", L"/api/auth", "{\"action\":\"prelogin\",\"email\":\"" + e8 + "\"}", "");
    if (pre.status != 200) { err = pre.status == 400 ? T(L"Die E-Mail-Adresse ist ungültig.", L"The email address is not valid.") : NetError(pre); return false; }
    Keys k;
    if (!PasswordKeys(pw, net::JsonGet(pre.body, "salt"), k)) { err = L"PBKDF2"; return false; }
    net::Response r = Call(L"POST", L"/api/auth", "{\"action\":\"login\",\"email\":\"" + e8 + "\",\"authKey\":\"" + k.authKey +
                                                    "\",\"device\":\"" + net::JsonEscape(WideToUtf8(DeviceName())) + "\"}", "");
    if (r.status != 200) {
        err = r.status == 429 && r.body.find("locked") != std::string::npos ? T(L"Zu viele Versuche. Bitte in 15 Minuten noch einmal.", L"Too many attempts. Please try again in 15 minutes.") : NetError(r);
        return false;
    }
    std::string mk;
    if (!Open(k.kek, net::JsonGet(r.body, "wrappedPw"), "quasaros-mk", mk) || mk.size() != 32) { err = T(L"Der Schlüssel des Accounts lässt sich nicht öffnen.", L"The account key cannot be opened."); return false; }
    {
        std::lock_guard<std::mutex> l(g_mx);
        g_acct.email = email;
        g_acct.token = net::JsonGet(r.body, "token");
        memcpy(g_acct.mk.data(), mk.data(), 32);
        g_acct.in = true;
        g_status.clear();
        g_statusError = false;
    }
    SecureZeroMemory(mk.data(), mk.size());
    SecureZeroMemory(k.kek, 32);
    return true;
}

static bool DoRegister(const std::wstring& emailIn, const std::wstring& pw, std::wstring& code, std::wstring& err) {
    std::wstring email = NormEmail(emailIn);
    uint8_t salt[16], mk[32];
    Random(salt, 16);
    Random(mk, 32);
    std::string saltHex = ToHex(salt, 16);
    code = NewRecoveryCode();
    Keys pk, rk;
    if (!PasswordKeys(pw, saltHex, pk) || !RecoveryKeys(code, email, rk)) { err = L"PBKDF2"; return false; }
    std::string mks((char*)mk, 32);
    std::string wp = Seal(pk.kek, mks, "quasaros-mk"), wr = Seal(rk.kek, mks, "quasaros-mk");
    std::string body = "{\"action\":\"register\",\"email\":\"" + net::JsonEscape(WideToUtf8(email)) + "\",\"salt\":\"" + saltHex +
                       "\",\"authKey\":\"" + pk.authKey + "\",\"recAuth\":\"" + rk.authKey + "\",\"wrappedPw\":\"" + wp +
                       "\",\"wrappedRec\":\"" + wr + "\",\"device\":\"" + net::JsonEscape(WideToUtf8(DeviceName())) + "\"}";
    net::Response r = Call(L"POST", L"/api/auth", body, "");
    if (r.status != 200) { err = r.status == 400 ? T(L"Die E-Mail-Adresse ist ungültig.", L"The email address is not valid.") : NetError(r); return false; }
    {
        std::lock_guard<std::mutex> l(g_mx);
        g_acct.email = email;
        g_acct.token = net::JsonGet(r.body, "token");
        memcpy(g_acct.mk.data(), mk, 32);
        g_acct.in = true;
        g_status.clear();
        g_statusError = false;
    }
    SecureZeroMemory(mk, 32);
    SecureZeroMemory(mks.data(), 32);
    return true;
}

static void SignOut() {
    Acct a;
    { std::lock_guard<std::mutex> l(g_mx); a = g_acct; g_acct = Acct(); g_status.clear(); g_statusError = false; g_lastSync = 0; }
    if (!a.token.empty()) {
        std::string tok = a.token;
        auto go = [tok] { Call(L"POST", L"/api/auth", "{\"action\":\"logout\"}", tok); };
        if (g.headless) go(); else std::thread(go).detach();
    }
    SaveAcct();
    WipeSyncState();
    Log(L"account: signed out");
}

// ---- the window ----------------------------------------------------------------------------------
static void DrawSwitch(ID2D1DeviceContext* dc, const D2D1_RECT_F& sw, bool on, bool enabled) {
    AppPal p = Pal();
    float a = enabled ? 1.0f : 0.45f;
    D2D1_COLOR_F track = on ? Hex(0x34C759) : p.field;
    track.a *= a;
    dc->FillRoundedRectangle(D2D1::RoundedRect(sw, (sw.bottom - sw.top) / 2, (sw.bottom - sw.top) / 2), Brush(dc, track));
    float r = (sw.bottom - sw.top) / 2 - S(2);
    float kx = on ? sw.right - r - S(2) : sw.left + r + S(2);
    dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(kx, (sw.top + sw.bottom) / 2), r, r), Brush(dc, Rgba(1, 1, 1, a)));
}

static void Wrapped(ID2D1DeviceContext* dc, const std::wstring& s, float px, D2D1_RECT_F r, D2D1_COLOR_F c, bool center) {
    ComPtr<IDWriteTextLayout> lay;
    gfx.dw->CreateTextLayout(s.c_str(), (UINT32)s.size(), EditFont(px, true), r.right - r.left, r.bottom - r.top, &lay);
    if (!lay) return;
    if (center) lay->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    dc->DrawTextLayout(D2D1::Point2F(r.left, r.top), lay.Get(), Brush(dc, c));
}

class AccountApp : public AppWindow {
public:
    int mode = 0;                     // signed out: 0 sign in, 1 create
    TextEdit fEmail, fPw, fPw2;
    std::wstring err;
    std::atomic<bool> working{false};
    std::wstring recCode;             // shown once after creating the account
    bool recConfirmed = false;
    bool fakeIn = false;              // headless pictures
    std::wstring fakeEmail;
    D2D1_RECT_F seg{}, mainBtn{}, forgot{}, syncBtn{}, webBtn{}, outBtn{}, copyBtn{}, doneBtn{}, confirmBox{};
    D2D1_RECT_F rows[5]{};

    AccountApp() {
        key = L"quasaros.account";
        contentW = 540;
        contentH = 645;
        fEmail.multiline = fPw.multiline = fPw2.multiline = false;
        fPw.password = fPw2.password = true;
    }
    std::wstring windowTitle() const override { return T(L"QuasarOS-Account", L"QuasarOS Account"); }
    void opened() override {
        err.clear();
        if (!signedIn()) focus(&fEmail);
    }
    void tick() override { if (working || g_busy) invalidate(); }

    bool signedIn() const {
        if (fakeIn) return true;
        std::lock_guard<std::mutex> l(g_mx);
        return g_acct.in;
    }

    void drawBody(ID2D1DeviceContext* dc, const D2D1_RECT_F& b) override {
        AppPal p = Pal();
        float cx = (b.left + b.right) / 2;
        float y = b.top + S(26);
        qapps::DrawIcon(dc, L"account", RectF(cx - S(34), y, S(68), S(68)));
        y += S(80);
        if (!signedIn()) {
            DrawText(dc, T(L"QuasarOS-Account", L"QuasarOS Account"), Font(S(20), Weight::Bold, true), D2D1::RectF(b.left, y, b.right, y + S(28)), p.text, true);
            y += S(32);
            Wrapped(dc, T(L"Einstellungen, Dock, Widgets, Notizen, Erinnerungen und Kalender auf allen deinen PCs. Ende-zu-Ende verschlüsselt: nur deine PCs können die Daten lesen.",
                          L"Settings, Dock, widgets, notes, reminders and calendars on all your PCs. End-to-end encrypted: only your PCs can read the data."),
                    S(12.5f), D2D1::RectF(cx - S(200), y, cx + S(200), y + S(54)), p.sub, true);
            y += S(62);
            seg = RectF(cx - S(150), y, S(300), S(28));
            DrawSegments(dc, seg, {T(L"Anmelden", L"Sign In"), T(L"Account erstellen", L"Create Account")}, mode);
            y += S(44);
            float fx = cx - S(160), fw = S(320);
            DrawField(dc, RectF(fx, y, fw, S(30)), fEmail, T(L"E-Mail", L"Email"), 13);
            y += S(40);
            DrawField(dc, RectF(fx, y, fw, S(30)), fPw, T(L"Passwort", L"Password"), 13);
            y += S(40);
            if (mode == 1) {
                DrawField(dc, RectF(fx, y, fw, S(30)), fPw2, T(L"Passwort wiederholen", L"Repeat password"), 13);
                y += S(40);
                Wrapped(dc, T(L"Das Passwort verlässt diesen PC nie. Ohne Passwort oder Wiederherstellungsschlüssel lassen sich die Daten nicht mehr öffnen, auch nicht vom Server.",
                              L"The password never leaves this PC. Without the password or the recovery key the data cannot be opened again, not even by the server."),
                        S(11.5f), D2D1::RectF(fx, y, fx + fw, y + S(46)), p.sub, false);
                y += S(50);
            }
            mainBtn = RectF(fx, y, fw, S(32));
            bool can = !working && !fEmail.text.empty() && !fPw.text.empty() && (mode == 0 || !fPw2.text.empty());
            DrawPushButton(dc, mainBtn, working ? T(L"Einen Moment …", L"One moment…") : mode == 0 ? T(L"Anmelden", L"Sign In") : T(L"Account erstellen", L"Create Account"), true, hot(mainBtn), can);
            y += S(42);
            if (!err.empty()) {
                Wrapped(dc, err, S(12), D2D1::RectF(fx, y, fx + fw, y + S(34)), Hex(0xFF3B30), true);
                y += S(36);
            }
            if (mode == 0) {
                forgot = RectF(cx - S(100), y, S(200), S(20));
                DrawText(dc, T(L"Passwort vergessen?", L"Forgot password?"), Font(S(12.5f), Weight::Regular, true), forgot, Accent(), true);
            } else forgot = {};
        } else {
            std::wstring email = fakeIn ? fakeEmail : Email();
            DrawText(dc, email, Font(S(17), Weight::Bold, true), D2D1::RectF(b.left + S(20), y, b.right - S(20), y + S(24)), p.text, true);
            y += S(26);
            DrawText(dc, TF(L"Angemeldet auf %s", L"Signed in on %s", DeviceName()), Font(S(12.5f), Weight::Regular, true), D2D1::RectF(b.left, y, b.right, y + S(18)), p.sub, true);
            y += S(24);
            bool errNow;
            std::wstring st = StatusText();
            { std::lock_guard<std::mutex> l(g_mx); errNow = g_statusError; }
            if (fakeIn) { st = TF(L"Synchronisiert um %s", L"Synced at %s", store::TimeText(store::Now())); errNow = false; }
            Wrapped(dc, st, S(12.5f), D2D1::RectF(cx - S(220), y, cx + S(220), y + S(34)), errNow ? Hex(0xFF3B30) : p.sub, true);
            y += S(40);
            // what is synced
            D2D1_RECT_F card = RectF(cx - S(220), y, S(440), S(36) + 5 * S(38));
            dc->FillRoundedRectangle(D2D1::RoundedRect(card, S(10), S(10)), Brush(dc, p.card));
            DrawText(dc, T(L"Auf diesem PC synchronisieren", L"Sync on this PC"), Font(S(12), Weight::Semibold), D2D1::RectF(card.left + S(16), card.top + S(10), card.right - S(16), card.top + S(28)), p.sub, true);
            // i18n-table: {de, en} pairs below are translated with T()
            const wchar_t* names[5][2] = {{L"Einstellungen, Dock und Glas", L"Settings, Dock and Glass"}, {L"Widgets", L"Widgets"}, {L"Notizen", L"Notes"},
                                          {L"Erinnerungen", L"Reminders"}, {L"Kalender", L"Calendars"}};
            for (int i = 0; i < 5; ++i) {
                float ry = card.top + S(36) + i * S(38);
                rows[i] = D2D1::RectF(card.left, ry, card.right, ry + S(38));
                if (i) dc->DrawLine(D2D1::Point2F(card.left + S(16), ry), D2D1::Point2F(card.right - S(16), ry), Brush(dc, p.sep), 1.0f);
                float tx = card.left + S(16);
                DrawText(dc, T(names[i][0], names[i][1]), Font(S(13.5f)), D2D1::RectF(tx, ry, card.right - S(70), ry + S(38)), p.text, true);
                DrawSwitch(dc, RectF(card.right - S(58), ry + S(9), S(40), S(22)), CatOn(i), true);
            }
            y = card.bottom + S(18);
            // three buttons in a row, or one under the other when the language needs more room
            std::wstring t1 = T(L"Jetzt synchronisieren", L"Sync Now"), t2 = T(L"Im Web verwalten …", L"Manage on the Web…"), t3 = T(L"Abmelden …", L"Sign Out…");
            float wd[3], sum = 0, need = 0;
            const std::wstring* ts[3] = {&t1, &t2, &t3};
            for (int i = 0; i < 3; ++i) { wd[i] = MeasureText(*ts[i], Font(S(13))).width + S(28); sum += wd[i]; need = std::max(need, wd[i]); }
            float gap = S(10);
            if (sum + 2 * gap <= S(440)) {
                float extra = (S(440) - sum - 2 * gap) / 3, bx = cx - S(220);
                syncBtn = RectF(bx, y, wd[0] + extra, S(30));
                webBtn = RectF(syncBtn.right + gap, y, wd[1] + extra, S(30));
                outBtn = RectF(webBtn.right + gap, y, wd[2] + extra, S(30));
            } else {
                float bw = std::min(S(440), need), bx = cx - bw / 2;
                syncBtn = RectF(bx, y, bw, S(30));
                webBtn = RectF(bx, y + S(38), bw, S(30));
                outBtn = RectF(bx, y + S(76), bw, S(30));
                y += S(76);
            }
            DrawPushButton(dc, syncBtn, t1, false, hot(syncBtn), !g_busy);
            DrawPushButton(dc, webBtn, t2, false, hot(webBtn));
            DrawPushButton(dc, outBtn, t3, false, hot(outBtn));
            y += S(46);
            Wrapped(dc, T(L"Ende-zu-Ende verschlüsselt. Der Server sieht nur verschlüsselte Daten. KI, Stimme und was nur zu diesem PC gehört, bleibt hier.",
                          L"End-to-end encrypted. The server only sees encrypted data. AI, voice and what belongs only to this PC stay here."),
                    S(11.5f), D2D1::RectF(cx - S(220), y, cx + S(220), y + S(40)), p.sub, true);
        }
        if (!recCode.empty()) drawRecovery(dc, b);
    }

    void drawRecovery(ID2D1DeviceContext* dc, const D2D1_RECT_F& b) {
        AppPal p = Pal();
        dc->FillRectangle(b, Brush(dc, Rgba(0, 0, 0, g.dark ? 0.45f : 0.25f)));
        float W = S(440), H = S(330);
        D2D1_RECT_F box = RectF((b.left + b.right - W) / 2, b.top + S(60), W, H);
        dc->FillRoundedRectangle(D2D1::RoundedRect(box, S(12), S(12)), Brush(dc, g.dark ? Hex(0x2C2C2E) : Hex(0xFFFFFF)));
        dc->DrawRoundedRectangle(D2D1::RoundedRect(box, S(12), S(12)), Brush(dc, p.border), 1.0f);
        float x = box.left + S(24), w = W - S(48), y = box.top + S(20);
        DrawText(dc, T(L"Dein Wiederherstellungsschlüssel", L"Your Recovery Key"), Font(S(16), Weight::Bold), D2D1::RectF(x, y, x + w, y + S(24)), p.text, true);
        y += S(30);
        Wrapped(dc, T(L"Schreib ihn auf und bewahre ihn sicher auf. Wenn du das Passwort vergisst, kommst du nur mit diesem Schlüssel wieder an deine Daten. Er wird nur dieses eine Mal angezeigt.",
                      L"Write it down and keep it safe. If you forget the password, only this key gets you back to your data. It is shown only this once."),
                S(12), D2D1::RectF(x, y, x + w, y + S(54)), p.sub, false);
        y += S(62);
        D2D1_RECT_F kb = RectF(x, y, w, S(46));
        dc->FillRoundedRectangle(D2D1::RoundedRect(kb, S(8), S(8)), Brush(dc, p.field));
        {
            std::wstring c = recCode;
            ComPtr<IDWriteTextLayout> lay;
            gfx.dw->CreateTextLayout(c.c_str(), (UINT32)c.size(), EditFont(S(15.5f), false, 600, true), kb.right - kb.left, kb.bottom - kb.top, &lay);
            if (lay) {
                lay->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
                lay->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
                dc->DrawTextLayout(D2D1::Point2F(kb.left, kb.top), lay.Get(), Brush(dc, p.text));
            }
        }
        y += S(56);
        copyBtn = RectF(x, y, S(110), S(28));
        DrawPushButton(dc, copyBtn, T(L"Kopieren", L"Copy"), false, hot(copyBtn));
        y += S(42);
        confirmBox = RectF(x, y, w, S(22));
        DrawCheck(dc, D2D1::Point2F(x + S(9), y + S(11)), S(8), recConfirmed, Accent());
        DrawText(dc, T(L"Ich habe den Schlüssel sicher aufbewahrt.", L"I have stored the key safely."), Font(S(12.5f)), D2D1::RectF(x + S(26), y, x + w, y + S(22)), p.text, true);
        doneBtn = RectF(box.right - S(24) - S(110), box.bottom - S(48), S(110), S(30));
        DrawPushButton(dc, doneBtn, T(L"Fertig", L"Done"), true, hot(doneBtn), recConfirmed);
    }

    void submit() {
        if (working) return;
        err.clear();
        std::wstring email = NormEmail(fEmail.text), pw = fPw.text;
        if (email.find(L'@') == std::wstring::npos || email.find(L'.') == std::wstring::npos) { err = T(L"Die E-Mail-Adresse ist ungültig.", L"The email address is not valid."); return; }
        if (mode == 1) {
            if (pw.size() < 8) { err = T(L"Das Passwort braucht mindestens 8 Zeichen.", L"The password needs at least 8 characters."); return; }
            if (pw != fPw2.text) { err = T(L"Die Passwörter stimmen nicht überein.", L"The passwords do not match."); return; }
        }
        if (pw.empty()) return;
        working = true;
        int m = mode;
        auto job = [this, email, pw, m] {
            std::wstring e, code;
            bool ok = m == 0 ? DoSignIn(email, pw, e) : DoRegister(email, pw, code, e);
            OnMain([this, ok, e, code] {
                working = false;
                if (!ok) { err = e; invalidate(); return; }
                SaveAcct();
                fPw.set(L""); fPw2.set(L"");
                focus(nullptr);
                if (!code.empty()) { recCode = code; recConfirmed = false; }
                Log(L"account: %s", code.empty() ? L"signed in" : L"account created");
                SyncAsync();
                invalidate();
            });
        };
        if (g.headless) job(); else std::thread(job).detach();
    }

    void down(float px, float py, int button) override {
        if (button != 0) return;
        if (!recCode.empty()) {
            if (PtIn(copyBtn, px, py)) CopyToClipboard(recCode);
            else if (PtIn(confirmBox, px, py)) recConfirmed = !recConfirmed;
            else if (PtIn(doneBtn, px, py) && recConfirmed) { SecureZeroMemory(recCode.data(), recCode.size() * sizeof(wchar_t)); recCode.clear(); }
            return;
        }
        if (!signedIn()) {
            int s = SegmentAt(seg, 2, px, py);
            if (s >= 0 && !working) { mode = s; err.clear(); return; }
            if (PtIn(fEmail.box, px, py)) { focus(&fEmail); fEmail.mouseDown(px, py, false); return; }
            if (PtIn(fPw.box, px, py)) { focus(&fPw); fPw.mouseDown(px, py, false); return; }
            if (mode == 1 && PtIn(fPw2.box, px, py)) { focus(&fPw2); fPw2.mouseDown(px, py, false); return; }
            if (PtIn(mainBtn, px, py)) { submit(); return; }
            if (PtIn(forgot, px, py)) { apps::Open(Server()); return; }
            return;
        }
        for (int i = 0; i < 5; ++i)
            if (PtIn(rows[i], px, py)) {
                SetSettingI(kCatKey[i], CatOn(i) ? 0 : 1);
                if (CatOn(i)) SyncAsync();
                return;
            }
        if (PtIn(syncBtn, px, py)) { SyncAsync(); return; }
        if (PtIn(webBtn, px, py)) { apps::Open(Server()); return; }
        if (PtIn(outBtn, px, py)) {
            std::vector<MenuItem> m;
            m.push_back(MenuItem::Header(T(L"Alles bleibt auf diesem PC; es wird nur nicht mehr synchronisiert.", L"Everything stays on this PC; it is just no longer synced.")));
            MenuItem out;
            out.text = T(L"Auf diesem PC abmelden", L"Sign Out on This PC");
            out.action = [this] { SignOut(); fakeIn = false; invalidate(); };
            m.push_back(out);
            popup(m, outBtn.left, outBtn.bottom + S(4));
        }
    }

    bool keyDown(UINT vk) override {
        if (!recCode.empty()) return vk != VK_TAB;
        if (signedIn()) return false;
        if (vk == VK_RETURN) { submit(); return true; }
        if (vk == VK_TAB) {
            std::vector<TextEdit*> order{&fEmail, &fPw};
            if (mode == 1) order.push_back(&fPw2);
            size_t i = 0;
            while (i < order.size() && order[i] != focused) ++i;
            bool back = GetKeyState(VK_SHIFT) < 0;
            focus(order[(i + (back ? order.size() - 1 : 1)) % order.size()]);
            return true;
        }
        return false;
    }
};

static void Redraw() { if (g_app && g_app->isOpen()) g_app->invalidate(); }

// ---- public ---------------------------------------------------------------------------------------
std::wstring Email() {
    std::lock_guard<std::mutex> l(g_mx);
    return g_acct.in ? g_acct.email : std::wstring();
}

std::wstring StatusText() {
    std::lock_guard<std::mutex> l(g_mx);
    if (!g_status.empty()) return g_status;
    if (!g_acct.in) return T(L"Nicht angemeldet", L"Not signed in");
    if (g_lastSync <= 0) return T(L"Noch nicht synchronisiert", L"Not synced yet");
    return TF(L"Synchronisiert: %s", L"Synced: %s", store::ShortDate(g_lastSync));
}

void Start() {
    if (g_started) return;
    g_started = true;
    InitMain();
    LoadAcct();
    if (!Email().empty()) Log(L"account: signed in");
}

void Tick() {
    if (!g_started || g_stop) return;
    {
        std::lock_guard<std::mutex> l(g_mx);
        if (!g_acct.in) return;
    }
    static double startAt = NowSeconds(), lastRun = 0, changedAt = 0;
    static std::map<std::wstring, FILETIME> times;
    double now = NowSeconds();
    // local changes: the file times of the synced files
    bool changed = false;
    for (auto& f : kFiles) {
        WIN32_FILE_ATTRIBUTE_DATA fa{};
        FILETIME t{};
        if (GetFileAttributesExW((g.dataDir + L"\\" + f.name).c_str(), GetFileExInfoStandard, &fa)) t = fa.ftLastWriteTime;
        auto it = times.find(f.name);
        if (it == times.end()) times[f.name] = t;
        else if (CompareFileTime(&it->second, &t) != 0) { it->second = t; changed = true; }
    }
    if (changed) changedAt = now;
    bool due = (lastRun == 0 && now - startAt > 8) ||                // after the start
               (changedAt > lastRun && now - changedAt > 4) ||        // a few seconds after a change
               now - lastRun > 60;                                    // and every minute
    if (due && !g_busy) { lastRun = now; SyncAsync(); }
}

void Shutdown() {
    g_stop = true;
    if (g_msgWnd) { DestroyWindow(g_msgWnd); g_msgWnd = nullptr; }
}

void Open(const std::wstring&) {
    if (!g_started) Start();
    if (!g_app) g_app = new AccountApp();
    g_app->openApp();
}
bool IsOpen() { return g_app && g_app->isOpen(); }
void Close() { if (g_app) g_app->closeApp(); }
HWND Window() { return g_app ? g_app->hwnd : nullptr; }

// headless: "demo-out", "demo-create", "demo-in", "demo-key", "crypto <file>", "register <email> <pw>",
// "signin <email> <pw>", "sync", "signout", "status", "server <url>"
void TestCmd(const std::wstring& cmd) {
    InitMain();
    if (!g_started) Start();
    if (!g_app) g_app = new AccountApp();
    std::wistringstream ws(cmd);
    std::wstring op, a1, a2;
    ws >> op >> a1 >> a2;
    if (op == L"demo-out" || op == L"demo-create") {
        g_app->openApp();
        g_app->mode = op == L"demo-create" ? 1 : 0;
        g_app->fEmail.set(L"anna@example.com");
        g_app->fPw.set(L"geheimes passwort");
        g_app->fPw2.set(op == L"demo-create" ? L"geheimes passwort" : L"");
        g_app->focus(nullptr);
    } else if (op == L"demo-in" || op == L"demo-key") {
        g_app->openApp();
        g_app->fakeIn = true;
        g_app->fakeEmail = L"anna@example.com";
        if (op == L"demo-key") g_app->recCode = L"K7QM-2XRD-PL4Z-VN6B-HT3W-9EJC-YS5A-GF2U";
    } else if (op == L"crypto") {
        // vectors for scripts/test-crypto.mjs on the website side
        std::string out;
        Keys k;
        PasswordKeys(L"Grüezi passwort", "000102030405060708090a0b0c0d0e0f", k);
        out += "pw.kek=" + ToHex(k.kek, 32) + "\npw.auth=" + k.authKey + "\n";
        RecoveryKeys(L"abcd-efgh ijkl-mnop-qrst-uvwx-yz23-4567", L" Anna@Example.com ", k);
        out += "rec.kek=" + ToHex(k.kek, 32) + "\nrec.auth=" + k.authKey + "\n";
        uint8_t mk[32];
        for (int i = 0; i < 32; ++i) mk[i] = (uint8_t)i;
        std::string plain = WideToUtf8(L"N\tid1\tnotes\t0\t1\t2\t0\tGrüezi QuasarOS ✓");
        std::string blob = Seal(mk, plain, "notes.txt");
        out += "blob=" + blob + "\n";
        std::string back;
        out += std::string("roundtrip=") + (Open(mk, blob, "notes.txt", back) && back == plain ? "ok" : "FAIL") + "\n";
        out += std::string("wrongaad=") + (Open(mk, blob, "dock.ini", back) ? "FAIL" : "ok") + "\n";
        std::string e = Seal(mk, "", "x");
        out += std::string("empty=") + (Open(mk, e, "x", back) && back.empty() ? "ok" : "FAIL") + "\n";
        // merge
        Map base{{L"a", L"1"}, {L"b", L"1"}, {L"c", L"1"}}, loc{{L"a", L"2"}, {L"b", L"1"}, {L"d", L"1"}}, rem{{L"a", L"1"}, {L"b", L"3"}, {L"c", L"1"}, {L"e", L"1"}};
        Map m = Merge3(base, loc, rem, true);
        bool mok = m.size() == 4 && m[L"a"] == L"2" && m[L"b"] == L"3" && !m.count(L"c") && m.count(L"d") && m.count(L"e");
        Map first = Merge3({}, {{L"a", L"1"}, {L"x", L"1"}}, {{L"a", L"2"}}, false);
        mok = mok && first[L"a"] == L"2" && first.count(L"x");
        out += std::string("merge=") + (mok ? "ok" : "FAIL") + "\n";
        out += "code=" + WideToUtf8(NewRecoveryCode()) + "\n";
        WriteBytes(a1, out);
        Log(L"account: crypto vectors written");
    } else if (op == L"server") {
        SetSettingS(L"accountServer", a1);
    } else if (op == L"register" || op == L"signin") {
        std::wstring e, code;
        bool ok = op == L"register" ? DoRegister(a1, a2, code, e) : DoSignIn(a1, a2, e);
        if (ok) SaveAcct();
        Log(L"account: %s %s%s", op.c_str(), ok ? L"ok" : L"failed: ", ok ? L"" : e.c_str());
    } else if (op == L"sync") {
        g_busy = false;
        SyncAsync();
        Log(L"account: sync done, status \"%s\"", StatusText().c_str());
    } else if (op == L"signout") {
        SignOut();
    } else if (op == L"status") {
        Log(L"account: %s / %s", Email().empty() ? L"signed out" : L"signed in", StatusText().c_str());
    }
    g_app->invalidate();
}

} // namespace q::account
