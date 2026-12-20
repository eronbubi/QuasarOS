// QuasarOS - Quasar Intelligence: Ollama client, status, model download, text helpers.
#include "ai.h"
#include <winhttp.h>
#include <thread>
#include <mutex>
#include <map>

#pragma comment(lib, "winhttp.lib")

namespace q {

std::function<void(int, const std::wstring&)> AiTimerHook;
bool g_aiDryRun = false;
static std::atomic<int> g_busy{0};
int AiBusyCount() { return g_busy; }

// ---- Settings ---------------------------------------------------------------------
bool AiEnabled() { return SettingI(L"aiEnabled", 1) != 0; }

std::wstring AiModel() {
    KeyFile k;
    k.load(SettingsPath());
    std::wstring m = AiTrim(k.get(L"aiModel", kAiDefaultModel));
    return m.empty() ? kAiDefaultModel : m;
}

void AiSetModel(const std::wstring& m) {
    KeyFile k;
    k.load(SettingsPath());
    k.set(L"aiModel", m);
    k.save(SettingsPath());
}

// ---- Minimal JSON -----------------------------------------------------------------
struct JVal {
    enum Type { Null, Bool, Num, Str, Arr, Obj } t = Null;
    bool b = false;
    double n = 0;
    std::string s;                                    // UTF-8
    std::vector<JVal> a;
    std::vector<std::pair<std::string, JVal>> o;
    const JVal* get(const char* k) const {
        if (t != Obj) return nullptr;
        for (auto& [key, v] : o)
            if (key == k) return &v;
        return nullptr;
    }
    std::string str(const char* k) const { auto* v = get(k); return v && v->t == Str ? v->s : std::string(); }
    double num(const char* k) const { auto* v = get(k); return v && v->t == Num ? v->n : 0.0; }
    bool flag(const char* k) const { auto* v = get(k); return v && v->t == Bool && v->b; }
};

struct JParser {
    const char* p;
    const char* end;
    void ws() { while (p < end && (*p == ' ' || *p == '\t' || *p == '\n' || *p == '\r')) ++p; }
    static void put(std::string& out, uint32_t cp) {
        if (cp < 0x80) out += (char)cp;
        else if (cp < 0x800) { out += (char)(0xC0 | (cp >> 6)); out += (char)(0x80 | (cp & 0x3F)); }
        else if (cp < 0x10000) { out += (char)(0xE0 | (cp >> 12)); out += (char)(0x80 | ((cp >> 6) & 0x3F)); out += (char)(0x80 | (cp & 0x3F)); }
        else {
            out += (char)(0xF0 | (cp >> 18)); out += (char)(0x80 | ((cp >> 12) & 0x3F));
            out += (char)(0x80 | ((cp >> 6) & 0x3F)); out += (char)(0x80 | (cp & 0x3F));
        }
    }
    bool hex4(uint32_t& v) {
        if (end - p < 4) return false;
        v = 0;
        for (int i = 0; i < 4; ++i) {
            char c = *p++;
            v <<= 4;
            if (c >= '0' && c <= '9') v |= c - '0';
            else if (c >= 'a' && c <= 'f') v |= c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') v |= c - 'A' + 10;
            else return false;
        }
        return true;
    }
    bool string(std::string& out) {
        if (p >= end || *p != '"') return false;
        ++p;
        while (p < end && *p != '"') {
            if (*p != '\\') { out += *p++; continue; }
            if (++p >= end) return false;
            char c = *p++;
            switch (c) {
            case 'n': out += '\n'; break;
            case 't': out += '\t'; break;
            case 'r': out += '\r'; break;
            case 'b': out += '\b'; break;
            case 'f': out += '\f'; break;
            case 'u': {
                uint32_t cp;
                if (!hex4(cp)) return false;
                if (cp >= 0xD800 && cp <= 0xDBFF && end - p >= 6 && p[0] == '\\' && p[1] == 'u') {
                    p += 2;
                    uint32_t lo;
                    if (!hex4(lo)) return false;
                    if (lo >= 0xDC00 && lo <= 0xDFFF) cp = 0x10000 + ((cp - 0xD800) << 10) + (lo - 0xDC00);
                }
                put(out, cp);
                break;
            }
            default: out += c; break;   // \" \\ \/
            }
        }
        if (p >= end) return false;
        ++p;
        return true;
    }
    bool value(JVal& v, int depth = 0) {
        if (depth > 64) return false;
        ws();
        if (p >= end) return false;
        char c = *p;
        if (c == '{') {
            v.t = JVal::Obj;
            ++p;
            ws();
            if (p < end && *p == '}') { ++p; return true; }
            for (;;) {
                ws();
                std::string k;
                if (!string(k)) return false;
                ws();
                if (p >= end || *p != ':') return false;
                ++p;
                JVal child;
                if (!value(child, depth + 1)) return false;
                v.o.emplace_back(std::move(k), std::move(child));
                ws();
                if (p < end && *p == ',') { ++p; continue; }
                if (p < end && *p == '}') { ++p; return true; }
                return false;
            }
        }
        if (c == '[') {
            v.t = JVal::Arr;
            ++p;
            ws();
            if (p < end && *p == ']') { ++p; return true; }
            for (;;) {
                JVal child;
                if (!value(child, depth + 1)) return false;
                v.a.push_back(std::move(child));
                ws();
                if (p < end && *p == ',') { ++p; continue; }
                if (p < end && *p == ']') { ++p; return true; }
                return false;
            }
        }
        if (c == '"') { v.t = JVal::Str; return string(v.s); }
        if (end - p >= 4 && !strncmp(p, "true", 4)) { v.t = JVal::Bool; v.b = true; p += 4; return true; }
        if (end - p >= 5 && !strncmp(p, "false", 5)) { v.t = JVal::Bool; v.b = false; p += 5; return true; }
        if (end - p >= 4 && !strncmp(p, "null", 4)) { v.t = JVal::Null; p += 4; return true; }
        const char* s = p;
        while (p < end && (isdigit((unsigned char)*p) || *p == '-' || *p == '+' || *p == '.' || *p == 'e' || *p == 'E')) ++p;
        if (p == s) return false;
        v.t = JVal::Num;
        v.n = strtod(std::string(s, p).c_str(), nullptr);
        return true;
    }
};

static bool JParse(const std::string& text, JVal& out) {
    JParser jp{text.data(), text.data() + text.size()};
    return jp.value(out);
}

// JSON string literal (with quotes) from UTF-16 text.
static std::string JStr(const std::wstring& w) {
    std::string u = WideToUtf8(w), out = "\"";
    for (unsigned char c : u) {
        switch (c) {
        case '"': out += "\\\""; break;
        case '\\': out += "\\\\"; break;
        case '\n': out += "\\n"; break;
        case '\r': out += "\\r"; break;
        case '\t': out += "\\t"; break;
        default:
            if (c < 0x20) { char b[8]; sprintf_s(b, "\\u%04x", c); out += b; }
            else out += (char)c;
        }
    }
    return out + "\"";
}

// ---- WinHTTP ----------------------------------------------------------------------
static HINTERNET Session() {
    static HINTERNET s = nullptr;
    static std::once_flag once;
    std::call_once(once, [] {
        s = WinHttpOpen(L"QuasarOS/1.0", WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    });
    return s;
}

// Sends a request to Ollama and hands every line of the answer to onLine (which may return
// false to stop). Returns the HTTP status, or 0 if Ollama could not be reached.
static int OllamaRequest(const wchar_t* method, const wchar_t* path, const std::string& body, int connectMs, int recvMs,
                         const std::function<bool(const std::string&)>& onLine, AiRequest* req, std::string* errOut) {
    HINTERNET ses = Session();
    if (!ses) { if (errOut) *errOut = "no session"; return 0; }
    // Developer tests can point the client at another port (QUASAROS_OLLAMA_PORT), e.g. a closed one.
    static INTERNET_PORT port = [] {
        wchar_t v[16] = {};
        int p = GetEnvironmentVariableW(L"QUASAROS_OLLAMA_PORT", v, 16) ? _wtoi(v) : 0;
        return (INTERNET_PORT)(p > 0 && p < 65536 ? p : 11434);
    }();
    HINTERNET con = WinHttpConnect(ses, L"127.0.0.1", port, 0);
    if (!con) { if (errOut) *errOut = "connect"; return 0; }
    HINTERNET r = WinHttpOpenRequest(con, method, path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, 0);
    if (!r) { WinHttpCloseHandle(con); if (errOut) *errOut = "request"; return 0; }
    WinHttpSetTimeouts(r, connectMs, connectMs, 15000, recvMs);
    if (req) {
        EnterCriticalSection(&req->lock);
        bool c = req->cancelled;
        if (!c) req->http = r;
        LeaveCriticalSection(&req->lock);
        if (c) { WinHttpCloseHandle(r); WinHttpCloseHandle(con); if (errOut) *errOut = "cancelled"; return 0; }
    }
    auto finish = [&](int status) {
        if (req) {
            EnterCriticalSection(&req->lock);
            bool owned = req->http == r;
            req->http = nullptr;
            LeaveCriticalSection(&req->lock);
            if (owned) WinHttpCloseHandle(r);   // otherwise AiCancel closed it
        } else {
            WinHttpCloseHandle(r);
        }
        WinHttpCloseHandle(con);
        return status;
    };
    const wchar_t* hdr = L"Content-Type: application/json\r\n";
    BOOL ok = WinHttpSendRequest(r, hdr, (DWORD)-1L, body.empty() ? WINHTTP_NO_REQUEST_DATA : (LPVOID)body.data(),
                                 (DWORD)body.size(), (DWORD)body.size(), 0);
    if (ok) ok = WinHttpReceiveResponse(r, nullptr);
    if (!ok) {
        DWORD e = GetLastError();
        if (errOut) *errOut = (req && req->cancelled) ? "cancelled" : (e == ERROR_WINHTTP_CANNOT_CONNECT ? "offline" : "http " + std::to_string(e));
        return finish(0);
    }
    DWORD status = 0, sz = sizeof(status);
    WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &sz,
                        WINHTTP_NO_HEADER_INDEX);
    std::string buf;
    std::vector<char> chunk(16384);
    bool go = true;
    while (go) {
        if (req && req->cancelled) { if (errOut) *errOut = "cancelled"; break; }
        DWORD n = 0;
        if (!WinHttpReadData(r, chunk.data(), (DWORD)chunk.size(), &n)) {
            if (errOut) *errOut = (req && req->cancelled) ? "cancelled" : "read " + std::to_string(GetLastError());
            break;
        }
        if (n == 0) break;
        buf.append(chunk.data(), n);
        size_t nl;
        while ((nl = buf.find('\n')) != std::string::npos) {
            std::string line = buf.substr(0, nl);
            buf.erase(0, nl + 1);
            if (!line.empty() && line.back() == '\r') line.pop_back();
            if (!line.empty() && !onLine(line)) { go = false; break; }
        }
    }
    if (go && !buf.empty()) onLine(buf);
    return finish((int)status);
}

void AiCancel(const AiRequestPtr& r) {
    if (!r) return;
    EnterCriticalSection(&r->lock);
    r->cancelled = true;
    HINTERNET h = (HINTERNET)r->http;
    r->http = nullptr;
    LeaveCriticalSection(&r->lock);
    if (h) WinHttpCloseHandle(h);   // aborts a blocking read on the worker thread
}

// ---- Text helpers -----------------------------------------------------------------
std::wstring AiTrim(const std::wstring& s) {
    size_t a = 0, b = s.size();
    while (a < b && iswspace(s[a])) ++a;
    while (b > a && iswspace(s[b - 1])) --b;
    return s.substr(a, b - a);
}

std::wstring AiStripThink(const std::wstring& in) {
    std::wstring s = in;
    for (;;) {
        size_t a = s.find(L"<think>");
        if (a == std::wstring::npos) break;
        size_t b = s.find(L"</think>", a);
        if (b == std::wstring::npos) { s.erase(a); break; }
        s.erase(a, b + 8 - a);
    }
    size_t lone = s.find(L"</think>");   // answer after a think block that started before our text
    if (lone != std::wstring::npos) s.erase(0, lone + 8);
    // drop leading blank lines only (keeps indentation of the first real line)
    size_t i = 0;
    while (i < s.size() && (s[i] == L'\n' || s[i] == L'\r' || s[i] == L' ')) ++i;
    return s.substr(i);
}

std::wstring AiDetectLanguage(const std::wstring& text) {
    int cyr = 0, cjk = 0, kana = 0, hangul = 0, deva = 0, arab = 0, greek = 0, hebrew = 0, thai = 0, latin = 0, umlaut = 0;
    for (wchar_t c : text) {
        if (c >= 0x400 && c <= 0x4FF) ++cyr;
        else if (c >= 0x4E00 && c <= 0x9FFF) ++cjk;
        else if (c >= 0x3040 && c <= 0x30FF) ++kana;
        else if (c >= 0xAC00 && c <= 0xD7AF) ++hangul;
        else if (c >= 0x900 && c <= 0x97F) ++deva;
        else if (c >= 0x600 && c <= 0x6FF) ++arab;
        else if (c >= 0x370 && c <= 0x3FF) ++greek;
        else if (c >= 0x590 && c <= 0x5FF) ++hebrew;
        else if (c >= 0xE00 && c <= 0xE7F) ++thai;
        else if (iswalpha(c)) ++latin;
        if (wcschr(L"äöüÄÖÜß", c) && c) ++umlaut;
    }
    int nonLatin = std::max({cyr, cjk, kana, hangul, deva, arab, greek, hebrew, thai});
    if (nonLatin > latin / 3 && nonLatin > 0) {
        if (kana > 0) return L"Japanese";
        if (nonLatin == cyr) return L"Russian";
        if (nonLatin == cjk) return L"Chinese";
        if (nonLatin == hangul) return L"Korean";
        if (nonLatin == deva) return L"Hindi";
        if (nonLatin == arab) return L"Arabic";
        if (nonLatin == greek) return L"Greek";
        if (nonLatin == hebrew) return L"Hebrew";
        if (nonLatin == thai) return L"Thai";
    }
    struct Lang { const wchar_t* name; const wchar_t* words; };
    static const Lang langs[] = {
        {L"German", L" der die das und ist nicht ich du wir sie es ein eine einen mit auf für von zu den dem im auch sich bitte danke ja nein aber oder wie was wer wann warum heute morgen noch schon mal mir mich dir dich uns euch hallo hab habe kann können wird werden sind war "},
        {L"English", L" the and is are you i we to of in for on with it this that not be have has was will please thanks can what how why when my your our they he she hello hi just about would should "},
        {L"French", L" le la les et est je tu nous vous pas une un des du pour avec que qui sur dans ce cette mais il elle bonjour merci très "},
        {L"Spanish", L" el los las y es que de no por para con una un se lo como pero más muy hola gracias está estoy "},
        {L"Italian", L" il lo gli e è che di non per con una un sono come ma molto ciao grazie questo della "},
        {L"Dutch", L" het een en is niet ik je wij zijn van voor met op dat wat hoe maar ook heb hebben "},
        {L"Portuguese", L" o os as e é que de não para com uma um se como mas você muito obrigado está "},
    };
    std::wstring lower = L" " + ToLower(text) + L" ";
    for (wchar_t& c : lower) if (!iswalpha(c) && c != L'\'') c = L' ';
    int best = -1, bestScore = 0;
    for (int i = 0; i < (int)(sizeof(langs) / sizeof(langs[0])); ++i) {
        int score = 0;
        std::wstring words = langs[i].words;
        size_t pos = 0;
        while (pos < lower.size()) {
            size_t e = lower.find(L' ', pos);
            if (e == std::wstring::npos) e = lower.size();
            if (e > pos) {
                std::wstring w = L" " + lower.substr(pos, e - pos) + L" ";
                if (words.find(w) != std::wstring::npos) ++score;
            }
            pos = e + 1;
        }
        if (i == 0) score += umlaut * 2;
        if (score > bestScore) { bestScore = score; best = i; }
    }
    if (best >= 0) return langs[best].name;
    static const wchar_t* ui[] = {L"English", L"German", L"Russian", L"Chinese", L"Hindi", L"Arabic"};   // order of Lang
    int li = (int)g.lang;
    return li >= 0 && li < (int)(sizeof(ui) / sizeof(ui[0])) ? ui[li] : L"English";
}

// ---- Chat -------------------------------------------------------------------------
namespace {
struct StreamState {
    std::mutex mx;
    std::wstring text;
    bool pending = false;
};
}

static std::string ChatBody(const std::vector<AiMessage>& msgs, const AiChatOptions& opt, bool think) {
    char num[64];
    std::string b = "{\"model\":" + JStr(AiModel()) + ",\"stream\":true,";
    if (think) b += "\"think\":false,";
    b += "\"keep_alive\":\"15m\",\"options\":{";
    sprintf_s(num, "\"temperature\":%.2f,\"num_predict\":%d", opt.temperature, opt.maxTokens);
    b += num;
    if (opt.numCtx > 0) { sprintf_s(num, ",\"num_ctx\":%d", opt.numCtx); b += num; }
    b += "},\"messages\":[";
    for (size_t i = 0; i < msgs.size(); ++i) {
        if (i) b += ",";
        b += "{\"role\":" + JStr(msgs[i].role) + ",\"content\":" + JStr(msgs[i].content) + "}";
    }
    return b + "]}";
}

AiRequestPtr AiChat(std::vector<AiMessage> messages, AiChatOptions opt, std::function<void(const std::wstring&)> onText,
                    std::function<void(const std::wstring&, const std::wstring&)> onDone) {
    auto req = std::make_shared<AiRequest>();
    auto st = std::make_shared<StreamState>();
    ++g_busy;
    std::thread([req, st, messages = std::move(messages), opt, onText, onDone] {
        SetThreadDescription(GetCurrentThread(), L"QuasarOS AI chat");
        double t0 = NowSeconds();
        std::string raw;              // UTF-8 answer so far
        std::string err;
        double evalCount = 0, evalNs = 0;
        bool sawThinkError = false;
        auto onLine = [&](const std::string& line) {
            JVal v;
            if (!JParse(line, v)) return true;
            std::string e = v.str("error");
            if (!e.empty()) {
                err = e;
                if (e.find("think") != std::string::npos) sawThinkError = true;
                return false;
            }
            if (auto* m = v.get("message")) {
                raw += m->str("content");
                std::wstring shown = AiStripThink(Utf8ToWide(raw));
                bool post = false;
                {
                    std::lock_guard<std::mutex> l(st->mx);
                    st->text = shown;
                    if (!st->pending) { st->pending = true; post = true; }
                }
                if (post && onText)
                    PostToMain([st, onText, req] {
                        std::wstring t;
                        {
                            std::lock_guard<std::mutex> l(st->mx);
                            st->pending = false;
                            t = st->text;
                        }
                        if (!req->cancelled) onText(t);
                    });
            }
            if (v.flag("done")) {
                evalCount = v.num("eval_count");
                evalNs = v.num("eval_duration");
                return false;
            }
            return true;
        };
        int status = OllamaRequest(L"POST", L"/api/chat", ChatBody(messages, opt, true), 2000, 240000, onLine, req.get(), &err);
        if (sawThinkError && !req->cancelled) {   // model without a thinking switch: ask again without it
            err.clear();
            raw.clear();
            status = OllamaRequest(L"POST", L"/api/chat", ChatBody(messages, opt, false), 2000, 240000, onLine, req.get(), &err);
        }
        if (status == 0 && err.empty()) err = "offline";
        if (status >= 400 && err.empty()) err = "http status " + std::to_string(status);
        std::wstring text = AiTrim(AiStripThink(Utf8ToWide(raw)));
        std::wstring werr = Utf8ToWide(err);
        if (req->cancelled) werr = L"cancelled";
        if (evalNs > 0)
            Log(L"ai: %d tokens in %.2f s (%.0f tok/s), total %.2f s", (int)evalCount, evalNs / 1e9, evalCount / (evalNs / 1e9),
                NowSeconds() - t0);
        else if (!werr.empty())
            Log(L"ai: request failed: %s", werr.c_str());
        PostToMain([req, onDone, text, werr] {
            --g_busy;
            if (onDone) onDone(text, werr);
        });
    }).detach();
    return req;
}

void AiWarmUp() {
    static double last = 0;
    double now = NowSeconds();
    if (now - last < 60) return;
    last = now;
    std::thread([] {
        std::string body = "{\"model\":" + JStr(AiModel()) + ",\"keep_alive\":\"15m\",\"options\":{\"num_ctx\":8192}}";
        std::string err;
        OllamaRequest(L"POST", L"/api/generate", body, 1500, 240000, [](const std::string&) { return true; }, nullptr, &err);
    }).detach();
}

void AiSummarize(const std::wstring& text, std::function<void(std::wstring)> done) {
    std::wstring t = AiTrim(text);
    if (t.empty() || !AiEnabled()) { if (done) PostToMain([done] { done(L""); }); return; }
    if (t.size() > 6000) t = t.substr(0, 6000);
    std::wstring lang = AiDetectLanguage(t);
    std::vector<AiMessage> m = {
        {L"system", L"You are Quasar, a precise writing assistant inside QuasarOS. You only output the finished text, never explanations."},
        {L"user", L"Task: Summarize the text in one short sentence.\nLanguage of the answer: " + lang + L"\n\nText:\n" + t},
    };
    AiChatOptions o;
    o.temperature = 0.2f;
    o.maxTokens = 120;
    AiChat(m, o, nullptr, [done](const std::wstring& out, const std::wstring& err) {
        if (done) done(err.empty() ? out : L"");
    });
}

// ---- Status and pull ----------------------------------------------------------------
static AiStatus g_status;
static std::atomic<bool> g_pulling{false};
static float g_pullProgress = -1;
static std::wstring g_pullText;

AiStatus AiGetStatus() { return g_status; }

static std::wstring NormModel(std::wstring m) {
    m = ToLower(AiTrim(m));
    if (m.size() > 7 && m.compare(m.size() - 7, 7, L":latest") == 0) m.resize(m.size() - 7);
    return m;
}

void AiRefreshStatus(std::function<void()> done) {
    std::wstring model = AiModel();
    ++g_busy;
    std::thread([done, model] {
        AiStatus s;
        s.checked = true;
        std::string err;
        std::string body;
        int st = OllamaRequest(L"GET", L"/api/version", "", 1200, 3000, [&](const std::string& l) { body += l; return true; }, nullptr, &err);
        if (st == 200) {
            s.running = true;
            JVal v;
            if (JParse(body, v)) s.version = Utf8ToWide(v.str("version"));
            body.clear();
            if (OllamaRequest(L"GET", L"/api/tags", "", 1200, 5000, [&](const std::string& l) { body += l; return true; }, nullptr, &err) == 200 &&
                JParse(body, v)) {
                if (auto* arr = v.get("models"))
                    for (auto& m : arr->a) {
                        std::wstring name = Utf8ToWide(m.str("name"));
                        s.models.push_back(name);
                        if (NormModel(name) == NormModel(model)) s.hasModel = true;
                    }
            }
        }
        PostToMain([s, done] {
            --g_busy;
            g_status = s;
            if (done) done();
        });
    }).detach();
}

bool AiPulling() { return g_pulling; }
float AiPullProgress() { return g_pullProgress; }
std::wstring AiPullText() { return g_pullText; }

void AiPullModel(std::function<void()> changed) {
    if (g_pulling.exchange(true)) return;
    g_pullProgress = -1;
    g_pullText = T(L"Verbinden …", L"Connecting…");
    std::wstring model = AiModel();
    Log(L"ai: pull %s", model.c_str());
    std::thread([changed, model] {
        std::string err;
        bool success = false;
        double lastPost = 0;
        auto onLine = [&](const std::string& line) {
            JVal v;
            if (!JParse(line, v)) return true;
            std::string e = v.str("error");
            if (!e.empty()) { err = e; return false; }
            std::string status = v.str("status");
            double total = v.num("total"), completed = v.num("completed");
            if (status == "success") success = true;
            float prog = total > 0 ? (float)(completed / total) : -1.0f;
            double now = NowSeconds();
            if (now - lastPost > 0.25 || success) {
                lastPost = now;
                std::wstring text;
                if (total > 0) {
                    wchar_t b[96];
                    swprintf_s(b, L"%.0f / %.0f MB", completed / 1048576.0, total / 1048576.0);
                    text = b;
                } else if (status == "success") {
                    text = T(L"Fertig", L"Done");
                } else {
                    text = T(L"Wird vorbereitet …", L"Preparing…");
                }
                PostToMain([prog, text, changed] {
                    g_pullProgress = prog;
                    g_pullText = text;
                    if (changed) changed();
                });
            }
            return true;
        };
        std::string body = "{\"model\":" + JStr(model) + ",\"stream\":true}";
        int st = OllamaRequest(L"POST", L"/api/pull", body, 2000, 600000, onLine, nullptr, &err);
        if (st == 0 && err.empty()) err = "offline";
        std::wstring werr = Utf8ToWide(err);
        Log(L"ai: pull finished status=%d success=%d %s", st, success, werr.c_str());
        PostToMain([success, werr, changed] {
            g_pulling = false;
            g_pullProgress = success ? 1.0f : -1.0f;
            g_pullText = success ? std::wstring(T(L"Modell geladen", L"Model downloaded")) : AiFriendlyError(werr.empty() ? L"failed" : werr);
            AiRefreshStatus(changed);
            if (changed) changed();
        });
    }).detach();
}

std::wstring AiFriendlyError(const std::wstring& e) {
    if (e.empty()) return L"";
    std::wstring l = ToLower(e);
    if (l == L"offline" || l.find(L"connect") != std::wstring::npos || l.find(L"12029") != std::wstring::npos)
        return T(L"Ollama läuft nicht. Installiere Ollama von ollama.com und starte es.",
                 L"Ollama is not running. Install it from ollama.com and start it.");
    if (l.find(L"not found") != std::wstring::npos || l.find(L"pull") != std::wstring::npos)
        return T(L"Das Modell fehlt. Lade es in den Einstellungen unter Quasar Intelligence.",
                 L"The model is missing. Download it in Settings > Quasar Intelligence.");
    if (l == L"cancelled") return T(L"Abgebrochen", L"Cancelled");
    if (l.find(L"12002") != std::wstring::npos || l.find(L"timeout") != std::wstring::npos)
        return T(L"Das Modell antwortet nicht. Versuche es noch einmal.", L"The model did not answer. Try again.");
    return std::wstring(T(L"Fehler: ", L"Error: ")) + e;
}

// ---- Drawing helpers ----------------------------------------------------------------
IDWriteTextFormat* AiWrapFont(float size, bool mono, Weight w) {
    static std::map<std::tuple<int, bool, int>, ComPtr<IDWriteTextFormat>> cache;
    auto key = std::make_tuple((int)std::lround(size * 4), mono, (int)w);
    auto it = cache.find(key);
    if (it != cache.end()) return it->second.Get();
    DWRITE_FONT_WEIGHT fw = DWRITE_FONT_WEIGHT_REGULAR;
    if (w == Weight::Medium) fw = DWRITE_FONT_WEIGHT_MEDIUM;
    if (w == Weight::Semibold) fw = DWRITE_FONT_WEIGHT_SEMI_BOLD;
    if (w == Weight::Bold) fw = DWRITE_FONT_WEIGHT_BOLD;
    std::wstring fam = mono ? L"Cascadia Mono" : UiFontFamily();
    ComPtr<IDWriteTextFormat> f;
    gfx.dw->CreateTextFormat(fam.c_str(), nullptr, fw, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size,
                             LocaleName(), &f);
    if (!f && mono)
        gfx.dw->CreateTextFormat(L"Consolas", nullptr, fw, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, L"en-us", &f);
    if (f) {
        f->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
        f->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    }
    cache[key] = f;
    return f.Get();
}

float AiTextHeight(const std::wstring& s, IDWriteTextFormat* f, float width) {
    if (!f) return 0;
    ComPtr<IDWriteTextLayout> l;
    std::wstring t = s.empty() ? L" " : s;
    if (FAILED(gfx.dw->CreateTextLayout(t.c_str(), (UINT32)t.size(), f, std::max(10.0f, width), 100000.0f, &l))) return 0;
    DWRITE_TEXT_METRICS m{};
    l->GetMetrics(&m);
    return m.height;
}

// Text mostly in a right-to-left script (Arabic, Hebrew).
static bool MostlyRtl(const std::wstring& s) {
    int rtl = 0, ltr = 0;
    for (wchar_t ch : s) {
        if ((ch >= 0x590 && ch <= 0x8FF) || (ch >= 0xFB1D && ch <= 0xFDFF) || (ch >= 0xFE70 && ch <= 0xFEFF)) ++rtl;
        else if (iswalpha(ch)) ++ltr;
    }
    return rtl > ltr;
}

void AiDrawWrapped(ID2D1DeviceContext* dc, const std::wstring& s, IDWriteTextFormat* f, const D2D1_RECT_F& r, const D2D1_COLOR_F& c) {
    if (!f || s.empty()) return;
    if (!MostlyRtl(s)) {
        dc->DrawText(s.c_str(), (UINT32)s.size(), f, r, Brush(dc, c), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        return;
    }
    ComPtr<IDWriteTextLayout> l;
    if (FAILED(gfx.dw->CreateTextLayout(s.c_str(), (UINT32)s.size(), f, std::max(1.0f, r.right - r.left), std::max(1.0f, r.bottom - r.top), &l)))
        return;
    l->SetReadingDirection(DWRITE_READING_DIRECTION_RIGHT_TO_LEFT);   // starts at the right edge
    dc->DrawTextLayout(D2D1::Point2F(r.left, r.top), l.Get(), Brush(dc, c), D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

void AiDrawSparkle(ID2D1DeviceContext* dc, float cx, float cy, float size, const D2D1_COLOR_F& c) {
    auto star = [&](float x, float y, float R) {
        ComPtr<ID2D1PathGeometry> p;
        gfx.d2d->CreatePathGeometry(&p);
        ComPtr<ID2D1GeometrySink> s;
        p->Open(&s);
        float k = R * 0.16f;
        s->BeginFigure(D2D1::Point2F(x, y - R), D2D1_FIGURE_BEGIN_FILLED);
        s->AddQuadraticBezier(D2D1::QuadraticBezierSegment(D2D1::Point2F(x + k, y - k), D2D1::Point2F(x + R, y)));
        s->AddQuadraticBezier(D2D1::QuadraticBezierSegment(D2D1::Point2F(x + k, y + k), D2D1::Point2F(x, y + R)));
        s->AddQuadraticBezier(D2D1::QuadraticBezierSegment(D2D1::Point2F(x - k, y + k), D2D1::Point2F(x - R, y)));
        s->AddQuadraticBezier(D2D1::QuadraticBezierSegment(D2D1::Point2F(x - k, y - k), D2D1::Point2F(x, y - R)));
        s->EndFigure(D2D1_FIGURE_END_CLOSED);
        s->Close();
        dc->FillGeometry(p.Get(), Brush(dc, c));
    };
    star(cx - size * 0.08f, cy + size * 0.08f, size * 0.42f);
    star(cx + size * 0.30f, cy - size * 0.30f, size * 0.17f);
}

// Radial brush from a colour (alpha a in the centre) to transparent, cached per colour.
static ID2D1GradientStopCollection* OrbStops(ID2D1DeviceContext* dc, uint32_t rgb, float a) {
    static std::map<uint64_t, ComPtr<ID2D1GradientStopCollection>> cache;
    uint64_t key = ((uint64_t)rgb << 8) | (uint64_t)std::clamp((int)(a * 255), 0, 255);
    auto it = cache.find(key);
    if (it != cache.end()) return it->second.Get();
    D2D1_COLOR_F c = D2D1::ColorF(rgb, a);
    D2D1_COLOR_F e = D2D1::ColorF(rgb, 0.0f);
    D2D1_COLOR_F m = D2D1::ColorF(rgb, a * 0.55f);
    D2D1_GRADIENT_STOP st[3] = {{0.0f, c}, {0.55f, m}, {1.0f, e}};
    ComPtr<ID2D1GradientStopCollection> g;
    dc->CreateGradientStopCollection(st, 3, &g);
    if (cache.size() > 64) cache.clear();
    cache[key] = g;
    return g.Get();
}

static void Glow(ID2D1DeviceContext* dc, float x, float y, float rx, float ry, uint32_t rgb, float a) {
    if (a <= 0.004f || rx < 0.5f || ry < 0.3f) return;
    ComPtr<ID2D1RadialGradientBrush> rb;
    dc->CreateRadialGradientBrush(D2D1::RadialGradientBrushProperties(D2D1::Point2F(x, y), D2D1::Point2F(0, 0), rx, ry),
                                  OrbStops(dc, rgb, std::min(1.0f, a)), &rb);
    if (rb) dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x, y), rx, ry), rb.Get());
}

void AiGlowAt(ID2D1DeviceContext* dc, float x, float y, float rx, float ry, uint32_t rgb, float alpha) { Glow(dc, x, y, rx, ry, rgb, alpha); }

// One band of the light: an almond shape between two tips with crisp edges, filled with a colour
// that fades out towards both tips. up/down: how far the upper and lower edge bulge.
static void Band(ID2D1DeviceContext* dc, float cx, float cy, float len, float up, float down, uint32_t rgb, float a, float hot) {
    if (a <= 0.004f || len < 2) return;
    float x0 = cx - len / 2, x1 = cx + len / 2;
    ComPtr<ID2D1PathGeometry> p;
    gfx.d2d->CreatePathGeometry(&p);
    ComPtr<ID2D1GeometrySink> k;
    if (!p || FAILED(p->Open(&k))) return;
    k->BeginFigure(D2D1::Point2F(x0, cy), D2D1_FIGURE_BEGIN_FILLED);
    k->AddBezier(D2D1::BezierSegment(D2D1::Point2F(x0 + len * 0.28f, cy - up), D2D1::Point2F(x1 - len * 0.28f, cy - up), D2D1::Point2F(x1, cy)));
    k->AddBezier(D2D1::BezierSegment(D2D1::Point2F(x1 - len * 0.28f, cy + down), D2D1::Point2F(x0 + len * 0.28f, cy + down), D2D1::Point2F(x0, cy)));
    k->EndFigure(D2D1_FIGURE_END_CLOSED);
    k->Close();
    // Fades out towards the tips; "hot" (0..1 along the band) is a brighter spot.
    D2D1_COLOR_F c = D2D1::ColorF(rgb, a);
    D2D1_COLOR_F e = D2D1::ColorF(rgb, 0.0f);
    D2D1_GRADIENT_STOP st[5] = {{0.0f, e}, {0.22f, D2D1::ColorF(rgb, a * 0.55f)}, {std::clamp(hot, 0.3f, 0.7f), c},
                                {0.78f, D2D1::ColorF(rgb, a * 0.55f)}, {1.0f, e}};
    ComPtr<ID2D1GradientStopCollection> gs;
    dc->CreateGradientStopCollection(st, 5, &gs);
    ComPtr<ID2D1LinearGradientBrush> br;
    if (gs) dc->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(x0, cy), D2D1::Point2F(x1, cy)), gs.Get(), &br);
    if (br) dc->FillGeometry(p.Get(), br.Get());
}

