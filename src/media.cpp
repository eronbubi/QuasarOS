// QuasarOS - "Now Playing" via the Windows media session API (works with Spotify, browsers, etc.).
// All WinRT calls run on a background MTA thread; the UI only reads a cached snapshot.
#include "common.h"
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Media.Control.h>
#include <winrt/Windows.Storage.Streams.h>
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

// ---- QuasarOS 2.0: Dynamic Island (album art, playback position) ----------------------
struct Extra {
    double position = 0, duration = 0;   // seconds; duration 0 = the player reports no timeline
    double sampledAt = 0;                // NowSeconds() at which position was true
    int artVersion = 0;                  // changes with the picture
    std::shared_ptr<std::vector<uint8_t>> art;   // encoded picture (PNG/JPEG) or null
};
static std::atomic<bool> g_pollIsland{false};
static Extra g_extra;
static std::wstring g_artKey;

static void ReadExtra(const GlobalSystemMediaTransportControlsSession& s, const GlobalSystemMediaTransportControlsSessionMediaProperties& props,
                      const Info& in) {
    using namespace winrt::Windows::Storage::Streams;
    Extra ex;
    {
        std::lock_guard<std::mutex> l(g_mx);
        ex = g_extra;
    }
    try {
        auto tl = s.GetTimelineProperties();
        double start = std::chrono::duration<double>(tl.StartTime()).count();
        double end = std::chrono::duration<double>(tl.EndTime()).count();
        double pos = std::chrono::duration<double>(tl.Position()).count();
        double age = std::chrono::duration<double>(winrt::clock::now() - tl.LastUpdatedTime()).count();
        if (age < 0 || age > 24 * 3600) age = 0;
        ex.duration = std::max(0.0, end - start);
        ex.position = std::max(0.0, pos - start);
        ex.sampledAt = NowSeconds() - (in.playing ? age : 0);
    } catch (...) { ex.duration = 0; }
    std::wstring key = in.app + L"|" + in.title + L"|" + in.artist;
    if (key != g_artKey) {
        g_artKey = key;
        ex.art.reset();
        try {
            if (auto th = props.Thumbnail()) {
                auto st = th.OpenReadAsync().get();
                uint64_t n = st.Size();
                if (n > 0 && n < 16 * 1024 * 1024) {
                    Buffer buf((uint32_t)n);
                    auto got = st.ReadAsync(buf, (uint32_t)n, InputStreamOptions::None).get();
                    ex.art = std::make_shared<std::vector<uint8_t>>(got.data(), got.data() + got.Length());
                }
            }
        } catch (...) {}
        ex.artVersion++;
    }
    std::lock_guard<std::mutex> l(g_mx);
    g_extra = ex;
}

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
            else if (!g_poll && !g_pollIsland) continue;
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
                if (g_pollIsland) ReadExtra(s, props, in);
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

void SetIslandPolling(bool on) {
    EnsureThread();
    g_pollIsland = on;
    g_cv.notify_all();
}

Extra GetExtra() {
    std::lock_guard<std::mutex> l(g_mx);
    return g_extra;
}

void Command(int c) {
    EnsureThread();
    {
        std::lock_guard<std::mutex> l(g_mx);
        g_cmds.push_back(c);
    }
    g_cv.notify_all();
}

} // namespace q::media
