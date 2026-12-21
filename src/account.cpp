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
#include <filesystem>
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

// exists: the file is there. unreadable (optional): it is there but could not be read (locked).
static std::string ReadBytes(const std::wstring& path, bool* exists = nullptr, bool* unreadable = nullptr) {
    bool there = GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
    if (exists) *exists = there;
    if (unreadable) *unreadable = false;
    if (!there) return {};
    std::ifstream f(path, std::ios::binary);
    if (!f) { if (unreadable) *unreadable = true; return {}; }
    std::stringstream ss;
    ss << f.rdbuf();
    return ss.str();
}
// A temporary file, flushed to the disk, then renamed over the old one: a power cut never leaves
// an empty or half-written file behind (that would look like "everything deleted" to the sync).
static bool WriteBytes(const std::wstring& path, const std::string& data) {
    std::wstring tmp = path + L".synctmp";
    HANDLE h = CreateFileW(tmp.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (h == INVALID_HANDLE_VALUE) return false;
    DWORD done = 0;
    bool ok = data.empty() || (WriteFile(h, data.data(), (DWORD)data.size(), &done, nullptr) && done == data.size());
    ok = ok && FlushFileBuffers(h);
    CloseHandle(h);
    if (ok) ok = MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH) != 0;
    if (!ok) DeleteFileW(tmp.c_str());
    return ok;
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
static std::atomic<HWND> g_msgWnd{nullptr};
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
    if (GetCurrentThreadId() == g_mainTid) { fn(); return true; }
    HWND w = g_msgWnd;   // gone after Shutdown, or never made: the work is not done on a worker instead
    return w && SendMessageW(w, WM_APP + 1, 0, (LPARAM)&fn) == 1;
}
static void Redraw();

