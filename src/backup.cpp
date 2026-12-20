// QuasarOS - backing up and moving the settings and the data of the built-in apps to another PC:
// one .quasarbackup file (a list of files with their bytes). The QuasarOS Account uses the same
// file list for the sync.
#include "backup.h"
#include "shell.h"
#include <shobjidl.h>
#include <fstream>
#include <sstream>

namespace q::backup {

// What belongs to the user, not to this PC (no screen time, no desktop icon places, no log).
std::vector<std::wstring> Files() {
    std::vector<std::wstring> out = {L"settings.ini", L"dock.ini", L"glass.ini", L"widgets.ini", L"widgets-data.ini",
                                     L"notes.txt", L"reminders.txt", L"calendar.txt", L"calculator-history.txt"};
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((g.dataDir + L"\\cal-*.ics").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do out.push_back(fd.cFileName); while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    return out;
}

static bool ReadFileBytes(const std::wstring& path, std::string& out) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return false;
    std::stringstream ss;
    ss << f.rdbuf();
    out = ss.str();
    return true;
}

static bool SafeName(const std::wstring& n) {
    if (n.empty() || n.size() > 80) return false;
    for (wchar_t c : n) if (!(iswalnum(c) || c == L'.' || c == L'-' || c == L'_')) return false;
    if (n.find(L"..") != std::wstring::npos) return false;
    auto list = Files();
    if (std::find(list.begin(), list.end(), n) != list.end()) return true;
    return n.rfind(L"cal-", 0) == 0 && n.size() > 8 && n.compare(n.size() - 4, 4, L".ics") == 0;
}

std::string Pack() {
    std::string out = "QUASAROS-BACKUP 1\n";
    for (auto& name : Files()) {
        std::string data;
        if (!ReadFileBytes(g.dataDir + L"\\" + name, data)) continue;
        out += "FILE " + WideToUtf8(name) + " " + std::to_string(data.size()) + "\n";
        out += data;
        out += "\n";
    }
    out += "END\n";
    return out;
}

bool Unpack(const std::string& blob, std::wstring& err) {
    if (blob.rfind("QUASAROS-BACKUP 1\n", 0) != 0) { err = T(L"Das ist keine QuasarOS-Sicherung.", L"This is not a QuasarOS backup."); return false; }
    size_t p = 18;
    std::vector<std::pair<std::wstring, std::string>> files;
    while (p < blob.size()) {
        size_t nl = blob.find('\n', p);
        if (nl == std::string::npos) break;
        std::string line = blob.substr(p, nl - p);
        p = nl + 1;
        if (line == "END") break;
        if (line.rfind("FILE ", 0) != 0) { err = T(L"Die Sicherung ist beschädigt.", L"The backup is damaged."); return false; }
        size_t sp = line.rfind(' ');
        std::wstring name = Utf8ToWide(line.substr(5, sp - 5));
        size_t len = (size_t)_strtoui64(line.c_str() + sp + 1, nullptr, 10);
        if (p + len > blob.size() || !SafeName(name)) { err = T(L"Die Sicherung ist beschädigt.", L"The backup is damaged."); return false; }
        files.push_back({name, blob.substr(p, len)});
        p += len + 1;
    }
    if (files.empty()) { err = T(L"Die Sicherung ist leer.", L"The backup is empty."); return false; }
    for (auto& f : files) {
        std::wstring path = g.dataDir + L"\\" + f.first, tmp = path + L".tmp";
        {
            std::ofstream o(tmp, std::ios::binary | std::ios::trunc);
            o.write(f.second.data(), (std::streamsize)f.second.size());
        }
        MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING);
    }
    Log(L"backup: %d files restored", (int)files.size());
    return true;
}

static std::wstring PickFile(HWND owner, bool save) {
    ComPtr<IFileDialog> dlg;
    if (FAILED(CoCreateInstance(save ? CLSID_FileSaveDialog : CLSID_FileOpenDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return L"";
    COMDLG_FILTERSPEC spec[] = {{T(L"QuasarOS-Sicherung", L"QuasarOS backup"), L"*.quasarbackup"}};
    dlg->SetFileTypes(1, spec);
    dlg->SetDefaultExtension(L"quasarbackup");
    if (save) {
        SYSTEMTIME st;
        GetLocalTime(&st);
        wchar_t name[80];
        swprintf_s(name, L"QuasarOS %04d-%02d-%02d.quasarbackup", st.wYear, st.wMonth, st.wDay);
        dlg->SetFileName(name);
    }
    if (FAILED(dlg->Show(owner))) return L"";
    ComPtr<IShellItem> it;
    PWSTR p = nullptr;
    std::wstring out;
    if (SUCCEEDED(dlg->GetResult(&it)) && SUCCEEDED(it->GetDisplayName(SIGDN_FILESYSPATH, &p)) && p) { out = p; CoTaskMemFree(p); }
    return out;
}

void ExportDialog(HWND owner) {
    std::wstring file = PickFile(owner, true);
    if (file.empty()) return;
    std::string blob = Pack();
    std::ofstream o(file, std::ios::binary | std::ios::trunc);
    o.write(blob.data(), (std::streamsize)blob.size());
    bool ok = (bool)o;
    o.close();
    Log(L"backup: saved %s (%d bytes) %s", file.c_str(), (int)blob.size(), ok ? L"ok" : L"failed");
    MessageBoxW(owner, ok ? T(L"Die Sicherung ist gespeichert. Öffne sie auf dem anderen PC unter Einstellungen → Allgemein → Wiederherstellen.",
                             L"The backup is saved. Open it on the other PC under Settings → General → Restore.")
                          : T(L"Die Sicherung konnte nicht gespeichert werden.", L"The backup could not be saved."),
                L"QuasarOS", MB_OK | (ok ? MB_ICONINFORMATION : MB_ICONWARNING));
}

void ImportDialog(HWND owner) {
    std::wstring file = PickFile(owner, false);
    if (file.empty()) return;
    std::string blob;
    if (!ReadFileBytes(file, blob)) return;
    if (MessageBoxW(owner, T(L"Einstellungen, Dock, Widgets, Notizen, Erinnerungen und Kalender werden durch die Sicherung ersetzt. QuasarOS startet danach neu. Fortfahren?",
                             L"Settings, Dock, widgets, notes, reminders and calendars are replaced by the backup. QuasarOS restarts afterwards. Continue?"),
                    L"QuasarOS", MB_YESNO | MB_ICONQUESTION) != IDYES)
        return;
    std::wstring err;
    if (!Unpack(blob, err)) { MessageBoxW(owner, err.c_str(), L"QuasarOS", MB_OK | MB_ICONWARNING); return; }
    RequestRestart(L"backup restored");
}

} // namespace q::backup
