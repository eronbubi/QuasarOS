// QuasarOS - small HTTPS client (WinHTTP) for the calendar subscriptions and the QuasarOS Account.
// Blocking: call from a background thread.
#pragma once
#include "common.h"

namespace q::net {

struct Response {
    int status = 0;              // 0: no connection
    std::string body;
    std::wstring error;
};

// method: GET, POST, PUT, DELETE. headers: "Name: value\r\n..." (may be empty).
Response Request(const std::wstring& method, const std::wstring& url, const std::string& body = "",
                 const std::wstring& headers = L"", size_t maxBytes = 32u * 1024 * 1024);

// JSON helpers for flat objects (enough for our own API)
std::string JsonEscape(const std::string& s);
std::string JsonGet(const std::string& json, const std::string& key);            // string value, unescaped
double JsonNum(const std::string& json, const std::string& key, double def = 0);
std::vector<std::string> JsonArrayObjects(const std::string& json, const std::string& key);   // [{...},{...}]

} // namespace q::net
