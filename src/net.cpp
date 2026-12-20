// QuasarOS - small HTTPS client (see net.h).
#include "net.h"
#include <winhttp.h>
#pragma comment(lib, "winhttp.lib")

namespace q::net {

Response Request(const std::wstring& method, const std::wstring& urlIn, const std::string& body, const std::wstring& headers, size_t maxBytes) {
    Response res;
    std::wstring url = urlIn;
    if (url.rfind(L"webcal://", 0) == 0) url = L"https://" + url.substr(9);
    URL_COMPONENTS uc{sizeof(uc)};
    wchar_t host[256] = {}, path[4096] = {}, extra[4096] = {};
    uc.lpszHostName = host; uc.dwHostNameLength = 256;
    uc.lpszUrlPath = path; uc.dwUrlPathLength = 4096;
    uc.lpszExtraInfo = extra; uc.dwExtraInfoLength = 4096;
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc)) { res.error = L"bad url"; return res; }
    std::wstring fullPath = std::wstring(path) + extra;
    if (fullPath.empty()) fullPath = L"/";
    // A generic client name: nothing about the user is sent.
    HINTERNET s = WinHttpOpen(L"QuasarOS", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!s) { res.error = L"no session"; return res; }
    WinHttpSetTimeouts(s, 10000, 10000, 20000, 30000);
    HINTERNET c = WinHttpConnect(s, host, uc.nPort, 0);
    if (c) {
        HINTERNET r = WinHttpOpenRequest(c, method.c_str(), fullPath.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                         uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0);
        if (r) {
            DWORD redir = WINHTTP_OPTION_REDIRECT_POLICY_ALWAYS;
            WinHttpSetOption(r, WINHTTP_OPTION_REDIRECT_POLICY, &redir, sizeof(redir));
            std::wstring hdr = headers;
            if (!body.empty() && hdr.find(L"Content-Type") == std::wstring::npos) hdr += L"Content-Type: application/json\r\n";
            BOOL sent = WinHttpSendRequest(r, hdr.empty() ? WINHTTP_NO_ADDITIONAL_HEADERS : hdr.c_str(), hdr.empty() ? 0 : (DWORD)-1L,
                                           body.empty() ? WINHTTP_NO_REQUEST_DATA : (LPVOID)body.data(), (DWORD)body.size(), (DWORD)body.size(), 0);
            if (sent && WinHttpReceiveResponse(r, nullptr)) {
                DWORD code = 0, sz = sizeof(code);
                WinHttpQueryHeaders(r, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &code, &sz, nullptr);
                res.status = (int)code;
                for (;;) {
                    DWORD avail = 0;
                    if (!WinHttpQueryDataAvailable(r, &avail) || !avail) break;
                    size_t old = res.body.size();
                    if (old + avail > maxBytes) { res.error = L"too large"; break; }
                    res.body.resize(old + avail);
                    DWORD got = 0;
                    if (!WinHttpReadData(r, res.body.data() + old, avail, &got)) break;
                    res.body.resize(old + got);
                }
            } else res.error = L"no connection (" + std::to_wstring(GetLastError()) + L")";
            WinHttpCloseHandle(r);
        }
        WinHttpCloseHandle(c);
    } else res.error = L"no connection";
    WinHttpCloseHandle(s);
    return res;
}

std::string JsonEscape(const std::string& s) {
    std::string o;
    o.reserve(s.size() + 8);
    for (unsigned char ch : s) {
        switch (ch) {
        case '"': o += "\\\""; break;
        case '\\': o += "\\\\"; break;
        case '\n': o += "\\n"; break;
        case '\r': o += "\\r"; break;
        case '\t': o += "\\t"; break;
        default:
            if (ch < 0x20) { char b[8]; sprintf_s(b, "\\u%04x", ch); o += b; }
            else o += (char)ch;
        }
    }
    return o;
}

static size_t FindKey(const std::string& json, const std::string& key) {
    std::string k = "\"" + key + "\"";
    size_t p = json.find(k);
    while (p != std::string::npos) {
        size_t c = p + k.size();
        while (c < json.size() && (json[c] == ' ' || json[c] == '\n' || json[c] == '\r' || json[c] == '\t')) ++c;
        if (c < json.size() && json[c] == ':') return c + 1;
        p = json.find(k, p + 1);
    }
    return std::string::npos;
}

std::string JsonGet(const std::string& json, const std::string& key) {
    size_t p = FindKey(json, key);
    if (p == std::string::npos) return "";
    while (p < json.size() && json[p] == ' ') ++p;
    if (p >= json.size() || json[p] != '"') return "";
    std::string out;
    for (size_t i = p + 1; i < json.size(); ++i) {
        char ch = json[i];
        if (ch == '"') break;
        if (ch == '\\' && i + 1 < json.size()) {
            char n = json[++i];
            if (n == 'n') out += '\n';
            else if (n == 't') out += '\t';
            else if (n == 'r') out += '\r';
            else if (n == 'u' && i + 4 < json.size()) {
                unsigned cp = (unsigned)strtoul(json.substr(i + 1, 4).c_str(), nullptr, 16);
                i += 4;
                if (cp < 0x80) out += (char)cp;
                else if (cp < 0x800) { out += (char)(0xC0 | (cp >> 6)); out += (char)(0x80 | (cp & 0x3F)); }
                else { out += (char)(0xE0 | (cp >> 12)); out += (char)(0x80 | ((cp >> 6) & 0x3F)); out += (char)(0x80 | (cp & 0x3F)); }
            } else out += n;
        } else out += ch;
    }
    return out;
}

double JsonNum(const std::string& json, const std::string& key, double def) {
    size_t p = FindKey(json, key);
    if (p == std::string::npos) return def;
    while (p < json.size() && json[p] == ' ') ++p;
    if (p < json.size() && json[p] == '"') return atof(json.c_str() + p + 1);
    if (p >= json.size() || !(isdigit((unsigned char)json[p]) || json[p] == '-')) return def;
    return atof(json.c_str() + p);
}

std::vector<std::string> JsonArrayObjects(const std::string& json, const std::string& key) {
    std::vector<std::string> out;
    size_t p = FindKey(json, key);
    if (p == std::string::npos) return out;
    p = json.find('[', p);
    if (p == std::string::npos) return out;
    int depth = 0;
    bool str = false;
    size_t start = 0;
    for (size_t i = p + 1; i < json.size(); ++i) {
        char ch = json[i];
        if (str) { if (ch == '\\') ++i; else if (ch == '"') str = false; continue; }
        if (ch == '"') { str = true; continue; }
        if (ch == '{') { if (depth == 0) start = i; ++depth; }
        else if (ch == '}') { --depth; if (depth == 0) out.push_back(json.substr(start, i - start + 1)); }
        else if (ch == ']' && depth == 0) break;
    }
    return out;
}

} // namespace q::net
