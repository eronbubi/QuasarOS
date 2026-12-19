// QuasarOS - language demo for developers: shows parts of the UI in one language without the shell.
//   QuasarOS.exe --lang-demo <en|de|ru|zh|hi|ar> <what> [--snapshot <png> --snapshot-delay <s> --exit-after-snapshot]
// <what>: a settings page id (general, appearance, glass, desktop, menubar, wallpaper, lockscreen,
// keyboard), "menuN" (menu bar with menu N open: 0 Apple menu, 1 app menu, 2.. File, Edit, ...),
// "bar" (menu bar only), or spotlight | control | apps | mission (opened like --open).
// Nothing in Windows is changed, the real settings.ini is not used (data in <exe>\demo-data), no
// shell mutex is taken and nothing is forwarded to a running QuasarOS. The snapshot shows only the
// QuasarOS layers on a neutral background, so it works with a locked or sleeping screen too.
#include "shell.h"
#include "menubar.h"
#include "snapshot.h"

namespace q {

void SettingsDemoAction(const std::wstring& action);   // settings.cpp

// <what> may end in "+langmenu" (language pop-up open) or "+lang:<code>" (language switched at
// run time, like picking it in the pop-up), for example "general+lang:ar".
bool RunLangDemo(const std::wstring& whatAll, std::wstring& openFeature) {
    Log(L"language demo: %s %s", LangCode(g.lang), whatAll.c_str());
    std::wstring what = whatAll, action;
    size_t plus = whatAll.find(L'+');
    if (plus != std::wstring::npos) { what = whatAll.substr(0, plus); action = whatAll.substr(plus + 1); }
    if (!action.empty())
        RunInBackground([action] {
            Sleep(1000);
            PostToMain([action] { SettingsDemoAction(action); });
        });
    bool bar = what == L"bar" || what.rfind(L"menu", 0) == 0;
    if (bar && what != L"menubar") {
        focus = FocusInfo();
        focus.desktop = true;   // the menus of the desktop (Explorer)
        menubar = new MenuBar();
        if (!menubar->init()) return false;
        shell.add(menubar);
        if (what != L"bar" && openFeature.empty()) openFeature = what;
        return true;
    }
    if (what == L"spotlight" || what == L"control" || what == L"apps" || what == L"mission") {
        if (openFeature.empty()) openFeature = what;
        return true;
    }
    OpenSettings(what == L"settings" ? L"" : what);
    return SettingsWindow() != nullptr;
}

// All visible QuasarOS layers composited on a plain background (monitor size).
bool DemoSnapshot(const std::wstring& pngPath) {
    RECT m = g.monitor;
    int W = m.right - m.left, H = m.bottom - m.top;
    if (W <= 0 || H <= 0) return false;
    std::vector<uint8_t> img((size_t)W * H * 4);
    uint8_t bg = g.dark ? 0x30 : 0xB8;
    for (size_t i = 0; i < img.size(); i += 4) { img[i] = bg + 20; img[i + 1] = bg + 8; img[i + 2] = bg; img[i + 3] = 255; }
    std::vector<HWND> order;
    EnumWindows([](HWND h, LPARAM p) -> BOOL { ((std::vector<HWND>*)p)->push_back(h); return TRUE; }, (LPARAM)&order);
    for (auto it = order.rbegin(); it != order.rend(); ++it)
        for (Layer* l : shell.layers) {
            if (l->hwnd != *it || !l->visible()) continue;
            std::vector<uint8_t> px;
            if (!RenderLayerPixels(l, px)) continue;
            int ox = l->x - m.left, oy = l->y - m.top;
            for (int y = 0; y < l->h; ++y) {
                int dy = oy + y;
                if (dy < 0 || dy >= H) continue;
                for (int x = 0; x < l->w; ++x) {
                    int dx = ox + x;
                    if (dx < 0 || dx >= W) continue;
                    const uint8_t* s = px.data() + ((size_t)y * l->w + x) * 4;
                    uint8_t* d = img.data() + ((size_t)dy * W + dx) * 4;
                    float a = s[3] / 255.0f;
                    for (int c = 0; c < 3; ++c) d[c] = (uint8_t)std::clamp(s[c] + d[c] * (1.0f - a), 0.0f, 255.0f);
                }
            }
        }
    return SavePng(pngPath, img.data(), W, H, W * 4);
}

} // namespace q