void AiDrawStreak(ID2D1DeviceContext* dc, float cx, float cy, float len, float thick, double t, float energy, bool hot, float alpha) {
    if (alpha <= 0.01f || len < 1) return;
    energy = std::clamp(energy, 0.0f, 1.0f);
    D2D1_MATRIX_3X2_F old;
    dc->GetTransform(&old);
    float tilt = -5.0f + 2.0f * (float)std::sin(t * 0.7);
    dc->SetTransform(D2D1::Matrix3x2F::Rotation(tilt, D2D1::Point2F(cx, cy)) * old);
    float th = thick * (1.0f + 0.06f * (float)std::sin(t * 1.9) + 0.7f * energy);
    float s1 = (float)std::sin(t * 1.3), s2 = (float)std::sin(t * 1.7 + 1.1), s3 = (float)std::sin(t * 1.1 + 2.3);
    float hotAt = hot ? 0.5f + 0.2f * (float)std::sin(t * 3.2) : 0.5f;
    // A very faint light under the bands, then deep wine, rose and a white core: crisp, thin, layered.
    Glow(dc, cx, cy, len * 0.42f, th * 1.4f, 0x8E1B3A, (0.16f + 0.14f * energy) * alpha);
    Band(dc, cx + len * 0.03f * s3, cy + th * 0.10f, len * (0.98f + 0.02f * s1), th * 0.55f, th * 0.80f, 0x8E1B3A, 0.95f * alpha, 0.5f);
    Band(dc, cx - len * 0.02f * s1, cy - th * 0.02f, len * (0.86f + 0.03f * s2), th * 0.62f, th * 0.42f, 0xD8456A, 0.92f * alpha, hotAt);
    Band(dc, cx + len * 0.02f * s2, cy - th * 0.06f, len * (0.62f + 0.04f * s3), th * 0.26f, th * 0.20f, 0xFFF2F5, (0.95f + 0.05f * energy) * alpha, hotAt);
    dc->SetTransform(old);
}

