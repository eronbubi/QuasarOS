// QuasarOS - text editing for the built-in apps (Notes, Reminders, Calendar, Account): caret,
// selection with mouse and keyboard, clipboard, undo/redo, word wrap, single-line and password mode.
#pragma once
#include "shell.h"

namespace q {

// A text format of the UI font for editing: wrap = word wrap (multi-line), mono = monospaced.
IDWriteTextFormat* EditFont(float sizePx, bool wrap, int weight = 400, bool mono = false);

struct TextEdit {
    std::wstring text;
    size_t caret = 0, anchor = 0;
    bool multiline = true, password = false, focus = false;
    bool changed = false;          // set when the text changed; the owner resets it
    float scrollX = 0, scrollY = 0;
    double blinkAt = 0;
    D2D1_RECT_F box{};             // where it was drawn last (layer coordinates)
    // Styles the layout after it is made (title line, colours); runs again only when the text changes.
    std::function<void(IDWriteTextLayout*, const std::wstring&)> styler;
    float padTop = 0;              // space above the first line inside box (scrolls with the text)

    void set(const std::wstring& t);
    bool hasSel() const { return caret != anchor; }
    size_t selA() const { return std::min(caret, anchor); }
    size_t selB() const { return std::max(caret, anchor); }
    std::wstring selected() const { return text.substr(selA(), selB() - selA()); }

    // Draws into r; the format decides size and wrapping. Placeholder when empty and not focused.
    void draw(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, IDWriteTextFormat* f, D2D1_COLOR_F c,
              const std::wstring& placeholder = L"", D2D1_COLOR_F placeholderC = Rgba(0.5f, 0.5f, 0.5f, 1));
    // Height of the whole text at width w (to size a scroll area or a growing field).
    float contentHeight(IDWriteTextFormat* f, float w);

    // Input (layer coordinates). clicks: 1, 2 (word) or 3 (line).
    void mouseDown(float x, float y, bool shift, int clicks = 1);
    void mouseMove(float x, float y);
    void mouseUp() { dragging = false; }
    bool key(UINT vk);             // true if used
    bool chr(wchar_t c);           // true if used
    void insert(const std::wstring& s);
    void wheel(float delta);
    bool blinkOn() const;          // caret visible now

    // character index at a point (layer coordinates)
    size_t hit(float x, float y);

private:
    bool dragging = false;
    ComPtr<IDWriteTextLayout> lay;
    std::wstring layText;
    float layW = -1;
    IDWriteTextFormat* layFmt = nullptr;
    struct Undo { std::wstring text; size_t caret; };
    std::vector<Undo> undo, redo;
    double lastTyping = 0;

    std::wstring shown() const { return password ? std::wstring(text.size(), L'\u2022') : text; }
    IDWriteTextLayout* layout(IDWriteTextFormat* f, float w);
    void pushUndo(bool typing);
    void erase(size_t a, size_t b);
    void ensureVisible();
    D2D1_POINT_2F caretPoint(float* height = nullptr);
    size_t wordLeft(size_t i) const;
    size_t wordRight(size_t i) const;
    size_t lineStart(size_t i) const;
    size_t lineEnd(size_t i) const;
};

} // namespace q
