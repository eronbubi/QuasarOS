// QuasarOS - base for the built-in apps (Notes, Reminders, Calculator, Activity Monitor, Calendar,
// Screen Time, Account): a macOS style window with shadow, traffic lights, optional sidebar and a
// toolbar that moves the window; common colours and small controls.
#pragma once
#include "layer.h"
#include "popup.h"
#include "textedit.h"

namespace q {

struct AppPal {
    D2D1_COLOR_F bg, side, text, sub, faint, field, sep, hover, sel, border, card;
};
AppPal Pal();

// Small controls drawn the same way in every app.
void DrawPushButton(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, const std::wstring& text, bool primary, bool hover, bool enabled = true);
void DrawSearchField(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, TextEdit& e, const std::wstring& placeholder);
void DrawField(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, TextEdit& e, const std::wstring& placeholder, float fontPx = 13);
void DrawCheck(ID2D1DeviceContext* dc, D2D1_POINT_2F c, float radius, bool on, D2D1_COLOR_F color);
void DrawSegments(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, const std::vector<std::wstring>& items, int sel);
int SegmentAt(const D2D1_RECT_F& r, int count, float x, float y);
void DrawPlusGlyph(ID2D1DeviceContext* dc, D2D1_POINT_2F c, float s, D2D1_COLOR_F col, float w);

class AppWindow : public Layer {
public:
    std::wstring key;                 // identity in the Dock (quasaros.notes ...)

    void openApp();                   // create on first use, show, bring to front
    void closeApp();
    bool isOpen() const { return hwnd && visible(); }
    void refreshNow() { invalidate(); }
    void focus(TextEdit* e);

    // Layer
    void draw(ID2D1DeviceContext* dc) override;
    void onMouseMove(float x, float y) override;
    void onMouseDown(float x, float y, int button) override;
    void onMouseUp(float x, float y, int button) override;
    void onDoubleClick(float x, float y) override;
    void onMouseLeave() override;
    void onWheel(float delta) override;
    bool onKey(UINT vk, bool down) override;
    void onChar(wchar_t c) override;
    void onCloseRequest() override { closeApp(); }
    LRESULT onOtherMessage(UINT msg, WPARAM wp, LPARAM lp, bool& handled) override;
    bool usesGlass() const override { return false; }
    bool darkContent() const override { return g.dark; }
    HCURSOR cursor() const override;

protected:
    float contentW = 760, contentH = 520;   // design px
    float sidebarW = 0;                      // design px, 0 = none
    float toolbarH = 52;                     // design px
    bool zoomed = false;
    float mx = -1, my = -1;
    int clicks = 1;
    PopupMenu menu;
    TextEdit* focused = nullptr;

    float M() const { return S(40); }
    D2D1_RECT_F win() const { return D2D1::RectF(M(), M(), (float)w - M(), (float)h - M()); }
    D2D1_RECT_F sidebar() const;
    D2D1_RECT_F toolbar() const;
    D2D1_RECT_F body() const;
    bool hot(const D2D1_RECT_F& r) const { return PtIn(r, mx, my); }
    void popup(std::vector<MenuItem> items, float x, float y);
    POINT screenPt(float px, float py) const { return POINT{x + (LONG)px, y + (LONG)py}; }

    virtual std::wstring windowTitle() const = 0;
    virtual void drawSidebar(ID2D1DeviceContext* dc, const D2D1_RECT_F& r) {}
    virtual void drawToolbar(ID2D1DeviceContext* dc, const D2D1_RECT_F& r);
    virtual void drawBody(ID2D1DeviceContext* dc, const D2D1_RECT_F& r) = 0;
    virtual bool toolbarControl(float x, float y) const { return false; }
    virtual void down(float x, float y, int button) {}
    virtual void move(float x, float y) {}
    virtual void up(float x, float y, int button) {}
    virtual void wheel(float delta) {}
    virtual bool keyDown(UINT vk) { return false; }
    virtual void chr(wchar_t c) {}
    virtual void opened() {}
    virtual void closed() {}
    virtual void tick() {}                     // every 500 ms while open
    virtual void drawIconSmall(ID2D1DeviceContext* dc, const D2D1_RECT_F& r);
    void place();

private:
    int pressLight = -1;
    bool hoverLights = false;
    bool dragText = false;
    double lastDown = 0;
    float lastDownX = 0, lastDownY = 0;
    D2D1_POINT_2F lightCenter(int i) const;
    int lightAt(float x, float y) const;
    void create_();
};

} // namespace q