void AiDrawLogo(ID2D1DeviceContext* dc, float cx, float cy, float r, double t, float energy, float alpha) {
    if (alpha <= 0.01f || r < 1) return;
    dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r, r), Brush(dc, Rgba(0, 0, 0, alpha)));
    ComPtr<ID2D1EllipseGeometry> circle;
    gfx.d2d->CreateEllipseGeometry(D2D1::Ellipse(D2D1::Point2F(cx, cy), r, r), &circle);
    D2D1_LAYER_PARAMETERS1 lp = D2D1::LayerParameters1(D2D1::InfiniteRect(), circle.Get());
    dc->PushLayer(lp, nullptr);
    AiDrawStreak(dc, cx, cy, r * 1.9f, r * 0.34f, t, energy, false, alpha);
    dc->PopLayer();
    dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r - 0.5f, r - 0.5f), Brush(dc, Rgba(1, 1, 1, 0.28f * alpha)), 1.0f);
}

void AiDrawDots(ID2D1DeviceContext* dc, float x, float cy, float size, const D2D1_COLOR_F& c) {
    double t = NowSeconds();
    for (int i = 0; i < 3; ++i) {
        float ph = (float)fmod(t * 2.2 - i * 0.22, 1.0);
        float a = 0.3f + 0.7f * std::max(0.0f, std::sin(ph * 3.14159f));
        D2D1_COLOR_F cc = c;
        cc.a *= a;
        dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x + size * 0.5f + i * size * 1.6f, cy), size * 0.5f, size * 0.5f), Brush(dc, cc));
    }
}

