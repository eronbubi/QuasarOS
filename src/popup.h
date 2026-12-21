// QuasarOS - glass popup menus (menu bar menus, dock context menus).
#pragma once
#include "layer.h"

namespace q {
float PopupMargin();

struct MenuItem {
    std::wstring text;
    std::wstring shortcut;              // shown right-aligned, e.g. "⌃S"
    bool separator = false;
    bool disabled = false;
    bool checked = false;
    bool header = false;                // small grey section title
    std::function<void()> action;
    std::vector<MenuItem> sub;

    static MenuItem Sep() { MenuItem m; m.separator = true; return m; }
    static MenuItem Header(const std::wstring& t) { MenuItem m; m.text = t; m.header = true; m.disabled = true; return m; }
};

class PopupMenu : public Layer {
public:
    // Opens at screen point (top-left of the menu). Returns immediately; actions run on click.
    void open(std::vector<MenuItem> items, int screenX, int screenY, std::function<void()> onClose = nullptr,
              bool alignRight = false);
    // Before open(): the button (screen rect) the menu grows out of. Without it: a drop at the menu's corner.
    void growFrom(const RECT& screen) { from_ = screen; hasFrom_ = true; }
    void close();
    bool isOpen() const { return open_; }
    bool containsScreenPoint(POINT p) const;

    void update(float dt) override;
    bool animating() const override { return !appear_.settled(); }
    D2D1_RECT_F inkRect() const override { return menuRect(); }
    void glassShapes(std::vector<GlassShape>& out) override;
    void draw(ID2D1DeviceContext* dc) override;
    void onMouseMove(float x, float y) override;
    void onMouseUp(float x, float y, int button) override;
    void onMouseLeave() override;

private:
    struct Row { float y, h; int index; };
    void layoutRows();
    D2D1_RECT_F menuRect() const;
    D2D1_RECT_F glassRect() const;      // the glass now, between seed_ and menuRect()
    int rowAt(float y) const;
    void openSub(int index);

    std::vector<MenuItem> items_;
    std::vector<Row> rows_;
    std::function<void()> onClose_;
    int hover_ = -1;
    bool open_ = false;
    float menuW_ = 0, menuH_ = 0, pad_ = 0;
    Spring appear_;
    RECT from_{};
    bool hasFrom_ = false;
    D2D1_RECT_F seed_{};
    bool growing_ = false;              // the whole layer is in its window region until the menu has its size
    std::unique_ptr<PopupMenu> child_;
    int childIndex_ = -1;
    PopupMenu* parent_ = nullptr;
};

// Closes every open popup menu (e.g. on a click elsewhere).
void CloseAllPopups();
bool AnyPopupOpen();
// Called by the global mouse hook; closes popups the click is not inside of.
void PopupsOnGlobalClick(POINT p);
// Shortcut text helper: builds "⌃⇧S" style labels.
std::wstring ShortcutLabel(bool ctrl, bool shift, bool alt, const std::wstring& key);

} // namespace q