// ---- what is synced ---------------------------------------------------------------------------
// ini: key=value lines. whole: an ini file whose keys belong together (numbered lists such as the
// Dock's pin.1, pin.2 ...), merged as one piece, never key by key.
struct SyncFile { const wchar_t* name; int cat; bool ini; bool whole; };
static const SyncFile kFiles[] = {
    {L"settings.ini", 0, true, false}, {L"glass.ini", 0, true, false}, {L"dock.ini", 0, true, true},
    {L"widgets.ini", 1, true, true}, {L"widgets-data.ini", 1, true, true},
    {L"notes.txt", 2, false, false}, {L"reminders.txt", 3, false, false}, {L"calendar.txt", 4, false, false},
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
// calendar.txt: a calendar record is "C\tid\tname\tcolor\turl\tmodified\tdeleted\tvisible\tfetched";
// when this PC last fetched a subscription is its own business.
static const size_t kCalFetched = 8;
static std::wstring CalField(const std::wstring& line, size_t idx, const std::wstring* put) {
    std::vector<std::wstring> f;
    size_t a = 0;
    for (;;) {
        size_t b = line.find(L'\t', a);
        f.push_back(line.substr(a, b == std::wstring::npos ? std::wstring::npos : b - a));
        if (b == std::wstring::npos) break;
        a = b + 1;
    }
    if (idx >= f.size()) return put ? line : L"";
    if (!put) return f[idx];
    f[idx] = *put;
    std::wstring out;
    for (size_t i = 0; i < f.size(); ++i) out += (i ? L"\t" : L"") + f[i];
    return out;
}
static bool IsCalFile(const SyncFile& f) { return std::wstring(f.name) == L"calendar.txt"; }

static std::string SyncText(const SyncFile& f, const std::string& bytes) {
    if (f.ini) {
        Map m = ParseIni(bytes);
        if (std::wstring(f.name) == L"settings.ini")
            for (auto it = m.begin(); it != m.end();) it = DeviceKey(it->first) ? m.erase(it) : std::next(it);
        return IniText(m);
    }
    Records r = ParseRecords(bytes);
    std::wstring t;
    static const std::wstring zero = L"0";
    for (auto& k : r.order) {
        std::wstring line = r.lines[k];
        if (IsCalFile(f) && line.rfind(L"C\t", 0) == 0) line = CalField(line, kCalFetched, &zero);
        t += line + L"\n";
    }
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
    if (f.whole) {
        // one piece: the side that changed wins; both changed: this PC; first sync: the account
        if (!haveBase) return remote.empty() ? local : remote;
        if (Canon(f, local) == Canon(f, base)) return remote;
        return local;
    }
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
    if (IsCalFile(f)) {
        // this PC's own fetch times go back into the calendar records
        Records old = ParseRecords(oldLocal), now = ParseRecords(synced);
        std::wstring t;
        for (auto& k : now.order) {
            std::wstring line = now.lines[k];
            auto it = old.lines.find(k);
            if (line.rfind(L"C\t", 0) == 0 && it != old.lines.end()) {
                std::wstring v = CalField(it->second, kCalFetched, nullptr);
                if (!v.empty()) line = CalField(line, kCalFetched, &v);
            }
            t += line + L"\n";
        }
        return WideToUtf8(t);
    }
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
static std::wstring g_testHeader;     // headless tests only: one extra header (a preview deployment's access cookie)
// ---- a server in memory, for the headless sync test only ----------------------------------------
struct FakeItem { int version = 0; std::string blob; };
static bool g_fakeOn = false;
static std::map<std::string, FakeItem> g_fake;
static std::function<void(const std::string&)> g_fakeBeforePut;   // another PC writing just before a PUT
static net::Response FakeCall(const std::wstring& method, const std::wstring& path, const std::string& body) {
    net::Response r;
    r.status = 200;
    if (method == L"GET" && path == L"/api/items") {
        std::string items;
        for (auto& [n, it] : g_fake) items += (items.empty() ? "" : ",") + std::string("{\"name\":\"") + n + "\",\"version\":" + std::to_string(it.version) + "}";
        r.body = "{\"items\":[" + items + "]}";
    } else if (method == L"GET" && path.rfind(L"/api/items?name=", 0) == 0) {
        std::string n = WideToUtf8(path.substr(16));
        auto it = g_fake.find(n);
        if (it == g_fake.end()) { r.status = 404; r.body = "{\"error\":\"missing\"}"; }
        else r.body = "{\"name\":\"" + n + "\",\"version\":" + std::to_string(it->second.version) + ",\"blob\":\"" + it->second.blob + "\"}";
    } else if (method == L"PUT" && path == L"/api/items") {
        std::string n = net::JsonGet(body, "name");
        if (g_fakeBeforePut) { auto hook = g_fakeBeforePut; g_fakeBeforePut = nullptr; hook(n); }
        int base = (int)net::JsonNum(body, "base", 0), cur = g_fake.count(n) ? g_fake[n].version : 0;
        if (base != cur) {
            r.status = 409;
            r.body = "{\"error\":\"conflict\",\"version\":" + std::to_string(cur) + ",\"blob\":\"" + (cur ? g_fake[n].blob : "") + "\"}";
        } else {
            g_fake[n] = FakeItem{cur + 1, net::JsonGet(body, "blob")};
            r.body = "{\"version\":" + std::to_string(cur + 1) + "}";
        }
    } else if (method == L"POST") {
        r.body = "{\"ok\":true}";
    } else r.status = 400;
    return r;
}

static net::Response Call(const std::wstring& method, const std::wstring& path, const std::string& body, const std::string& token) {
    if (g.headless && g_fakeOn) return FakeCall(method, path, body);
    std::wstring h = L"Content-Type: application/json\r\n";
    if (!token.empty()) h += L"Authorization: Bearer " + Utf8ToWide(token) + L"\r\n";
    if (g.headless && !g_testHeader.empty()) h += g_testHeader + L"\r\n";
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

static std::wstring g_lastEmail;       // filled into the sign-in form after the server signed this PC out

static void SignedOutRemotely() {
    {
        std::lock_guard<std::mutex> l(g_mx);
        if (g_acct.in) g_lastEmail = g_acct.email;
        g_acct.token.clear();
        SecureZeroMemory(g_acct.mk.data(), g_acct.mk.size());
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

// One file. kStop: the sync has to stop (signed out, no connection, a file could not be written).
// kSkip: this file is left for the next round (locked, cannot be decrypted, too many conflicts).
enum class Res { kOk, kStop, kSkip };
static Res SyncFileOnce(const SyncFile& f, int remoteVer, const Acct& a, KeyFile& st) {
    std::string name = WideToUtf8(f.name);
    std::wstring path = g.dataDir + L"\\" + f.name;
    int knownVer = st.geti(std::wstring(L"ver.") + f.name, 0);
    bool haveBase = false;
    std::string base = ReadBytes(BasePath(f), &haveBase);
    std::string local;
    bool localExists = false, unreadable = false;
    if (!OnMain([&] { local = ReadBytes(path, &localExists, &unreadable); })) return Res::kStop;
    if (unreadable || local.find('\0') != std::string::npos) {
        Log(L"account: %s cannot be read right now, left for the next sync", f.name);
        return Res::kSkip;
    }
    std::string localSync = SyncText(f, local);
    bool localChanged = !haveBase || Utf8ToWide(HashText(Canon(f, localSync))) != st.get(std::wstring(L"hash.") + f.name, L"");
    bool remoteChanged = remoteVer != knownVer;
    if (!localChanged && !remoteChanged) return Res::kOk;
    if (remoteVer == 0 && !localExists) return Res::kOk;   // nothing anywhere

    // the base as it is synced: one left by 3.0.0 still holds this PC's subscription fetch times, and
    // taken raw it would look like an account change on every sync (the file rewritten again and again)
    std::string remote = haveBase ? SyncText(f, base) : std::string();
    int ver = remoteVer;
    if (remoteVer > 0 && (remoteChanged || !haveBase)) {
        net::Response r = Call(L"GET", L"/api/items?name=" + std::wstring(f.name), "", a.token);
        if (r.status == 401) { SignedOutRemotely(); return Res::kStop; }
        if (r.status != 200) { SetStatus(NetError(r), true); return Res::kStop; }
        if (!Open(a.mk.data(), net::JsonGet(r.body, "blob"), name, remote)) {
            Log(L"account: %s cannot be decrypted, left alone", f.name);
            return Res::kSkip;
        }
        ver = (int)net::JsonNum(r.body, "version", remoteVer);
        remote = SyncText(f, remote);
    }
    bool remoteExists = ver > 0;
    std::string baseSync = haveBase ? SyncText(f, base) : std::string();

    for (int attempt = 0; attempt < 4; ++attempt) {
        std::string merged;
        bool wrote = false, writeFailed = false;
        if (!OnMain([&] {
                bool there = false, locked = false;
                std::string now = ReadBytes(path, &there, &locked);   // again: an app may have saved meanwhile
                if (locked || now.find('\0') != std::string::npos) { writeFailed = true; return; }
                std::string nowSync = SyncText(f, now);
                // A settings file without a single key next to a base that has some is not a choice
                // anybody makes: it was lost. Then nothing counts as deleted; the account fills it again.
                bool trustBase = haveBase && !(f.ini && Canon(f, nowSync).empty() && !Canon(f, baseSync).empty());
                merged = remoteExists ? MergeText(f, trustBase ? baseSync : std::string(), nowSync, remote, trustBase) : nowSync;
                if (Canon(f, merged) != Canon(f, nowSync)) {
                    std::string full = LocalWith(f, now, merged);
                    if (WriteBytes(path, full)) { Reload(f, now, full); wrote = true; }
                    else writeFailed = true;
                }
            })) return Res::kStop;
        if (writeFailed) {
            // the base must not move ahead of the file, or the next sync takes the old file for deletions
            Log(L"account: %s could not be read or written, left for the next sync", f.name);
            return Res::kSkip;
        }
        if (wrote) Log(L"account: %s updated from the account", f.name);
        if (remoteExists && Canon(f, merged) == Canon(f, remote)) {
            knownVer = ver;
        } else {
            std::string blob = Seal(a.mk.data(), merged, name);
            if (blob.empty()) return Res::kStop;
            std::string body = "{\"name\":\"" + name + "\",\"blob\":\"" + blob + "\",\"base\":" + std::to_string(remoteExists ? ver : 0) + "}";
            net::Response r = Call(L"PUT", L"/api/items", body, a.token);
            if (r.status == 401) { SignedOutRemotely(); return Res::kStop; }
            if (r.status == 409) {
                // Another PC was faster. The file now holds merged = this PC + the account version we
                // had, so that version is the common base for merging the newer one in.
                if (remoteExists) { baseSync = remote; haveBase = true; }
                std::string plain;
                ver = (int)net::JsonNum(r.body, "version", 0);
                remoteExists = ver > 0;
                if (remoteExists) {
                    if (!Open(a.mk.data(), net::JsonGet(r.body, "blob"), name, plain)) {
                        Log(L"account: %s cannot be decrypted, left alone", f.name);
                        return Res::kSkip;
                    }
                    remote = SyncText(f, plain);
                }
                continue;
            }
            if (r.status != 200) { SetStatus(NetError(r), true); return Res::kStop; }
            knownVer = (int)net::JsonNum(r.body, "version", ver + 1);
            Log(L"account: %s uploaded (version %d)", f.name, knownVer);
        }
        CreateDirectoryW(SyncDir().c_str(), nullptr);
        if (!WriteBytes(BasePath(f), merged)) return Res::kSkip;
        st.seti(std::wstring(L"ver.") + f.name, knownVer);
        st.set(std::wstring(L"hash.") + f.name, Utf8ToWide(HashText(Canon(f, merged))));
        SaveState(st);
        return Res::kOk;
    }
    Log(L"account: %s kept changing on the server, left for the next sync", f.name);
    return Res::kSkip;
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
    bool ok = true, skipped = false;
    for (auto& f : kFiles) {
        if (g_stop) return;
        if (!CatOn(f.cat)) continue;
        Res res = SyncFileOnce(f, remote.count(f.name) ? remote[f.name] : 0, a, st);
        if (res == Res::kStop) { ok = false; break; }
        if (res == Res::kSkip) skipped = true;
    }
    if (ok) {
        std::lock_guard<std::mutex> l(g_mx);
        g_lastSync = store::Now();
        g_status = skipped ? T(L"Nicht alles ließ sich synchronisieren; der nächste Versuch folgt in einer Minute.", L"Not everything could be synced; the next try follows in a minute.") : L"";
        g_statusError = skipped;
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
    SecureZeroMemory(pk.kek, 32);
    SecureZeroMemory(rk.kek, 32);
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
    // The last synced copies stay: signing in to the same account again merges with them, so what
    // was changed here in between is kept. Another account starts fresh (SyncNow compares the address).
    Log(L"account: signed out");
}

// ---- password, recovery key, devices -------------------------------------------------------------
// "2026-12-21T01:23:45.678Z" -> seconds since 1970 (0 when empty or not a date)
static double IsoTime(const std::string& s) {
    SYSTEMTIME t{};
    if (s.size() < 19 || sscanf_s(s.c_str(), "%hu-%hu-%huT%hu:%hu:%hu", &t.wYear, &t.wMonth, &t.wDay, &t.wHour, &t.wMinute, &t.wSecond) != 6) return 0;
    FILETIME ft{};
    if (!SystemTimeToFileTime(&t, &ft)) return 0;
    ULARGE_INTEGER u{};
    u.LowPart = ft.dwLowDateTime;
    u.HighPart = ft.dwHighDateTime;
    return (double)(u.QuadPart - 116444736000000000ULL) / 1e7;
}
static bool WrongSignIn(const net::Response& r) { return r.status == 401 && r.body.find("\"signin\"") != std::string::npos; }

// The password checked by the server, and the account's data key opened with it (the key on this PC
// should be the same; the account's own copy wins). Runs on a worker.
static bool Unlock(const Acct& a, const std::wstring& pw, Keys& pk, std::array<uint8_t, 32>& mk, std::wstring& err) {
    std::string e8 = net::JsonEscape(WideToUtf8(a.email));
    net::Response pre = Call(L"POST", L"/api/auth", "{\"action\":\"prelogin\",\"email\":\"" + e8 + "\"}", "");
    if (pre.status != 200) { err = NetError(pre); return false; }
    if (!PasswordKeys(pw, net::JsonGet(pre.body, "salt"), pk)) { err = L"PBKDF2"; return false; }
    net::Response r = Call(L"POST", L"/api/auth", "{\"action\":\"unlock\",\"authKey\":\"" + pk.authKey + "\"}", a.token);
    if (WrongSignIn(r)) { SignedOutRemotely(); err = T(L"Dieser PC wurde abgemeldet. Bitte melde dich wieder an.", L"This PC was signed out. Please sign in again."); return false; }
    if (r.status == 401) { err = T(L"Das Passwort stimmt nicht.", L"The password is wrong."); return false; }
    if (r.status != 200) { err = NetError(r); return false; }
    std::string key;
    if (!Open(pk.kek, net::JsonGet(r.body, "wrappedPw"), "quasaros-mk", key) || key.size() != 32) { err = T(L"Der Schlüssel des Accounts lässt sich nicht öffnen.", L"The account key cannot be opened."); return false; }
    memcpy(mk.data(), key.data(), 32);
    SecureZeroMemory(key.data(), key.size());
    if (memcmp(mk.data(), a.mk.data(), 32) != 0) {
        Log(L"account: the data key on this PC differed from the account's, replaced");
        {
            std::lock_guard<std::mutex> l(g_mx);
            if (g_acct.in && g_acct.email == a.email) memcpy(g_acct.mk.data(), mk.data(), 32);
        }
        SaveAcct();
    }
    return true;
}

static bool DoChangePassword(const std::wstring& oldPw, const std::wstring& newPw, std::wstring& err) {
    Acct a;
    { std::lock_guard<std::mutex> l(g_mx); a = g_acct; }
    if (!a.in) { err = T(L"Nicht angemeldet", L"Not signed in"); return false; }
    Keys ok, nk;
    std::array<uint8_t, 32> mk{};
    if (!Unlock(a, oldPw, ok, mk, err)) return false;
    uint8_t salt[16];
    Random(salt, 16);
    std::string saltHex = ToHex(salt, 16);
    if (!PasswordKeys(newPw, saltHex, nk)) { err = L"PBKDF2"; return false; }
    std::string mks((char*)mk.data(), 32);
    std::string wp = Seal(nk.kek, mks, "quasaros-mk");
    SecureZeroMemory(mks.data(), mks.size());
    SecureZeroMemory(mk.data(), 32);
    SecureZeroMemory(ok.kek, 32);
    SecureZeroMemory(nk.kek, 32);
    net::Response r = Call(L"POST", L"/api/auth", "{\"action\":\"changepw\",\"authKey\":\"" + ok.authKey + "\",\"salt\":\"" + saltHex +
                                                    "\",\"newAuthKey\":\"" + nk.authKey + "\",\"wrappedPw\":\"" + wp + "\"}", a.token);
    if (WrongSignIn(r)) { SignedOutRemotely(); err = T(L"Dieser PC wurde abgemeldet. Bitte melde dich wieder an.", L"This PC was signed out. Please sign in again."); return false; }
    if (r.status == 401) { err = T(L"Das Passwort stimmt nicht.", L"The password is wrong."); return false; }
    if (r.status != 200) { err = NetError(r); return false; }
    Log(L"account: password changed, other devices signed out");
    return true;
}

struct Overview;
static bool FetchOverview(Overview& o, std::wstring& err);
static double RecChanged();
static bool RecChangedKnown(double& when);

static bool DoNewRecoveryKey(const std::wstring& pw, std::wstring& code, std::wstring& err) {
    Acct a;
    { std::lock_guard<std::mutex> l(g_mx); a = g_acct; }
    if (!a.in) { err = T(L"Nicht angemeldet", L"Not signed in"); return false; }
    // when the key was last replaced; only a real answer counts (0 from a failed request would make any
    // earlier change look like this one)
    double before = 0;
    bool haveBefore = RecChangedKnown(before);
    Keys pk, rk;
    std::array<uint8_t, 32> mk{};
    if (!Unlock(a, pw, pk, mk, err)) return false;
    std::wstring c = NewRecoveryCode();
    if (!RecoveryKeys(c, a.email, rk)) { err = L"PBKDF2"; return false; }
    std::string mks((char*)mk.data(), 32);
    std::string wr = Seal(rk.kek, mks, "quasaros-mk");
    SecureZeroMemory(mks.data(), mks.size());
    SecureZeroMemory(mk.data(), 32);
    SecureZeroMemory(pk.kek, 32);
    SecureZeroMemory(rk.kek, 32);
    net::Response r = Call(L"POST", L"/api/auth", "{\"action\":\"rekey\",\"authKey\":\"" + pk.authKey + "\",\"recAuth\":\"" + rk.authKey +
                                                    "\",\"wrappedRec\":\"" + wr + "\"}", a.token);
    if (WrongSignIn(r)) { SignedOutRemotely(); err = T(L"Dieser PC wurde abgemeldet. Bitte melde dich wieder an.", L"This PC was signed out. Please sign in again."); return false; }
    if (r.status == 401) { err = T(L"Das Passwort stimmt nicht.", L"The password is wrong."); return false; }
    if (haveBefore && (r.status == 0 || r.status >= 500)) {
        // The answer got lost: the server may have the new key already, and then the old one is gone.
        // The key is shown when the server says it changed; otherwise nothing happened.
        double after = RecChanged();
        if (after > 0 && after > before) {
            Log(L"account: the answer to the new recovery key was lost, the server has it");
            code = c;
            SecureZeroMemory(c.data(), c.size() * sizeof(wchar_t));
            return true;
        }
    }
    if (r.status != 200) { err = NetError(r); return false; }
    code = c;
    SecureZeroMemory(c.data(), c.size() * sizeof(wchar_t));
    Log(L"account: new recovery key made, the old one no longer works");
    return true;
}

// A date inside a sentence ("last seen yesterday"): ShortDate starts "Yesterday" with a capital.
static std::wstring DateInText(double epoch) {
    std::wstring s = store::ShortDate(epoch);
    if (s == T(L"Gestern", L"Yesterday") && !s.empty()) s[0] = (wchar_t)(uintptr_t)CharLowerW((LPWSTR)(uintptr_t)s[0]);
    return s;
}

struct Overview {
    struct Dev { std::wstring name; double seen = 0; bool current = false; };
    std::vector<Dev> devs;
    double created = 0, pwChanged = 0, recChanged = 0;
};
static bool FetchOverview(Overview& o, std::wstring& err) {
    Acct a;
    { std::lock_guard<std::mutex> l(g_mx); a = g_acct; }
    if (!a.in) { err = T(L"Nicht angemeldet", L"Not signed in"); return false; }
    net::Response r = Call(L"POST", L"/api/auth", "{\"action\":\"me\"}", a.token);
    if (r.status == 401) { SignedOutRemotely(); err = T(L"Dieser PC wurde abgemeldet. Bitte melde dich wieder an.", L"This PC was signed out. Please sign in again."); return false; }
    if (r.status != 200) { err = NetError(r); return false; }
    size_t arr = r.body.find("\"items\"");
    std::string head = arr == std::string::npos ? r.body : r.body.substr(0, arr);   // the account's own fields come first
    o.created = IsoTime(net::JsonGet(head, "created"));
    o.pwChanged = IsoTime(net::JsonGet(head, "pwChanged"));
    o.recChanged = IsoTime(net::JsonGet(head, "recChanged"));
    for (auto& d : net::JsonArrayObjects(r.body, "devices")) {
        Overview::Dev v;
        v.name = Utf8ToWide(net::JsonGet(d, "device"));
        v.seen = IsoTime(net::JsonGet(d, "lastSeen"));
        v.current = d.find("\"current\":true") != std::string::npos;
        o.devs.push_back(v);
    }
    return true;
}

// When the recovery key was last replaced (0: never, or the server cannot be asked).
static double RecChanged() {
    Overview o;
    std::wstring e;
    return FetchOverview(o, e) ? o.recChanged : 0;
}
// The same, false when the server could not be asked.
static bool RecChangedKnown(double& when) {
    Overview o;
    std::wstring e;
    if (!FetchOverview(o, e)) return false;
    when = o.recChanged;
    return true;
}

static bool DoSignOutOthers(std::wstring& err) {
    Acct a;
    { std::lock_guard<std::mutex> l(g_mx); a = g_acct; }
    if (!a.in) return false;
    net::Response r = Call(L"POST", L"/api/auth", "{\"action\":\"logoutall\"}", a.token);
    if (r.status == 401) { SignedOutRemotely(); err = T(L"Dieser PC wurde abgemeldet. Bitte melde dich wieder an.", L"This PC was signed out. Please sign in again."); return false; }
    if (r.status != 200) { err = NetError(r); return false; }
    Log(L"account: all other devices signed out");
    return true;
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

// The recovery key on the clipboard, marked so that Windows clipboard history, the cloud clipboard
// and QuasarOS's own clipboard history leave it out.
static void CopySecret(const std::wstring& s) {
    if (!OpenClipboard(nullptr)) return;
    EmptyClipboard();
    size_t bytes = (s.size() + 1) * sizeof(wchar_t);
    if (HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
        memcpy(GlobalLock(h), s.c_str(), bytes);
        GlobalUnlock(h);
        if (!SetClipboardData(CF_UNICODETEXT, h)) GlobalFree(h);
    }
    static UINT ex = RegisterClipboardFormatW(L"ExcludeClipboardContentFromMonitorProcessing");
    static UINT hist = RegisterClipboardFormatW(L"CanIncludeInClipboardHistory");
    static UINT cloud = RegisterClipboardFormatW(L"CanUploadToCloudClipboard");
    for (UINT f : {ex, hist, cloud}) {
        if (HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, sizeof(DWORD))) {
            *(DWORD*)GlobalLock(h) = 0;
            GlobalUnlock(h);
            if (!SetClipboardData(f, h)) GlobalFree(h);
        }
    }
    CloseClipboard();
}

class AccountApp : public AppWindow {
public:
    int mode = 0;                     // signed out: 0 sign in, 1 create
    int page = 0;                     // signed in: 0 sync, 1 security, 2 devices
    int sheet = 0;                    // 1 change the password, 2 a new recovery key
    TextEdit fEmail, fPw, fPw2;
    TextEdit sOld, sNew, sNew2;       // the sheet's fields
    std::wstring err, sheetErr, notice;
    std::atomic<bool> working{false};
    std::wstring recCode;             // shown once after creating the account or a new key
    bool recNew = false;              // recCode replaces an older key
    bool recConfirmed = false;
    bool fakeIn = false;              // headless pictures
    std::wstring fakeEmail;
    // the account overview from the server (devices, dates)
    Overview ov;
    bool ovLoaded = false;
    std::atomic<bool> ovLoading{false};
    std::wstring ovErr;
    D2D1_RECT_F seg{}, mainBtn{}, forgot{}, syncBtn{}, webBtn{}, outBtn{}, copyBtn{}, doneBtn{}, confirmBox{};
    D2D1_RECT_F pageSeg{}, pwBtn{}, keyBtn{}, othersBtn{}, sheetOk{}, sheetCancel{};
    D2D1_RECT_F rows[5]{};

    AccountApp() {
        key = L"quasaros.account";
        contentW = 540;
        contentH = 645;
        for (TextEdit* e : {&fEmail, &fPw, &fPw2, &sOld, &sNew, &sNew2}) e->multiline = false;
        fPw.password = fPw2.password = sOld.password = sNew.password = sNew2.password = true;
    }
    std::wstring windowTitle() const override { return T(L"QuasarOS-Account", L"QuasarOS Account"); }
    void opened() override {
        err.clear();
        if (!signedIn()) {
            std::lock_guard<std::mutex> l(g_mx);
            if (fEmail.text.empty() && !g_lastEmail.empty()) fEmail.set(g_lastEmail);
        }
        if (!signedIn()) focus(fEmail.text.empty() ? &fEmail : &fPw);
        else if (page != 0) loadOverview();
    }
    void tick() override { if (working || g_busy || ovLoading) invalidate(); }

    bool signedIn() const {
        if (fakeIn) return true;
        std::lock_guard<std::mutex> l(g_mx);
        return g_acct.in;
    }

    void run(std::function<void()> job) { if (g.headless) job(); else std::thread(job).detach(); }

    void loadOverview() {
        if (fakeIn || ovLoading.exchange(true)) return;
        run([this] {
            Overview o;
            std::wstring e;
            bool ok = FetchOverview(o, e);
            OnMain([this, ok, o, e] {
                ovLoading = false;
                if (ok) { ov = o; ovLoaded = true; ovErr.clear(); }
                else ovErr = e;
                invalidate();
            });
        });
    }

    void drawBody(ID2D1DeviceContext* dc, const D2D1_RECT_F& b) override {
        AppPal p = Pal();
        float cx = (b.left + b.right) / 2;
        float y = b.top + S(26);
        for (D2D1_RECT_F* r : {&seg, &mainBtn, &forgot, &syncBtn, &webBtn, &outBtn, &pageSeg, &pwBtn, &keyBtn, &othersBtn}) *r = {};
        for (auto& r : rows) r = {};
        if (!signedIn()) {
            qapps::DrawIcon(dc, L"account", RectF(cx - S(34), y, S(68), S(68)));
            y += S(80);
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
            }
        } else {
            y = b.top + S(18);
            qapps::DrawIcon(dc, L"account", RectF(cx - S(28), y, S(56), S(56)));
            y += S(64);
            std::wstring email = fakeIn ? fakeEmail : Email();
            DrawText(dc, email, Font(S(17), Weight::Bold, true), D2D1::RectF(b.left + S(20), y, b.right - S(20), y + S(24)), p.text, true);
            y += S(24);
            DrawText(dc, TF(L"Angemeldet auf %s", L"Signed in on %s", DeviceName()), Font(S(12.5f), Weight::Regular, true), D2D1::RectF(b.left, y, b.right, y + S(18)), p.sub, true);
            y += S(28);
            pageSeg = RectF(cx - S(200), y, S(400), S(28));
            DrawSegments(dc, pageSeg, {T(L"Synchronisieren", L"Sync"), T(L"Sicherheit", L"Security"), T(L"Geräte", L"Devices")}, page);
            y += S(44);
            if (page == 0) drawSync(dc, b, y);
            else if (page == 1) drawSecurity(dc, b, y);
            else drawDevices(dc, b, y);
        }
        if (sheet) drawSheet(dc, b);
        if (!recCode.empty()) drawRecovery(dc, b);
    }

    void drawSync(ID2D1DeviceContext* dc, const D2D1_RECT_F& b, float y) {
        AppPal p = Pal();
        float cx = (b.left + b.right) / 2;
        bool errNow;
        std::wstring st = StatusText();
        { std::lock_guard<std::mutex> l(g_mx); errNow = g_statusError; }
        if (fakeIn) { st = TF(L"Synchronisiert um %s", L"Synced at %s", store::TimeText(store::Now())); errNow = false; }
        Wrapped(dc, st, S(12.5f), D2D1::RectF(cx - S(220), y, cx + S(220), y + S(34)), errNow ? Hex(0xFF3B30) : p.sub, true);
        y += S(36);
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

    // One card: title, text lines, a button at the bottom. Returns the button rectangle.
    D2D1_RECT_F infoCard(ID2D1DeviceContext* dc, float cx, float& y, const std::wstring& title, const std::wstring& text, const std::wstring& when,
                     const std::wstring& button, bool enabled) {
        AppPal p = Pal();
        float x = cx - S(220), w = S(440), pad = S(16);
        float textH = MeasureText(text, EditFont(S(12), true), w - 2 * pad).height;
        float h = S(14) + S(22) + textH + S(8) + (when.empty() ? 0 : S(20)) + S(8) + S(30) + S(14);
        D2D1_RECT_F c = RectF(x, y, w, h);
        dc->FillRoundedRectangle(D2D1::RoundedRect(c, S(10), S(10)), Brush(dc, p.card));
        float ty = y + S(14);
        DrawText(dc, title, Font(S(14), Weight::Semibold), D2D1::RectF(x + pad, ty, x + w - pad, ty + S(22)), p.text, true);
        ty += S(22);
        Wrapped(dc, text, S(12), D2D1::RectF(x + pad, ty, x + w - pad, ty + textH + S(2)), p.sub, false);
        ty += textH + S(8);
        if (!when.empty()) {
            DrawText(dc, when, Font(S(12)), D2D1::RectF(x + pad, ty, x + w - pad, ty + S(20)), p.sub, true);
            ty += S(20);
        }
        ty += S(8);
        float bw = MeasureText(button, Font(S(13))).width + S(32);
        D2D1_RECT_F btn = RectF(x + pad, ty, std::min(bw, w - 2 * pad), S(30));
        DrawPushButton(dc, btn, button, false, hot(btn), enabled);
        y += h + S(14);
        return btn;
    }

    void drawSecurity(ID2D1DeviceContext* dc, const D2D1_RECT_F& b, float y) {
        AppPal p = Pal();
        float cx = (b.left + b.right) / 2;
        bool busy = working || sheet;
        std::wstring pwWhen, recWhen;
        if (ovLoaded) {
            pwWhen = ov.pwChanged > 0 ? TF(L"Zuletzt geändert: %s", L"Last changed: %s", DateInText(ov.pwChanged))
                                      : T(L"Seit dem Erstellen des Accounts nicht geändert.", L"Not changed since the account was created.");
            recWhen = ov.recChanged > 0 ? TF(L"Erneuert: %s", L"Renewed: %s", DateInText(ov.recChanged))
                                        : T(L"Der Schlüssel vom Erstellen des Accounts gilt.", L"The key from creating the account is in use.");
        }
        pwBtn = infoCard(dc, cx, y, T(L"Passwort", L"Password"),
                     T(L"Ein neues Passwort meldet alle anderen Geräte ab. Sie brauchen danach das neue Passwort; deine Daten bleiben, wie sie sind.",
                       L"A new password signs out all other devices. They need the new password afterwards; your data stays as it is."),
                     pwWhen, T(L"Passwort ändern …", L"Change Password…"), !busy);
        keyBtn = infoCard(dc, cx, y, T(L"Wiederherstellungsschlüssel", L"Recovery Key"),
                      T(L"Damit setzt du das Passwort zurück, wenn du es vergessen hast. Wer den Schlüssel und deine E-Mail kennt, kann deine Daten lesen: bewahre ihn offline auf und gib ihn nie weiter. Ein neuer Schlüssel macht den alten sofort ungültig.",
                        L"It resets the password if you forget it. Anyone who knows the key and your email can read your data: keep it offline and never share it. A new key makes the old one invalid at once."),
                      recWhen, T(L"Neuen Schlüssel erstellen …", L"Create New Key…"), !busy);
        if (!notice.empty()) Wrapped(dc, notice, S(12.5f), D2D1::RectF(cx - S(220), y, cx + S(220), y + S(36)), Hex(0x34C759), true);
        else if (!ovErr.empty()) Wrapped(dc, ovErr, S(12.5f), D2D1::RectF(cx - S(220), y, cx + S(220), y + S(36)), Hex(0xFF3B30), true);
    }

    void drawDevices(ID2D1DeviceContext* dc, const D2D1_RECT_F& b, float y) {
        AppPal p = Pal();
        float cx = (b.left + b.right) / 2;
        const int maxRows = 7;
        int n = std::min((int)ov.devs.size(), maxRows);
        float rowH = S(42);
        D2D1_RECT_F c = RectF(cx - S(220), y, S(440), S(36) + std::max(1, n) * rowH + (ov.devs.size() > (size_t)maxRows ? S(26) : 0));
        dc->FillRoundedRectangle(D2D1::RoundedRect(c, S(10), S(10)), Brush(dc, p.card));
        DrawText(dc, T(L"Angemeldete Geräte", L"Signed-in Devices"), Font(S(12), Weight::Semibold), D2D1::RectF(c.left + S(16), c.top + S(10), c.right - S(16), c.top + S(28)), p.sub, true);
        float ry = c.top + S(36);
        if (!ovLoaded) {
            std::wstring s = !ovErr.empty() ? ovErr : T(L"Wird geladen …", L"Loading…");
            DrawText(dc, s, Font(S(13)), D2D1::RectF(c.left + S(16), ry, c.right - S(16), ry + rowH), ovErr.empty() ? p.sub : Hex(0xFF3B30), true);
        }
        for (int i = 0; i < n; ++i) {
            auto& d = ov.devs[i];
            if (i) dc->DrawLine(D2D1::Point2F(c.left + S(16), ry), D2D1::Point2F(c.right - S(16), ry), Brush(dc, p.sep), 1.0f);
            std::wstring name = d.name.empty() ? L"?" : d.name;
            IDWriteTextFormat* f = Font(S(13.5f));
            float nw = std::min(MeasureText(name, f).width, S(220));
            DrawText(dc, name, f, D2D1::RectF(c.left + S(16), ry, c.left + S(16) + nw + S(2), ry + rowH), p.text, true);
            if (d.current) {
                std::wstring tag = T(L"dieser PC", L"this PC");
                IDWriteTextFormat* tf = Font(S(11), Weight::Semibold, true);
                float tw = MeasureText(tag, tf).width + S(14);
                D2D1_RECT_F tr = RectF(c.left + S(24) + nw, ry + (rowH - S(18)) / 2, tw, S(18));
                D2D1_COLOR_F ac = Accent();
                ac.a = 0.16f;
                dc->FillRoundedRectangle(D2D1::RoundedRect(tr, S(9), S(9)), Brush(dc, ac));
                DrawText(dc, tag, tf, tr, Accent(), true);
            }
            std::wstring seen = d.seen > 0 ? TF(L"zuletzt %s", L"last seen %s", DateInText(d.seen)) : L"";
            IDWriteTextFormat* sf = Font(S(12));
            float sw = MeasureText(seen, sf).width;
            DrawText(dc, seen, sf, D2D1::RectF(c.right - S(16) - sw - S(2), ry, c.right - S(16), ry + rowH), p.sub, true);
            ry += rowH;
        }
        if (ov.devs.size() > (size_t)maxRows)
            DrawText(dc, TF(L"und %s weitere", L"and %s more", std::to_wstring(ov.devs.size() - maxRows)), Font(S(12)), D2D1::RectF(c.left + S(16), ry, c.right - S(16), ry + S(22)), p.sub, true);
        y = c.bottom + S(16);
        std::wstring t = T(L"Alle anderen Geräte abmelden", L"Sign Out All Other Devices");
        othersBtn = RectF(cx - S(220), y, MeasureText(t, Font(S(13))).width + S(32), S(30));
        DrawPushButton(dc, othersBtn, t, false, hot(othersBtn), !working && ov.devs.size() > 1);
        y += S(44);
        Wrapped(dc, T(L"Auch Anmeldungen auf der Website stehen hier. Abgemeldete Geräte behalten ihre Daten und synchronisieren erst wieder nach einer neuen Anmeldung.",
                      L"Sign-ins on the website are listed here too. Signed-out devices keep their data and sync again only after a new sign-in."),
                S(11.5f), D2D1::RectF(cx - S(220), y, cx + S(220), y + S(40)), p.sub, false);
        if (!notice.empty()) Wrapped(dc, notice, S(12.5f), D2D1::RectF(cx - S(220), y + S(44), cx + S(220), y + S(80)), Hex(0x34C759), false);
    }

    std::vector<TextEdit*> sheetFields() {
        if (sheet == 1) return {&sOld, &sNew, &sNew2};
        if (sheet == 2) return {&sOld};
        return {};
    }

    void drawSheet(ID2D1DeviceContext* dc, const D2D1_RECT_F& b) {
        AppPal p = Pal();
        dc->FillRectangle(b, Brush(dc, Rgba(0, 0, 0, g.dark ? 0.45f : 0.25f)));
        float W = S(420);
        float x0 = (b.left + b.right - W) / 2, x = x0 + S(24), w = W - S(48);
        std::wstring title = sheet == 1 ? T(L"Passwort ändern", L"Change Password") : T(L"Neuer Wiederherstellungsschlüssel", L"New Recovery Key");
        std::wstring text = sheet == 1
            ? T(L"Alle anderen Geräte werden abgemeldet und brauchen danach das neue Passwort. Der Wiederherstellungsschlüssel bleibt gültig.",
                L"All other devices are signed out and need the new password afterwards. The recovery key stays valid.")
            : T(L"Der alte Schlüssel funktioniert danach nicht mehr. Deine Daten und dein Passwort bleiben, wie sie sind.",
                L"The old key stops working afterwards. Your data and your password stay as they are.");
        float textH = MeasureText(text, EditFont(S(12), true), w).height;
        int nf = (int)sheetFields().size();
        float H = S(20) + S(30) + textH + S(14) + nf * S(40) + (sheetErr.empty() ? 0 : S(38)) + S(16) + S(30) + S(20);
        D2D1_RECT_F box = RectF(x0, b.top + S(70), W, H);
        dc->FillRoundedRectangle(D2D1::RoundedRect(box, S(12), S(12)), Brush(dc, g.dark ? Hex(0x2C2C2E) : Hex(0xFFFFFF)));
        dc->DrawRoundedRectangle(D2D1::RoundedRect(box, S(12), S(12)), Brush(dc, p.border), 1.0f);
        float y = box.top + S(20);
        DrawText(dc, title, Font(S(16), Weight::Bold), D2D1::RectF(x, y, x + w, y + S(24)), p.text, true);
        y += S(30);
        Wrapped(dc, text, S(12), D2D1::RectF(x, y, x + w, y + textH + S(2)), p.sub, false);
        y += textH + S(14);
        if (sheet == 1) {
            DrawField(dc, RectF(x, y, w, S(30)), sOld, T(L"Aktuelles Passwort", L"Current password"), 13);
            y += S(40);
            DrawField(dc, RectF(x, y, w, S(30)), sNew, T(L"Neues Passwort", L"New password"), 13);
            y += S(40);
            DrawField(dc, RectF(x, y, w, S(30)), sNew2, T(L"Neues Passwort wiederholen", L"Repeat new password"), 13);
            y += S(40);
        } else {
            DrawField(dc, RectF(x, y, w, S(30)), sOld, T(L"Passwort", L"Password"), 13);
            y += S(40);
        }
        if (!sheetErr.empty()) {
            Wrapped(dc, sheetErr, S(12), D2D1::RectF(x, y, x + w, y + S(34)), Hex(0xFF3B30), false);
            y += S(38);
        }
        y += S(16) - S(10);
        std::wstring okText = working ? T(L"Einen Moment …", L"One moment…") : sheet == 1 ? T(L"Ändern", L"Change") : T(L"Erstellen", L"Create");
        std::wstring cancel = T(L"Abbrechen", L"Cancel");
        float okW = std::max(S(110), MeasureText(okText, Font(S(13))).width + S(32)), caW = std::max(S(110), MeasureText(cancel, Font(S(13))).width + S(32));
        sheetOk = RectF(box.right - S(24) - okW, y, okW, S(30));
        sheetCancel = RectF(sheetOk.left - S(10) - caW, y, caW, S(30));
        bool can = !working && !sOld.text.empty() && (sheet == 2 || (!sNew.text.empty() && !sNew2.text.empty()));
        DrawPushButton(dc, sheetCancel, cancel, false, hot(sheetCancel), !working);
        DrawPushButton(dc, sheetOk, okText, true, hot(sheetOk), can);
    }

    void drawRecovery(ID2D1DeviceContext* dc, const D2D1_RECT_F& b) {
        AppPal p = Pal();
        dc->FillRectangle(b, Brush(dc, Rgba(0, 0, 0, g.dark ? 0.45f : 0.25f)));
        float W = S(440), H = S(330);
        D2D1_RECT_F box = RectF((b.left + b.right - W) / 2, b.top + S(60), W, H);
        dc->FillRoundedRectangle(D2D1::RoundedRect(box, S(12), S(12)), Brush(dc, g.dark ? Hex(0x2C2C2E) : Hex(0xFFFFFF)));
        dc->DrawRoundedRectangle(D2D1::RoundedRect(box, S(12), S(12)), Brush(dc, p.border), 1.0f);
        float x = box.left + S(24), w = W - S(48), y = box.top + S(20);
        DrawText(dc, recNew ? T(L"Dein neuer Wiederherstellungsschlüssel", L"Your New Recovery Key") : T(L"Dein Wiederherstellungsschlüssel", L"Your Recovery Key"),
                 Font(S(16), Weight::Bold), D2D1::RectF(x, y, x + w, y + S(24)), p.text, true);
        y += S(30);
        Wrapped(dc, recNew ? T(L"Der alte Schlüssel gilt nicht mehr. Schreib diesen auf und bewahre ihn offline auf, nicht in Chats oder Mails. Er wird nur dieses eine Mal angezeigt.",
                               L"The old key is no longer valid. Write this one down and keep it offline, not in chats or emails. It is shown only this once.")
                           : T(L"Schreib ihn auf und bewahre ihn sicher auf. Wenn du das Passwort vergisst, kommst du nur mit diesem Schlüssel wieder an deine Daten. Er wird nur dieses eine Mal angezeigt.",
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
        run([this, email, pw, m] {
            std::wstring e, code;
            bool ok = m == 0 ? DoSignIn(email, pw, e) : DoRegister(email, pw, code, e);
            OnMain([this, ok, e, code] {
                working = false;
                if (!ok) { err = e; invalidate(); return; }
                SaveAcct();
                fPw.set(L""); fPw2.set(L"");
                focus(nullptr);
                page = 0;
                ovLoaded = false;
                notice.clear();
                if (!code.empty()) { recCode = code; recNew = false; recConfirmed = false; }
                Log(L"account: %s", code.empty() ? L"signed in" : L"account created");
                SyncAsync();
                invalidate();
            });
        });
    }

    void openSheet(int s) {
        sheet = s;
        sheetErr.clear();
        notice.clear();
        for (TextEdit* e : {&sOld, &sNew, &sNew2}) e->set(L"");
        focus(&sOld);
    }
    void closeSheet() {
        if (working) return;
        for (TextEdit* e : {&sOld, &sNew, &sNew2}) { SecureZeroMemory(e->text.data(), e->text.size() * sizeof(wchar_t)); e->set(L""); }
        sheet = 0;
        sheetErr.clear();
        focus(nullptr);
    }
    void submitSheet() {
        if (working || !sheet) return;
        sheetErr.clear();
        std::wstring oldPw = sOld.text, newPw = sNew.text;
        if (oldPw.empty()) return;
        if (sheet == 1) {
            if (newPw.size() < 8) { sheetErr = T(L"Das Passwort braucht mindestens 8 Zeichen.", L"The password needs at least 8 characters."); return; }
            if (newPw != sNew2.text) { sheetErr = T(L"Die Passwörter stimmen nicht überein.", L"The passwords do not match."); return; }
            if (newPw == oldPw) { sheetErr = T(L"Das neue Passwort ist dasselbe wie das alte.", L"The new password is the same as the old one."); return; }
        }
        working = true;
        int s = sheet;
        run([this, s, oldPw, newPw] {
            std::wstring e, code;
            bool ok = s == 1 ? DoChangePassword(oldPw, newPw, e) : DoNewRecoveryKey(oldPw, code, e);
            OnMain([this, s, ok, e, code] {
                working = false;
                if (!ok) {
                    sheetErr = e;
                    if (!signedIn()) closeSheet();
                    invalidate();
                    return;
                }
                closeSheet();
                if (s == 1) notice = T(L"Das Passwort ist geändert. Alle anderen Geräte sind abgemeldet.", L"The password is changed. All other devices are signed out.");
                else {
                    notice = T(L"Der neue Wiederherstellungsschlüssel gilt. Der alte funktioniert nicht mehr.", L"The new recovery key is in use. The old one no longer works.");
                    recCode = code;
                    recNew = true;
                    recConfirmed = false;
                }
                ovLoaded = false;
                loadOverview();
                invalidate();
            });
        });
    }

    void signOutOthers() {
        if (working) return;
        working = true;
        notice.clear();
        run([this] {
            std::wstring e;
            bool ok = DoSignOutOthers(e);
            OnMain([this, ok, e] {
                working = false;
                if (ok) notice = T(L"Alle anderen Geräte sind abgemeldet.", L"All other devices are signed out.");
                else ovErr = e;
                loadOverview();
                invalidate();
            });
        });
    }

    void down(float px, float py, int button) override {
        if (button != 0) return;
        if (!recCode.empty()) {
            if (PtIn(copyBtn, px, py)) CopySecret(recCode);
            else if (PtIn(confirmBox, px, py)) recConfirmed = !recConfirmed;
            else if (PtIn(doneBtn, px, py) && recConfirmed) { SecureZeroMemory(recCode.data(), recCode.size() * sizeof(wchar_t)); recCode.clear(); }
            return;
        }
        if (sheet) {
            for (TextEdit* e : sheetFields())
                if (PtIn(e->box, px, py)) { focus(e); e->mouseDown(px, py, false); return; }
            if (PtIn(sheetOk, px, py)) submitSheet();
            else if (PtIn(sheetCancel, px, py)) closeSheet();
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
        int pg = SegmentAt(pageSeg, 3, px, py);
        if (pg >= 0) {
            if (pg != page) { page = pg; notice.clear(); if (page != 0 && !ovLoaded) loadOverview(); }
            return;
        }
        if (page == 1) {
            if (PtIn(pwBtn, px, py) && !working) openSheet(1);
            else if (PtIn(keyBtn, px, py) && !working) openSheet(2);
            return;
        }
        if (page == 2) {
            if (PtIn(othersBtn, px, py) && ov.devs.size() > 1) signOutOthers();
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
            out.action = [this] { SignOut(); fakeIn = false; page = 0; ovLoaded = false; ov = Overview(); notice.clear(); invalidate(); };
            m.push_back(out);
            popup(m, outBtn.left, outBtn.bottom + S(4));
        }
    }

    bool tabOrder(std::vector<TextEdit*> order) {
        size_t i = 0;
        while (i < order.size() && order[i] != focused) ++i;
        bool back = GetKeyState(VK_SHIFT) < 0;
        focus(order[(i + (back ? order.size() - 1 : 1)) % order.size()]);
        return true;
    }

    bool keyDown(UINT vk) override {
        if (!recCode.empty()) return vk != VK_TAB;
        if (sheet) {
            if (vk == VK_RETURN) { submitSheet(); return true; }
            if (vk == VK_ESCAPE) { closeSheet(); return true; }
            if (vk == VK_TAB) return tabOrder(sheetFields());
            return false;
        }
        if (signedIn()) return false;
        if (vk == VK_RETURN) { submit(); return true; }
        if (vk == VK_TAB) {
            std::vector<TextEdit*> order{&fEmail, &fPw};
            if (mode == 1) order.push_back(&fPw2);
            return tabOrder(order);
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
    if (HWND w = g_msgWnd.exchange(nullptr)) DestroyWindow(w);
}

void Open(const std::wstring&) {
    if (!g_started) Start();
    if (!g_app) g_app = new AccountApp();
    g_app->openApp();
}
bool IsOpen() { return g_app && g_app->isOpen(); }
void Close() { if (g_app) g_app->closeApp(); }
HWND Window() { return g_app ? g_app->hwnd : nullptr; }

// ---- sync self-test: two PCs in two folders against the server in memory (headless only) --------
static void SyncSelfTest(const std::wstring& outFile) {
    std::string report;
    int pass = 0, fail = 0;
    auto ok = [&](bool c, const char* name) { report += std::string(c ? "  ok  " : "FAIL  ") + name + "\n"; c ? ++pass : ++fail; };
    std::wstring realDir = g.dataDir, root = realDir + L"\\synctest";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    CreateDirectoryW(root.c_str(), nullptr);
    CreateDirectoryW((root + L"\\A").c_str(), nullptr);
    CreateDirectoryW((root + L"\\B").c_str(), nullptr);
    Acct test;
    test.email = L"sync@test.invalid";
    test.token = "fake";
    for (int i = 0; i < 32; ++i) test.mk[i] = (uint8_t)(i * 7 + 3);
    test.in = true;
    auto pc = [&](wchar_t which) {
        g.dataDir = root + L"\\" + std::wstring(1, which);
        std::lock_guard<std::mutex> l(g_mx);
        g_acct = test;
    };
    auto put = [&](const wchar_t* name, const std::string& text) { WriteBytes(g.dataDir + L"\\" + name, text); };
    auto get = [&](const wchar_t* name) { return ReadBytes(g.dataDir + L"\\" + name); };
    auto has = [](const std::string& text, const std::string& part) { return text.find(part) != std::string::npos; };
    auto server = [&](const std::string& name) {
        std::string plain;
        if (!g_fake.count(name) || !Open(test.mk.data(), g_fake[name].blob, name, plain)) return std::string();
        return plain;
    };
    auto serverSet = [&](const std::string& name, const std::string& text) {
        g_fake[name] = FakeItem{(g_fake.count(name) ? g_fake[name].version : 0) + 1, Seal(test.mk.data(), text, name)};
    };
    auto pinsContiguous = [](const std::string& dock) {
        Map m = ParseIni(dock);
        int n = 0;
        for (auto& kv : m) if (kv.first.rfind(L"pin.", 0) == 0) ++n;
        for (int i = 1; i <= n; ++i) if (!m.count(L"pin." + std::to_wstring(i))) return false;
        return n > 0;
    };
    g_fake.clear();
    g_fakeOn = true;

    // 1. the first PC uploads, the second gets everything; device settings stay where they are
    pc(L'A');
    put(L"notes.txt", "N\tn1\tdefault\t0\t100\t100\t0\tEins\n");
    put(L"settings.ini", "accent=1\naiModel=pc-a\nx=1\n");
    put(L"dock.ini", "pin.1=a\npin.2=b\n");
    SyncNow();
    ok(has(server("notes.txt"), "Eins") && !has(server("settings.ini"), "aiModel"), "first PC uploads, without its device settings");
    pc(L'B');
    put(L"settings.ini", "aiModel=pc-b\n");
    SyncNow();
    ok(has(get(L"notes.txt"), "\tEins\n") && has(get(L"settings.ini"), "accent=1") && has(get(L"settings.ini"), "aiModel=pc-b"),
       "second PC gets notes and settings, keeps its own device settings");

    // 2. both PCs change different records
    pc(L'A');
    put(L"notes.txt", "N\tn1\tdefault\t0\t100\t200\t0\tEins geaendert\n");
    pc(L'B');
    put(L"notes.txt", get(L"notes.txt") + "N\tn2\tdefault\t0\t150\t150\t0\tZwei\n");
    pc(L'A'); SyncNow();
    pc(L'B'); SyncNow();
    pc(L'A'); SyncNow();
    std::string na = get(L"notes.txt");
    pc(L'B');
    std::string nb = get(L"notes.txt");
    ok(has(na, "Eins geaendert") && has(na, "Zwei") && Canon(kFiles[5], SyncText(kFiles[5], na)) == Canon(kFiles[5], SyncText(kFiles[5], nb)),
       "changes to different notes on two PCs both arrive");

    // 3. a conflict on upload (409) merges against the version this PC already had
    pc(L'B');
    put(L"settings.ini", "accent=2\naiModel=pc-b\nx=1\n");
    SyncNow();                                                   // the account has accent=2
    pc(L'A');
    put(L"settings.ini", "accent=1\naiModel=pc-a\nx=1\ny=1\n");  // A adds y, still accent=1
    g_fakeBeforePut = [&](const std::string& n) {                // B changes accent again meanwhile
        if (n != "settings.ini") return;
        std::string t = server("settings.ini");
        size_t at = t.find("accent=2");
        if (at != std::string::npos) t.replace(at, 8, "accent=3");
        serverSet("settings.ini", t);
    };
    SyncNow();
    g_fakeBeforePut = nullptr;
    std::string sa = get(L"settings.ini");
    ok(has(sa, "accent=3") && has(sa, "y=1") && has(server("settings.ini"), "accent=3") && has(server("settings.ini"), "y=1"),
       "a newer change that arrives during the upload wins over the older one");

    // 4. the Dock's numbered pins are merged as a whole: no gaps, no mix
    pc(L'A');
    put(L"dock.ini", "pin.1=a\npin.2=b\npin.3=c\n");
    SyncNow();
    pc(L'B');
    SyncNow();                                                   // both: a b c
    put(L"dock.ini", "pin.1=a\npin.2=c\n");                      // B removes b (the Dock numbers again)
    pc(L'A');
    put(L"dock.ini", "pin.1=a\npin.2=b\npin.3=c\npin.4=e\n");    // A adds e
    pc(L'B'); SyncNow();
    pc(L'A'); SyncNow();
    std::string da = get(L"dock.ini");
    pc(L'B'); SyncNow();
    std::string db = get(L"dock.ini");
    ok(pinsContiguous(da) && pinsContiguous(db) && ParseIni(da) == ParseIni(db), "Dock pins stay a complete list on both PCs");

    // 5. a settings file that lost every key is filled again, not taken for "delete everything"
    pc(L'A');
    put(L"settings.ini", "");
    SyncNow();
    ok(has(get(L"settings.ini"), "accent=") && has(server("settings.ini"), "accent="), "an emptied settings file is refilled from the account");

    // 6. calendar: when a subscription was fetched stays on each PC
    pc(L'A');
    put(L"calendar.txt", "C\tc1\tWork\t0A84FF\t\t100\t0\t1\t111\n");
    SyncNow();
    ok(has(server("calendar.txt"), "\t1\t0\n") && has(get(L"calendar.txt"), "\t111\n"), "the fetch time is not uploaded");
    pc(L'B');
    SyncNow();
    put(L"calendar.txt", "C\tc1\tWork\t0A84FF\t\t100\t0\t1\t222\n");
    int v0 = g_fake["calendar.txt"].version;
    SyncNow();
    pc(L'A');
    SyncNow();
    ok(g_fake["calendar.txt"].version == v0 && has(get(L"calendar.txt"), "\t111\n"), "another PC's fetch changes nothing here");

    // 6b. a base left by 3.0.0 still holds this PC's fetch time: one sync settles it, no rewrite after rewrite
    pc(L'A');
    {
        const SyncFile* cal = nullptr;
        for (auto& f : kFiles) if (IsCalFile(f)) cal = &f;
        std::string raw = get(L"calendar.txt");
        WriteBytes(BasePath(*cal), raw);
        KeyFile st = LoadState();
        st.set(L"hash.calendar.txt", Utf8ToWide(HashText(Canon(*cal, raw))));
        SaveState(st);
        int vBefore = g_fake["calendar.txt"].version;
        SyncNow();
        WIN32_FILE_ATTRIBUTE_DATA t1{}, t2{};
        GetFileAttributesExW((g.dataDir + L"\\calendar.txt").c_str(), GetFileExInfoStandard, &t1);
        Sleep(30);
        SyncNow();
        GetFileAttributesExW((g.dataDir + L"\\calendar.txt").c_str(), GetFileExInfoStandard, &t2);
        ok(!has(ReadBytes(BasePath(*cal)), "\t111") && CompareFileTime(&t1.ftLastWriteTime, &t2.ftLastWriteTime) == 0 &&
           has(get(L"calendar.txt"), "\t111\n") && g_fake["calendar.txt"].version == vBefore,
           "a 3.0.0 base with a fetch time settles after one sync");
    }

    // 7. signing out and in again keeps what was changed in between
    pc(L'A');
    SyncNow();
    SignOut();
    put(L"notes.txt", "N\tn1\tdefault\t0\t100\t300\t0\tEins offline\nN\tn2\tdefault\t0\t150\t150\t0\tZwei\n");
    pc(L'A');                                                    // signed in again
    SyncNow();
    ok(has(get(L"notes.txt"), "Eins offline") && has(server("notes.txt"), "Eins offline"), "changes made while signed out are kept");

    // 8. a file that cannot be replaced right now: nothing moves ahead, nothing gets lost
    pc(L'A');
    put(L"notes.txt", get(L"notes.txt") + "N\tn3\tdefault\t0\t160\t160\t0\tDrei\n");
    SyncNow();
    pc(L'B');
    int verB = LoadState().geti(L"ver.notes.txt", 0);
    HANDLE lock = CreateFileW((g.dataDir + L"\\notes.txt").c_str(), GENERIC_READ, FILE_SHARE_READ, nullptr, OPEN_EXISTING, 0, nullptr);
    SyncNow();
    ok(LoadState().geti(L"ver.notes.txt", 0) == verB && !has(get(L"notes.txt"), "Drei"), "a locked file leaves the sync state alone");
    if (lock != INVALID_HANDLE_VALUE) CloseHandle(lock);
    SyncNow();
    std::string after = get(L"notes.txt");
    ok(has(after, "Drei") && has(after, "Eins offline") && has(after, "Zwei") && has(server("notes.txt"), "Zwei"), "after the lock everything arrives, nothing is deleted");

    // 9. an open note follows the sync and is not saved back with its old text
    pc(L'B');
    SyncNow();
    notes::TestOpenNote(L"n1");
    pc(L'A');
    std::string t = get(L"notes.txt");
    size_t at = t.find("Eins offline");
    if (at != std::string::npos) t.replace(at, 12, "Eins von A");
    at = t.find("\t300\t");
    if (at != std::string::npos) t.replace(at, 5, "\t400\t");
    put(L"notes.txt", t);
    SyncNow();
    pc(L'B');
    SyncNow();
    std::wstring ed = notes::TestEditorText();
    notes::TestCommit();
    ok(ed.find(L"Eins von A") != std::wstring::npos && has(get(L"notes.txt"), "Eins von A"), "an open note shows the synced text and does not save the old one");
    notes::TestType(L"!");
    notes::TestCommit();
    ok(has(get(L"notes.txt"), "Eins von A!"), "typing in the open note is still saved");
    qapps::Close(qapps::KeyFor(L"notes"));

    // back to the real data
    g_fakeOn = false;
    g_fake.clear();
    { std::lock_guard<std::mutex> l(g_mx); g_acct = Acct(); g_status.clear(); g_statusError = false; }
    g.dataDir = realDir;
    notes::Reload();
    reminders::Reload();
    calendar::Reload();
    LoadAcct();
    std::filesystem::remove_all(root, ec);
    report += std::to_string(pass) + " passed, " + std::to_string(fail) + " failed\n";
    WriteBytes(outFile, report);
    Log(L"account: sync self-test %d passed, %d failed", pass, fail);
}

// headless: "demo-out", "demo-create", "demo-in", "demo-key", "demo-sec", "demo-dev", "demo-pw", "demo-rec", "demo-newkey",
// "crypto <file>", "register <email> <pw>", "signin <email> <pw>", "sync", "signout", "status", "server <url>",
// "me", "changepw <old> <new>", "rekey <pw> [<file for the key>]", "others"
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
    } else if (op == L"demo-in" || op == L"demo-key" || op == L"demo-sec" || op == L"demo-dev" || op == L"demo-pw" || op == L"demo-rec" || op == L"demo-newkey") {
        g_app->openApp();
        g_app->fakeIn = true;
        g_app->fakeEmail = L"anna@example.com";
        g_app->recCode.clear();
        g_app->sheet = 0;
        g_app->notice.clear();
        double now = store::Now();
        g_app->ov = Overview();
        g_app->ov.created = now - 86400 * 40;
        g_app->ov.recChanged = now - 3600 * 2;
        g_app->ov.devs = {{DeviceName(), now, true}, {L"LAPTOP-ANNA", now - 3600 * 5, false}, {L"Browser", now - 86400 * 3, false}};
        g_app->ovLoaded = true;
        g_app->page = op == L"demo-sec" || op == L"demo-pw" || op == L"demo-rec" || op == L"demo-newkey" ? 1 : op == L"demo-dev" ? 2 : 0;
        if (op == L"demo-pw" || op == L"demo-rec") {
            g_app->openSheet(op == L"demo-pw" ? 1 : 2);
            g_app->sOld.set(L"altes passwort");
            if (op == L"demo-pw") { g_app->sNew.set(L"neues passwort"); g_app->sNew2.set(L"neues pass"); g_app->sheetErr = T(L"Die Passwörter stimmen nicht überein.", L"The passwords do not match."); }
            g_app->focus(nullptr);
        }
        if (op == L"demo-key" || op == L"demo-newkey") { g_app->recCode = L"K7QM-2XRD-PL4Z-VN6B-HT3W-9EJC-YS5A-GF2U"; g_app->recNew = op == L"demo-newkey"; }
    } else if (op == L"me") {
        Overview o;
        std::wstring e;
        bool ok = FetchOverview(o, e);
        Log(L"account: overview %s, %d devices, password changed %s, recovery key renewed %s", ok ? L"ok" : e.c_str(), (int)o.devs.size(),
            o.pwChanged > 0 ? L"yes" : L"no", o.recChanged > 0 ? L"yes" : L"no");
    } else if (op == L"changepw") {
        std::wstring e;
        bool ok = DoChangePassword(a1, a2, e);
        Log(L"account: changepw %s%s", ok ? L"ok" : L"failed: ", ok ? L"" : e.c_str());
    } else if (op == L"rekey") {
        std::wstring e, code;
        bool ok = DoNewRecoveryKey(a1, code, e);
        // the key itself is written only to the file named as the second argument (tests read it from there)
        if (ok && !a2.empty()) WriteBytes(a2, WideToUtf8(code));
        Log(L"account: rekey %s%s", ok ? L"ok" : L"failed: ", ok ? L"" : e.c_str());
    } else if (op == L"synctest") {
        SyncSelfTest(a1);
    } else if (op == L"others") {
        std::wstring e;
        bool ok = DoSignOutOthers(e);
        Log(L"account: others %s%s", ok ? L"ok" : L"failed: ", ok ? L"" : e.c_str());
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
    } else if (op == L"header") {
        g_testHeader = cmd.size() > 7 ? cmd.substr(7) : L"";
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