// ---- Spotlight answer view ------------------------------------------------------------
bool AiLooksLikeQuestion(const std::wstring& query) {
    std::wstring q = AiTrim(ToLower(query));
    if (q.size() < 4) return false;
    if (q.back() == L'?' || q.back() == L'\uFF1F' || q.back() == L'\u061F') return true;
    if (q.find(L' ') == std::wstring::npos) return false;   // one word: a search, not a question
    static const wchar_t* starts[] = {
        L"wer ", L"was ", L"wie ", L"wann ", L"wo ", L"wohin ", L"woher ", L"warum ", L"wieso ", L"weshalb ", L"welche", L"wieviel",
        L"kann ", L"können ", L"könntest ", L"ist ", L"sind ", L"gibt es ", L"erkläre ", L"erklär ", L"schreib", L"übersetze ",
        L"who ", L"what ", L"what's ", L"how ", L"when ", L"where ", L"why ", L"which ", L"can ", L"could ", L"is ", L"are ",
        L"do ", L"does ", L"explain ", L"tell me", L"write ", L"translate ", L"define ", L"should ", L"would ",
    };
    for (auto s : starts)
        if (q.rfind(s, 0) == 0) return true;
    return false;
}

static std::wstring NowText() {
    SYSTEMTIME st;
    GetLocalTime(&st);
    static const wchar_t* days[] = {L"Sunday", L"Monday", L"Tuesday", L"Wednesday", L"Thursday", L"Friday", L"Saturday"};
    static const wchar_t* months[] = {L"January", L"February", L"March", L"April", L"May", L"June", L"July", L"August",
                                      L"September", L"October", L"November", L"December"};
    wchar_t b[128];
    swprintf_s(b, L"%s, %d %s %d, %02d:%02d", days[st.wDayOfWeek % 7], st.wDay, months[(st.wMonth + 11) % 12], st.wYear, st.wHour, st.wMinute);
    return b;
}

