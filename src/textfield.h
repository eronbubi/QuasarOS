// QuasarOS - minimal single-line text input used by Spotlight and Apps.
#pragma once
#include "common.h"

namespace q {

struct TextField {
    std::wstring text;
    bool caretOn = true;

    // Returns true if the text changed.
    bool onChar(wchar_t c) {
        if (c < 32 || c == 127) return false;   // control chars are handled in onKey
        text += c;
        caretOn = true;
        return true;
    }
    // Returns true if the text changed.
    bool onKey(UINT vk) {
        bool ctrl = (GetKeyState(VK_CONTROL) & 0x8000) != 0;
        if (vk == VK_BACK && !text.empty()) {
            if (ctrl) {
                while (!text.empty() && text.back() == L' ') text.pop_back();
                while (!text.empty() && text.back() != L' ') text.pop_back();
            } else {
                text.pop_back();
            }
            caretOn = true;
            return true;
        }
        if (ctrl && vk == 'V') {
            if (OpenClipboard(nullptr)) {
                HANDLE hd = GetClipboardData(CF_UNICODETEXT);
                if (hd) {
                    if (auto* p = (const wchar_t*)GlobalLock(hd)) {
                        std::wstring s = p;
                        GlobalUnlock(hd);
                        for (wchar_t& c : s) if (c == L'\r' || c == L'\n' || c == L'\t') c = L' ';
                        text += s;
                    }
                }
                CloseClipboard();
                return true;
            }
        }
        if (ctrl && vk == 'A') { return false; }
        return false;
    }
};

inline void CopyToClipboard(const std::wstring& s) {
    if (!OpenClipboard(nullptr)) return;
    EmptyClipboard();
    size_t bytes = (s.size() + 1) * sizeof(wchar_t);
    HGLOBAL h = GlobalAlloc(GMEM_MOVEABLE, bytes);
    if (h) {
        memcpy(GlobalLock(h), s.c_str(), bytes);
        GlobalUnlock(h);
        SetClipboardData(CF_UNICODETEXT, h);
    }
    CloseClipboard();
}

} // namespace q
