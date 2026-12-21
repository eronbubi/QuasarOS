// QuasarOS - installed apps (Start menu / AppsFolder), running windows, launching and activating.
#pragma once
#include "common.h"

namespace q {

struct AppEntry {
    std::wstring name;       // display name
    std::wstring parsing;    // AppsFolder parsing name (AUMID or resolved exe path)
    std::wstring launch;     // what to ShellExecute
    std::wstring iconPath;   // what to ask the shell for an icon
    std::wstring key;        // lowercase identity used to match running windows
};

struct WinInfo {
    HWND hwnd;
    std::wstring title;
    std::wstring key;        // same identity scheme as AppEntry::key
    std::wstring exe;
    bool minimized;
};

namespace apps {
    // All launchable apps from the Windows AppsFolder (desktop + Store apps). Cached.
    const std::vector<AppEntry>& All(bool refresh = false);
    // Apps the user pinned to the Windows taskbar (used as default dock pins).
    std::vector<AppEntry> TaskbarPins();
    // Finds an entry by key; returns nullptr if unknown.
    const AppEntry* ByKey(const std::wstring& key);
    // Builds an entry for a running window's app that is not in the AppsFolder.
    AppEntry FromWindow(const WinInfo& w);

    // Top-level windows the user can switch to, front-to-back.
    std::vector<WinInfo> Windows();
    std::wstring KeyForWindow(HWND h, std::wstring* exeOut = nullptr);
    bool IsSwitchable(HWND h);

    void Launch(const AppEntry& a);
    void Activate(HWND h);
    void ForceForeground(HWND h);
    void ActivateApp(const std::wstring& key);   // brings the app's windows forward
    void CloseApp(const std::wstring& key);
    void Open(const std::wstring& pathOrUrl);
    // QuasarOS file manager "Dateien" (QuasarFiles.exe next to QuasarOS.exe)
    // Loads the app list on a background thread; done() runs on the UI thread afterwards.
    void LoadAllAsync(std::function<void()> done);
    bool Loading();                       // the background load runs
    std::wstring FilesExe();
    bool FilesEnabled();
    void OpenInFiles(const std::wstring& path);   // "" = Dieser PC
}

} // namespace q