std::wstring AiAssistantSystemPrompt(const std::wstring& lang, bool commands);

void AiAnswerView::start(const std::wstring& question, std::function<void()> changed) {
    cancel();
    question_ = AiTrim(question);
    text_.clear();
    error_.clear();
    active_ = true;
    busy_ = true;
    started_ = NowSeconds();
    std::wstring lang = AiDetectLanguage(question_);
    std::vector<AiMessage> m = {{L"system", AiAssistantSystemPrompt(lang, false)}, {L"user", question_}};
    AiChatOptions o;
    o.temperature = 0.5f;
    o.maxTokens = 400;
    int gen = ++gen_;
    req_ = AiChat(m, o,
                  [this, changed, gen](const std::wstring& t) { if (gen != gen_) return; text_ = t; if (changed) changed(); },
                  [this, changed, gen](const std::wstring& t, const std::wstring& err) {
                      if (gen != gen_) return;
                      busy_ = false;
                      req_.reset();
                      if (err == L"cancelled") return;
                      text_ = t;
                      error_ = err.empty() ? L"" : AiFriendlyError(err);
                      if (g_aiDryRun) Log(L"spotlight answer: %s%s", text_.c_str(), error_.c_str());   // developer runs only
                      if (changed) changed();
                  });
}

void AiAnswerView::cancel() {
    ++gen_;
    if (req_) AiCancel(req_);
    req_.reset();
    busy_ = false;
    active_ = false;
}

