// QuasarOS - the Dock.
#pragma once
#include "popup.h"
#include "shell.h"

namespace q {

class Dock : public Layer {
public:
    bool init();
    void refresh();                       // rebuild from pins + running windows
    int reservedHeight() const;           // space kept free at the bottom of the screen
    void applySettings();                 // re-reads the Dock options from settings.ini
    bool sampleClamp(RECT& screen) const override;
    D2D1_RECT_F barRect() const;          // layer-local

    void update(float dt) override;
    bool animating() const override;
    void glassShapes(std::vector<GlassShape>& out) override;
    void draw(ID2D1DeviceContext* dc) override;
    void onMouseMove(float x, float y) override;
    void onMouseDown(float x, float y, int button) override;
    void onMouseUp(float x, float y, int button) override;
    void onMouseLeave() override;

private:
    enum Type { tApp, tApps, tSep, tDownloads, tTrash };
    struct Item {
        Type type = tApp;
        AppEntry app;
        bool pinned = false;
        bool running = false;
        float x = 0;                      // layout position (layer-local, left edge of tile)
        double bounceStart = 0;           // >0 while bouncing
        Spring press;
    };
    void loadPins();
    void savePins();
    void layoutItems();
    int itemAt(float x, float y) const;
    float iconSize() const { return S(50); }
    float tileW() const { return S(58); }
    void contextMenu(int i);
    void updateRegion();
    float bounceOffset(const Item& it) const;

    std::vector<Item> items_;
    std::vector<AppEntry> pins_;
    int hover_ = -1, pressed_ = -1;
    Spring tip_;                          // tooltip fade
    std::wstring tipText_;
    float tipX_ = 0;
    float barW_ = 0;
    PopupMenu menu_;
    bool bounce_ = true;                  // bounce while an app opens
    bool dots_ = true;                    // dots under open apps
};
extern Dock* dock;

} // namespace q
