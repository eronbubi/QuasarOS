// QuasarOS - the menu bar at the top of the primary screen.
#pragma once
#include "popup.h"
#include "shell.h"
#include "tray.h"

namespace q {

class MenuBar : public Layer {
public:
    bool init();
    int barHeight() const { return Si(26); }
    void focusChanged();
    void tick();                    // once per second (clock)
    void applySettings();           // clock options from settings.ini
    // Boot picture of the menu bar: drawn without the clock, which the boot splash draws live.
    bool hideClock = false;
    D2D1_RECT_F clockRect{};
    D2D1_COLOR_F clockColor{};
    void closeMenus() { popup_.close(); }
    void trayChanged();             // the notification area icons changed (tray.h)
    void testTray(int count);       // offscreen tests: made-up icons
    void testBattery(int percent, bool charging, bool lowPower);   // offscreen tests: a made-up battery
    void testOpenBattery();
    void testOpen(int index) { if (index >= 0 && index < (int)items_.size()) openItem(index); }   // self-test

    void update(float dt) override;
    bool usesGlass() const override { return false; }
    void draw(ID2D1DeviceContext* dc) override;
    void onMouseMove(float x, float y) override;
    void onMouseDown(float x, float y, int button) override;
    void onMouseLeave() override;
    void onDoubleClick(float x, float y) override;

private:
    enum Kind { kLogo, kApp, kMenu, kStatus, kTray, kTrayMore };
    enum Status { sWifi, sBattery, sSearch, sControl, sQuasar, sClock };
    struct Item {
        Kind kind;
        int id;                      // menu index or status id
        std::wstring text;
        D2D1_RECT_F r{};
    };
    void layout();
    int itemAt(float x) const;
    void openItem(int i);
    std::vector<MenuItem> buildMenu(const Item& it);
    std::wstring clockText() const;

    std::vector<Item> items_;
    std::vector<std::wstring> menuTitles_;
    HMENU appMenu_ = nullptr;        // real menu of the focused app (if it has one)
    int hot_ = -1, open_ = -1;
    PopupMenu popup_;
    float textLuma_ = 0.5f;
    bool darkText_ = true;
    std::wstring clock_;
    bool wifi_ = false, battery_ = false;
    int wifiBars_ = 3;
    float batteryLevel_ = 1;
    bool charging_ = false;
    bool onBattery_ = false;
    int batterySecs_ = -1;          // time left on battery (-1: unknown)
    std::vector<MenuItem> batteryMenu();
    // Notification area icons of other apps (tray.h); the ones without room sit behind "»".
    std::vector<tray::Icon> trayIcons_;
    std::vector<tray::Icon> trayMore_;
    std::map<uint64_t, ComPtr<ID2D1Bitmap>> trayBmps_;
    int trayHot_ = -1;
    ID2D1Bitmap* trayBitmap(ID2D1DeviceContext* dc, const tray::Icon& ic);
    void trayClick(int item, int button, bool dbl);
};
extern MenuBar* menubar;
std::wstring ClockText(bool weekday, bool date, bool seconds);

} // namespace q
