// QuasarOS - Dynamic Island: shared state of island.cpp, islandsys.cpp and notify.cpp.
#pragma once
#include "island.h"
#include "layer.h"

namespace q::isl {

// Settings (settings.ini, keys island*).
struct Options {
    bool on = true;
    int style = 0;              // 0 Dynamic Island (new, iPhone 18 Pro), 1 MacBook notch, 2 classic island (iPhone 14-17 Pro)
    bool music = true, volume = true, battery = true, audio = true, shot = true, copy = true;
    bool timer = true, privacy = true, keys = true, notify = true, banners = true;
    void load();
};
extern Options opt;
extern bool demo;               // --island-demo: synthetic data, nothing changes on the system

struct NotifyItem {
    std::wstring app, title, text;
    std::wstring icon;          // exe/lnk/"shell:AppsFolder\..." or a picture file
    std::wstring aumid;         // app that sent it (click activates it)
    double at = 0;              // NowSeconds()
    std::function<void()> onClick;
};

// ---- Events into the island (UI thread) ----
void OnVolume(float level, bool muted, bool show);
void OnAudioDevice(const std::wstring& name, int kind);       // kind 0 speaker, 1 headphones
void OnCharging(bool charging, int percent, bool show);
void OnCaps(bool on);
void OnPrivacy(const std::vector<std::wstring>& mic, const std::vector<std::wstring>& cam);
void OnNotification(const NotifyItem& n, bool popup);
bool FocusOn();
void SetCapsQuiet(bool on);     // state only, no info in the island
void SetFocusQuiet(bool on);

// ---- System monitors (islandsys.cpp, UI thread) ----
void SysStart();                // audio endpoint + device notifications, first poll
void SysStop();
void SysPoll();                 // battery, microphone/camera, Focus (about every 2 s)
void SysTrackForeground();      // every tick: notes when Windows' own Focus switches are in front
void SysVolumeKey(int dir);     // +1 up, -1 down, 0 mute toggle
float SysPeak();                // current output peak 0..1 (level bars)
bool SysHasBattery();
int SysBatteryPercent();
void SysCapsResync();
std::wstring SysProbe();        // read-only check of all sources (headless "island-probe")

// ---- Notifications source + floating layers (notify.cpp, UI thread) ----
void NotifyStart();
void NotifyStop();
void BannerShow(const NotifyItem& n);
void ThumbShow(const std::wstring& pngPath);
void FloatersHide(bool hidden);
void FloatersClear();
void FloatersSettle();
void FloatersShotHide(bool hide);   // screenshots: leave banners and thumbnail out          // demo: jump to the end of the slide animations
extern std::wstring notifySource;
extern bool notifyForceDb;   // "listener", "database" or "" (for the log/report)

// ---- Pictures ----
// Decoded picture scaled to fit maxPx (cached by path); nullptr while missing.
ID2D1Bitmap* LoadPicture(ID2D1DeviceContext* dc, const std::wstring& path, int maxPx);
ComPtr<ID2D1Bitmap> DecodePicture(ID2D1DeviceContext* dc, const uint8_t* data, size_t n, int maxPx);
// Icon for a notification (exe, AppsFolder id, picture file).
void DrawNotifyIcon(ID2D1DeviceContext* dc, const std::wstring& icon, const D2D1_RECT_F& r, float alpha);
std::wstring Ago(double at);

// Small glyphs used by the island and the banners.
void GlyphHeadphones(ID2D1DeviceContext* dc, float cx, float cy, float size, const D2D1_COLOR_F& c);
void GlyphMic(ID2D1DeviceContext* dc, float cx, float cy, float size, const D2D1_COLOR_F& c);
void GlyphCamera(ID2D1DeviceContext* dc, float cx, float cy, float size, const D2D1_COLOR_F& c);
void GlyphTimer(ID2D1DeviceContext* dc, float cx, float cy, float size, const D2D1_COLOR_F& c, float frac);
void GlyphCaps(ID2D1DeviceContext* dc, float cx, float cy, float size, const D2D1_COLOR_F& c);
void GlyphCheck(ID2D1DeviceContext* dc, float cx, float cy, float size, const D2D1_COLOR_F& c);
void GlyphCross(ID2D1DeviceContext* dc, float cx, float cy, float size, const D2D1_COLOR_F& c, float width);
void GlyphBolt(ID2D1DeviceContext* dc, float cx, float cy, float size, const D2D1_COLOR_F& c);
void GlyphDocs(ID2D1DeviceContext* dc, float cx, float cy, float size, const D2D1_COLOR_F& c);
void Ring(ID2D1DeviceContext* dc, float cx, float cy, float r, float width, float frac, const D2D1_COLOR_F& track,
          const D2D1_COLOR_F& c);

} // namespace q::isl
