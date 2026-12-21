// QuasarOS - the Dock.
#pragma once
#include "popup.h"
#include "shell.h"

namespace q {

class Dock : public Layer {
public:
    bool init();
    void refresh();
    void logItems();   // headless: the built-in apps in the Dock with their badges (other apps are not named)                       // rebuild from pins + running windows
    int reservedHeight() const;           // space kept free at the bottom of the screen
    void applySettings();                 // re-reads the Dock options from settings.ini
    void reloadPins() { loadPins(); refresh(); }   // 3.0: dock.ini came from the QuasarOS Account
    bool sampleClamp(RECT& screen) const override;
    D2D1_RECT_F barRect() const;          // layer-local
    bool iconScreenRect(const std::wstring& key, D2D1_RECT_F& out) const;   // where an app's icon is
    int selfTest();                       // headless: remove from Dock and the recent-app rules, returns failures

    void update(float dt) override;
    bool animating() const override;
    void glassShapes(std::vector<GlassShape>& out) override;
    bool clearInk() const override { return true; }     // dots and lines follow the wallpaper
    bool inkTheme() const override { return false; }    // the icons keep the system's look
    void draw(ID2D1DeviceContext* dc) override;
    void onMouseMove(float x, float y) override;
    void onMouseDown(float x, float y, int button) override;
    void onMouseUp(float x, float y, int button) override;
    void onMouseLeave() override;
    void onCaptureLost() override;

private:
    enum Type { tApp, tApps, tSep, tDownloads, tTrash };
    struct Item {
        Type type = tApp;
        AppEntry app;
        bool pinned = false;
        bool running = false;
        float x = 0;                      // layout position (layer-local, left edge of tile)
        float lw = 0;                     // current tile width (magnified, while appearing/leaving)
        float ls = 1;                     // current icon scale
        double bounceStart = 0;           // >0 while bouncing
        Spring press;
        Spring life;                      // 0..1: slides in when added, out when removed
        bool dying = false;
    };
    struct Puff { float x, y; double t0; };
    void loadPins();
    void savePins();
    void layoutItems();
    int itemAt(float x, float y) const;
    float iconBottom() const;             // layer-local baseline of the icons
    float extraHeight() const;            // room above the bar the magnified icons need
    int indexOfKey(const std::wstring& key) const;
    void drawPuff(ID2D1DeviceContext* dc, const Puff& p) const;
    float iconSize() const { return S(50); }
    float tileW() const { return S(58); }
    void contextMenu(int i);
    void removeFromDock(const std::wstring& key);   // unpin and drop from the recent apps
    void updateRegion();
    float bounceOffset(const Item& it) const;

    std::vector<Item> items_;
    std::vector<AppEntry> pins_;
    int hover_ = -1, pressed_ = -1;
    Spring tip_;                          // tooltip fade
    std::wstring tipText_;
    float tipX_ = 0, tipY_ = 0;
    float barW_ = 0;
    PopupMenu menu_;
    bool bounce_ = true;                  // bounce while an app opens
    bool dots_ = true;                    // dots under open apps
    bool recents_ = true;                 // recently used apps after the open ones (setting dockRecents)
    std::vector<AppEntry> recent_;        // newest first, at most 3, this session only
    bool magOn_ = true;                   // macOS magnification
    float magMax_ = 1.65f;
    Spring mag_;                          // 0..1 how much of the magnification is shown
    float mouseX_ = -1;
    bool firstRefresh_ = true;
    // Dragging an icon off the Dock removes it ("puff").
    std::wstring dragKey_;
    bool dragging_ = false, dragOut_ = false;
    float downX_ = 0, downY_ = 0, dragX_ = 0, dragY_ = 0;
    std::vector<Puff> puffs_;
};
extern Dock* dock;

} // namespace q