float AiAnswerView::height(float width) const {
    float hgt = S(36);   // header
    std::wstring body = !error_.empty() ? error_ : text_;
    if (body.empty()) hgt += S(24);
    else hgt += AiTextHeight(body, AiWrapFont(S(14)), width - S(40)) + S(6);
    return hgt + S(30);   // footer hint
}

void AiAnswerView::draw(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, float a) {
    D2D1_COLOR_F label = g.dark ? Rgba(1, 1, 1, 0.92f * a) : Rgba(0, 0, 0, 0.86f * a);
    D2D1_COLOR_F sub = g.dark ? Rgba(1, 1, 1, 0.5f * a) : Rgba(0, 0, 0, 0.45f * a);
    float x = r.left + S(20), y = r.top + S(10);
    AiDrawSparkle(dc, x + S(8), y + S(10), S(16), Accent(a));
    DrawText(dc, L"Quasar", Font(S(13), Weight::Semibold), D2D1::RectF(x + S(24), y, r.right - S(20), y + S(20)), label, true);
    y += S(26);
    std::wstring body = !error_.empty() ? error_ : text_;
    if (body.empty()) {
        AiDrawDots(dc, x, y + S(10), S(6), sub);
    } else {
        float hgt = AiTextHeight(body, AiWrapFont(S(14)), r.right - r.left - S(40));
        AiDrawWrapped(dc, body, AiWrapFont(S(14)), D2D1::RectF(x, y, r.right - S(20), y + hgt + S(4)), error_.empty() ? label : sub);
    }
    std::wstring hint = busy_ ? std::wstring(T(L"Quasar schreibt … Esc bricht ab", L"Quasar is writing… Esc stops"))
                              : std::wstring(T(L"Eingabetaste kopiert die Antwort", L"Return copies the answer"));
    DrawText(dc, hint, Font(S(11)), D2D1::RectF(x, r.bottom - S(24), r.right - S(20), r.bottom - S(6)), sub, true);
}

} // namespace q
