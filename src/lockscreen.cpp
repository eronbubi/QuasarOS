// QuasarOS - lock screen picture via the Windows LockScreen API (opt-in).
// Windows draws the lock screen itself; only the picture can be changed. The previous picture is
// backed up and restored. A Windows Spotlight lock screen cannot be switched back by an app,
// which is why this feature is off by default and the settings window says so.
#include "common.h"
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Storage.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.System.UserProfile.h>
#include <thread>

namespace q::sys {

static std::wstring BackupFile() { return g.dataDir + L"\\backup.ini"; }

static bool RunMta(const std::function<bool()>& fn) {
    bool ok = false;
    std::thread([&] {
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        try { ok = fn(); } catch (winrt::hresult_error const& e) {
            Log(L"lockscreen: %s (0x%08X)", e.message().c_str(), (unsigned)e.code());
        } catch (...) { Log(L"lockscreen: unknown error"); }
    }).join();
    return ok;
}

bool ApplyLockScreenPicture(const std::wstring& picture) {
    using namespace winrt::Windows::Storage;
    using namespace winrt::Windows::System::UserProfile;
    return RunMta([&] {
        bool changed;
        {
            std::lock_guard<std::recursive_mutex> bg(BackupMutex());
            KeyFile k;
            k.load(BackupFile());
            changed = k.has(L"lock.changed");
        }
        if (!changed) {
            // Copy the current picture so it can be put back even if Windows deletes its cache.
            // The slow part runs without holding the backup lock.
            auto stream = LockScreen::GetImageStream();
            std::wstring copy = g.dataDir + L"\\lockscreen-backup.jpg";
            bool copied = false;
            if (stream) {
                auto folder = StorageFolder::GetFolderFromPathAsync(g.dataDir).get();
                auto file = folder.CreateFileAsync(L"lockscreen-backup.jpg", CreationCollisionOption::ReplaceExisting).get();
                auto out = file.OpenAsync(FileAccessMode::ReadWrite).get();
                winrt::Windows::Storage::Streams::RandomAccessStream::CopyAndCloseAsync(stream.GetInputStreamAt(0), out.GetOutputStreamAt(0)).get();
                copied = true;
            }
            std::lock_guard<std::recursive_mutex> bg(BackupMutex());
            KeyFile k;
            k.load(BackupFile());
            if (!k.has(L"lock.changed")) {
                if (copied) k.set(L"lock.backup", copy);
                k.seti(L"lock.changed", 1);
                k.save(BackupFile());
            }
        }
        auto f = StorageFile::GetFileFromPathAsync(picture).get();
        LockScreen::SetImageFileAsync(f).get();
        Log(L"lockscreen picture set");
        return true;
    });
}

void RestoreLockScreenPicture() {
    using namespace winrt::Windows::Storage;
    using namespace winrt::Windows::System::UserProfile;
    KeyFile k;
    k.load(BackupFile());
    if (!k.has(L"lock.changed")) return;
    std::wstring copy = k.get(L"lock.backup");
    if (copy.empty() || GetFileAttributesW(copy.c_str()) == INVALID_FILE_ATTRIBUTES) return;
    RunMta([&] {
        auto f = StorageFile::GetFileFromPathAsync(copy).get();
        LockScreen::SetImageFileAsync(f).get();
        Log(L"lockscreen picture restored");
        return true;
    });
}

} // namespace q::sys
