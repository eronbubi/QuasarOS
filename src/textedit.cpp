// QuasarOS - text editing for the built-in apps (see textedit.h).
#include "textedit.h"
#include "textfield.h"
#include <map>

namespace q {

IDWriteTextFormat* EditFont(float sizePx, bool wrap, int weight, bool mono) {
    static std::map<std::wstring, ComPtr<IDWriteTextFormat>> cache;
    std::wstring key = std::to_wstring((int)(sizePx * 4)) + (wrap ? L"w" : L"n") + std::to_wstring(weight) + (mono ? L"m" : L"p");
    auto it = cache.find(key);
    if (it != cache.end()) return it->second.Get();
    ComPtr<IDWriteTextFormat> f;
    std::wstring fam = mono ? L"Cascadia Mono" : UiFontFamily();
    if (FAILED(gfx.dw->CreateTextFormat(fam.c_str(), nullptr, (DWRITE_FONT_WEIGHT)weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                        sizePx, LocaleName(), &f)) &&
        FAILED(gfx.dw->CreateTextFormat(L"Consolas", nullptr, (DWRITE_FONT_WEIGHT)weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL,
                                        sizePx, LocaleName(), &f)))
        return Font(sizePx);
    f->SetWordWrapping(wrap ? DWRITE_WORD_WRAPPING_WRAP : DWRITE_WORD_WRAPPING_NO_WRAP);
    f->SetParagraphAlignment(wrap ? DWRITE_PARAGRAPH_ALIGNMENT_NEAR : DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    cache[key] = f;
    return f.Get();
}

void TextEdit::set(const std::wstring& t) {
    text = t;
    caret = anchor = t.size();
    undo.clear();
    redo.clear();
    scrollX = scrollY = 0;
    lay.Reset();
}

IDWriteTextLayout* TextEdit::layout(IDWriteTextFormat* f, float w) {
    std::wstring s = shown();
    if (lay && f == layFmt && w == layW && s == layText) return lay.Get();
    lay.Reset();
    gfx.dw->CreateTextLayout(s.c_str(), (UINT32)s.size(), f, multiline ? std::max(1.0f, w) : 100000.0f, multiline ? 100000.0f : std::max(1.0f, box.bottom - box.top), &lay);
    if (lay && styler) styler(lay.Get(), s);
    layText = s;
    layW = w;
    layFmt = f;
    return lay.Get();
}

float TextEdit::contentHeight(IDWriteTextFormat* f, float w) {
    IDWriteTextLayout* l = layout(f, w);
    if (!l) return 0;
    DWRITE_TEXT_METRICS m{};
    l->GetMetrics(&m);
    return m.height;
}

bool TextEdit::blinkOn() const {
    double t = NowSeconds() - blinkAt;
    return fmod(t, 1.06) < 0.6;
}

D2D1_POINT_2F TextEdit::caretPoint(float* height) {
    if (!lay) return D2D1::Point2F(0, 0);
    DWRITE_HIT_TEST_METRICS hm{};
    float px = 0, py = 0;
    lay->HitTestTextPosition((UINT32)std::min(caret, text.size()), FALSE, &px, &py, &hm);
    if (height) *height = hm.height;
    return D2D1::Point2F(px, py);
}

void TextEdit::ensureVisible() {
    if (!lay || box.right - box.left <= 1) return;   // not drawn yet: draw() scrolls
    float hgt = 0;
    D2D1_POINT_2F p = caretPoint(&hgt);
    float vw = box.right - box.left, vh = box.bottom - box.top;
    if (multiline) {
        if (p.y < scrollY) scrollY = p.y;
        if (p.y + hgt > scrollY + vh) scrollY = p.y + hgt - vh;
        DWRITE_TEXT_METRICS m{};
        lay->GetMetrics(&m);
        scrollY = std::clamp(scrollY, 0.0f, std::max(0.0f, m.height - vh));
    } else {
        if (p.x < scrollX) scrollX = p.x;
        if (p.x > scrollX + vw - 2) scrollX = p.x - vw + 2;
        scrollX = std::max(0.0f, scrollX);
    }
}

void TextEdit::draw(ID2D1DeviceContext* dc, const D2D1_RECT_F& r, IDWriteTextFormat* f, D2D1_COLOR_F c,
                    const std::wstring& placeholder, D2D1_COLOR_F placeholderC) {
    box = r;
    IDWriteTextLayout* l = layout(f, r.right - r.left);
    if (!l) return;
    {
        DWRITE_TEXT_METRICS m{};
        l->GetMetrics(&m);
        if (multiline) scrollY = std::clamp(scrollY, 0.0f, std::max(0.0f, m.height - (r.bottom - r.top)));
        else {
            scrollX = std::clamp(scrollX, 0.0f, std::max(0.0f, m.widthIncludingTrailingWhitespace - (r.right - r.left) + 2));
            if (focus) ensureVisible();
        }
    }
    dc->PushAxisAlignedClip(r, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    if (text.empty() && !placeholder.empty()) {
        ComPtr<IDWriteTextLayout> pl;
        gfx.dw->CreateTextLayout(placeholder.c_str(), (UINT32)placeholder.size(), f, multiline ? r.right - r.left : 100000.0f, multiline ? 100000.0f : r.bottom - r.top, &pl);
        if (pl) dc->DrawTextLayout(D2D1::Point2F(r.left, r.top), pl.Get(), Brush(dc, placeholderC));
    }
    D2D1_POINT_2F o = D2D1::Point2F(r.left - scrollX, r.top - scrollY);
    if (hasSel()) {
        UINT32 n = 0;
        l->HitTestTextRange((UINT32)selA(), (UINT32)(selB() - selA()), o.x, o.y, nullptr, 0, &n);
        std::vector<DWRITE_HIT_TEST_METRICS> hm(n);
        if (n && SUCCEEDED(l->HitTestTextRange((UINT32)selA(), (UINT32)(selB() - selA()), o.x, o.y, hm.data(), n, &n)))
            for (auto& m : hm)
                dc->FillRectangle(D2D1::RectF(m.left, m.top, m.left + std::max(m.width, 3.0f), m.top + m.height), Brush(dc, focus ? Accent(0.32f) : Rgba(0.5f, 0.5f, 0.5f, 0.25f)));
    }
    dc->DrawTextLayout(o, l, Brush(dc, c));
    if (focus && !hasSel() && blinkOn()) {
        float hgt = 0;
        D2D1_POINT_2F p = caretPoint(&hgt);
        if (hgt <= 0) hgt = 16;
        dc->FillRectangle(D2D1::RectF(o.x + p.x, o.y + p.y, o.x + p.x + std::max(1.5f, hgt / 12), o.y + p.y + hgt), Brush(dc, Accent()));
    }
    dc->PopAxisAlignedClip();
}

size_t TextEdit::hit(float x, float y) {
    if (!lay) return text.size();
    BOOL trailing = FALSE, inside = FALSE;
    DWRITE_HIT_TEST_METRICS hm{};
    lay->HitTestPoint(x - box.left + scrollX, y - box.top + scrollY, &trailing, &inside, &hm);
    size_t i = hm.textPosition + (trailing ? hm.length : 0);
    return std::min(i, text.size());
}

static bool IsWordChar(wchar_t c) { return iswalnum(c) || c == L'_' || c > 0x7F; }

size_t TextEdit::wordLeft(size_t i) const {
    while (i > 0 && !IsWordChar(text[i - 1])) --i;
    while (i > 0 && IsWordChar(text[i - 1])) --i;
    return i;
}
size_t TextEdit::wordRight(size_t i) const {
    while (i < text.size() && !IsWordChar(text[i])) ++i;
    while (i < text.size() && IsWordChar(text[i])) ++i;
    return i;
}
size_t TextEdit::lineStart(size_t i) const {
    while (i > 0 && text[i - 1] != L'\n') --i;
    return i;
}
size_t TextEdit::lineEnd(size_t i) const {
    while (i < text.size() && text[i] != L'\n') ++i;
    return i;
}

void TextEdit::mouseDown(float x, float y, bool shift, int clicks) {
    focus = true;
    blinkAt = NowSeconds();
    size_t i = hit(x, y);
    if (clicks == 2) { anchor = wordLeft(std::min(i + 1, text.size())); caret = wordRight(i); if (anchor > i) anchor = i; return; }
    if (clicks >= 3) { anchor = lineStart(i); caret = lineEnd(i); return; }
    caret = i;
    if (!shift) anchor = i;
    dragging = true;
}

void TextEdit::mouseMove(float x, float y) {
    if (!dragging) return;
    caret = hit(x, y);
    ensureVisible();
}

void TextEdit::wheel(float delta) {
    if (!multiline || !lay) return;
    DWRITE_TEXT_METRICS m{};
    lay->GetMetrics(&m);
    scrollY = std::clamp(scrollY - delta * 0.6f, 0.0f, std::max(0.0f, m.height - (box.bottom - box.top)));
}

void TextEdit::pushUndo(bool typing) {
    double now = NowSeconds();
    if (typing && now - lastTyping < 1.0 && !undo.empty()) { lastTyping = now; return; }
    lastTyping = typing ? now : 0;
    undo.push_back({text, caret});
    if (undo.size() > 200) undo.erase(undo.begin());
    redo.clear();
}

void TextEdit::erase(size_t a, size_t b) {
    if (b <= a) return;
    text.erase(a, b - a);
    caret = anchor = a;
    changed = true;
}

void TextEdit::insert(const std::wstring& s0) {
    std::wstring s;
    for (wchar_t c : s0) {
        if (c == L'\r') continue;
        if (!multiline && (c == L'\n' || c == L'\t')) { s += L' '; continue; }
        s += c;
    }
    if (hasSel()) erase(selA(), selB());
    text.insert(caret, s);
    caret += s.size();
    anchor = caret;
    changed = true;
    blinkAt = NowSeconds();
    lay.Reset();
    layout(layFmt ? layFmt : EditFont(14, multiline), layW > 0 ? layW : box.right - box.left);
    ensureVisible();
}

bool TextEdit::chr(wchar_t c) {
    if (!focus || c < 32 || c == 127) return false;
    pushUndo(true);
    insert(std::wstring(1, c));
    return true;
}

bool TextEdit::key(UINT vk) {
    if (!focus) return false;
    bool ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0;
    blinkAt = NowSeconds();
    auto move = [&](size_t to) {
        caret = std::min(to, text.size());
        if (!shift) anchor = caret;
        ensureVisible();
    };
    switch (vk) {
    case VK_LEFT:
        if (hasSel() && !shift) { move(selA()); anchor = caret; return true; }
        move(ctrl ? wordLeft(caret) : caret > 0 ? caret - 1 : 0);
        return true;
    case VK_RIGHT:
        if (hasSel() && !shift) { move(selB()); anchor = caret; return true; }
        move(ctrl ? wordRight(caret) : caret + 1);
        return true;
    case VK_UP:
    case VK_DOWN: {
        if (!multiline || !lay) return false;
        float hgt = 0;
        D2D1_POINT_2F p = caretPoint(&hgt);
        float ny = vk == VK_UP ? p.y - hgt * 0.5f : p.y + hgt * 1.5f;
        if (ny < 0) { move(0); return true; }
        BOOL tr = FALSE, in = FALSE;
        DWRITE_HIT_TEST_METRICS hm{};
        lay->HitTestPoint(p.x, ny, &tr, &in, &hm);
        DWRITE_TEXT_METRICS m{};
        lay->GetMetrics(&m);
        if (ny > m.height) { move(text.size()); return true; }
        move(hm.textPosition + (tr ? hm.length : 0));
        return true;
    }
    case VK_HOME: move(ctrl ? 0 : lineStart(caret)); return true;
    case VK_END: move(ctrl ? text.size() : lineEnd(caret)); return true;
    case VK_BACK:
        if (hasSel()) { pushUndo(false); erase(selA(), selB()); }
        else if (caret > 0) { pushUndo(true); size_t a = ctrl ? wordLeft(caret) : caret - 1; if (a < caret && caret >= 2 && IS_LOW_SURROGATE(text[caret - 1]) && !ctrl) a = caret - 2; erase(a, caret); }
        lay.Reset();
        ensureVisible();
        return true;
    case VK_DELETE:
        if (hasSel()) { pushUndo(false); erase(selA(), selB()); }
        else if (caret < text.size()) { pushUndo(true); size_t b = ctrl ? wordRight(caret) : caret + 1; if (!ctrl && IS_HIGH_SURROGATE(text[caret]) && b < text.size()) ++b; erase(caret, b); }
        lay.Reset();
        return true;
    case VK_RETURN:
        if (!multiline) return false;
        pushUndo(false);
        insert(L"\n");
        return true;
    case VK_TAB:
        if (!multiline || ctrl) return false;
        pushUndo(false);
        insert(L"\t");
        return true;
    default: break;
    }
    if (!ctrl) return false;
    switch (vk) {
    case 'A': anchor = 0; caret = text.size(); return true;
    case 'C': if (hasSel() && !password) CopyToClipboard(selected()); return true;
    case 'X':
        if (hasSel() && !password) { CopyToClipboard(selected()); pushUndo(false); erase(selA(), selB()); lay.Reset(); }
        return true;
    case 'V':
        if (OpenClipboard(nullptr)) {
            std::wstring s;
            if (HANDLE hd = GetClipboardData(CF_UNICODETEXT))
                if (auto* p = (const wchar_t*)GlobalLock(hd)) { s = p; GlobalUnlock(hd); }
            CloseClipboard();
            if (!s.empty()) { pushUndo(false); insert(s); }
        }
        return true;
    case 'Z':
        if (shift) { if (!redo.empty()) { undo.push_back({text, caret}); text = redo.back().text; caret = anchor = std::min(redo.back().caret, text.size()); redo.pop_back(); changed = true; lay.Reset(); } }
        else if (!undo.empty()) { redo.push_back({text, caret}); text = undo.back().text; caret = anchor = std::min(undo.back().caret, text.size()); undo.pop_back(); changed = true; lay.Reset(); }
        lastTyping = 0;
        return true;
    case 'Y':
        if (!redo.empty()) { undo.push_back({text, caret}); text = redo.back().text; caret = anchor = std::min(redo.back().caret, text.size()); redo.pop_back(); changed = true; lay.Reset(); }
        return true;
    default: return false;
    }
}

} // namespace q
