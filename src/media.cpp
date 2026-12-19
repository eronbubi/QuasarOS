// QuasarOS - "Now Playing" via the Windows media session API (works with Spotify, browsers, etc.).
// All WinRT calls run on a background MTA thread; the UI only reads a cached snapshot.
#include "common.h"
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Media.Control.h>
#include <thread>
#include <mutex>
#include <condition_variable>
#include <atomic>
#include <deque>

#pragma comment(lib, "windowsapp.lib")

namespace q::media {

struct Info { bool has = false; bool playing = false; std::wstring title, artist, app; };

using namespace winrt::Windows::Media::Control;

static std::mutex g_mx;
static std::condition_variable g_cv;
static Info g_info;
static std::deque<int> g_cmds;          // 1 play/pause, 2 next, 3 previous
static std::atomic<bool> g_poll{false}, g_threadUp{false};
static std::atomic<int> g_version{0};

static void Worker() {
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    GlobalSystemMediaTransportControlsSessionManager mgr{nullptr};
    try { mgr = GlobalSystemMediaTransportControlsSessionManager::RequestAsync().get(); } catch (...) {}
    for (;;) {
        int cmd = 0;
        {
            std::unique_lock<std::mutex> l(g_mx);
            g_cv.wait_for(l, std::chrono::milliseconds(1500), [] { return !g_cmds.empty(); });
            if (!g_cmds.empty()) { cmd = g_cmds.front(); g_cmds.pop_front(); }
            else if (!g_poll) continue;
        }
        if (!mgr) continue;
        try {
            auto s = mgr.GetCurrentSession();
            Info in;
            if (s) {
                if (cmd == 1) s.TryTogglePlayPauseAsync().get();
                if (cmd == 2) s.TrySkipNextAsync().get();
                if (cmd == 3) s.TrySkipPreviousAsync().get();
                auto props = s.TryGetMediaPropertiesAsync().get();
                in.has = true;
                in.title = props.Title().c_str();
                in.artist = props.Artist().c_str();
                in.app = s.SourceAppUserModelId().c_str();
                in.playing = s.GetPlaybackInfo().PlaybackStatus() == GlobalSystemMediaTransportControlsSessionPlaybackStatus::Playing;
            }
            std::lock_guard<std::mutex> l(g_mx);
            bool changed = in.has != g_info.has || in.playing != g_info.playing || in.title != g_info.title || in.artist != g_info.artist;
            g_info = in;
            if (changed) g_version++;
        } catch (...) {}
    }
}

static void EnsureThread() {
    if (g_threadUp.exchange(true)) return;
    std::thread(Worker).detach();
}

void SetPolling(bool on) {
    EnsureThread();
    g_poll = on;
    g_cv.notify_all();
}

Info Get() {
    std::lock_guard<std::mutex> l(g_mx);
    return g_info;
}

int Version() { return g_version; }

void Command(int c) {
    EnsureThread();
    {
        std::lock_guard<std::mutex> l(g_mx);
        g_cmds.push_back(c);
    }
    g_cv.notify_all();
}

} // namespace q::media
