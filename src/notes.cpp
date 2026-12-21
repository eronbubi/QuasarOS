// QuasarOS - Notes: folders, notes with a title line and checklists, search, pinning, recently
// deleted. Stored in notes.txt in the data folder (one record per line, see qapps.h store).
#include "appwin.h"
#include "qapps.h"
#include "shell.h"
#include "notes.h"
#include "textfield.h"
#include <sstream>

namespace q::notes {

static const wchar_t kOpen = L'\u25CB';     // ○ open checklist item
static const wchar_t kDone = L'\u25CF';     // ● done checklist item (drawn as a check)

struct Folder { std::wstring id, name; double modified = 0, deleted = 0; };
struct Note {
    std::wstring id, folder, text;
    double created = 0, modified = 0, deleted = 0;
    bool pinned = false;
};

static std::vector<Folder> g_folders;
static std::vector<Note> g_notes;
static bool g_loaded = false;

static std::wstring FilePath() { return store::Path(L"notes.txt"); }

static void Load() {
    if (g_loaded) return;
    g_loaded = true;
    g_folders.clear();
    g_notes.clear();
    for (auto& line : store::ReadLines(FilePath())) {
        auto f = store::Split(line);
        if (f.size() >= 5 && f[0] == L"F") {
            Folder d;
            d.id = f[1]; d.name = store::Unesc(f[2]); d.modified = _wtof(f[3].c_str()); d.deleted = _wtof(f[4].c_str());
            g_folders.push_back(d);
        } else if (f.size() >= 8 && f[0] == L"N") {
            Note n;
            n.id = f[1]; n.folder = f[2]; n.pinned = f[3] == L"1";
            n.created = _wtof(f[4].c_str()); n.modified = _wtof(f[5].c_str()); n.deleted = _wtof(f[6].c_str());
            n.text = store::Unesc(f[7]);
            g_notes.push_back(n);
        }
    }
    bool hasDefault = false;
    for (auto& d : g_folders) hasDefault |= d.id == L"default";
    if (!hasDefault) g_folders.insert(g_folders.begin(), Folder{L"default", T(L"Notizen", L"Notes"), 0, 0});
    // deleted notes are kept 30 days
    double now = store::Now();
    g_notes.erase(std::remove_if(g_notes.begin(), g_notes.end(), [&](const Note& n) { return n.deleted > 0 && now - n.deleted > 30 * 86400.0 && n.text.empty(); }), g_notes.end());
}

static void Save() {
    std::vector<std::wstring> lines;
    wchar_t buf[64];
    for (auto& d : g_folders) {
        swprintf_s(buf, L"%.0f\t%.0f", d.modified, d.deleted);
        lines.push_back(L"F\t" + d.id + L"\t" + store::Esc(d.name) + L"\t" + buf);
    }
    for (auto& n : g_notes) {
        swprintf_s(buf, L"%.0f\t%.0f\t%.0f", n.created, n.modified, n.deleted);
        lines.push_back(L"N\t" + n.id + L"\t" + n.folder + L"\t" + (n.pinned ? L"1" : L"0") + L"\t" + buf + L"\t" + store::Esc(n.text));
    }
    store::WriteLines(FilePath(), lines);
    store::Touched(L"notes");
}

static std::wstring StripBox(std::wstring s) {
    while (!s.empty() && (s[0] == kOpen || s[0] == kDone || s[0] == L' ' || s[0] == L'\t')) s.erase(0, 1);
    return s;
}

std::wstring TitleOf(const std::wstring& text) {
    std::wistringstream ss(text);
    std::wstring line;
    while (std::getline(ss, line)) {
        line = StripBox(line);
        if (!line.empty()) return line.size() > 80 ? line.substr(0, 80) : line;
    }
    return T(L"Neue Notiz", L"New Note");
}

static std::wstring PreviewOf(const std::wstring& text) {
    std::wistringstream ss(text);
    std::wstring line, out;
    bool first = true;
    while (std::getline(ss, line)) {
        line = StripBox(line);
        if (line.empty()) continue;
        if (first) { first = false; continue; }
        if (!out.empty()) out += L" ";
        out += line;
        if (out.size() > 120) break;
    }
    return out.empty() ? T(L"Kein weiterer Text", L"No additional text") : out;
}

static Note* FindNote(const std::wstring& id) {
    for (auto& n : g_notes) if (n.id == id) return &n;
    return nullptr;
}

// ---- public helpers (Spotlight, widgets, sync) ----
std::vector<Hit> Search(const std::wstring& query, int max) {
    Load();
    std::vector<Hit> out;
    std::wstring q = ToLower(query);
    if (q.empty()) return out;
    std::vector<const Note*> sorted;
    for (auto& n : g_notes) if (!n.deleted) sorted.push_back(&n);
    std::sort(sorted.begin(), sorted.end(), [](const Note* a, const Note* b) { return a->modified > b->modified; });
    for (auto* n : sorted) {
        std::wstring lt = ToLower(n->text);
        size_t p = lt.find(q);
        if (p == std::wstring::npos) continue;
        Hit h;
        h.id = n->id;
        h.title = TitleOf(n->text);
        size_t a = p > 30 ? p - 30 : 0;
        h.snippet = n->text.substr(a, 90);
        for (auto& c : h.snippet) if (c == L'\n' || c == L'\t') c = L' ';
        if (a > 0) h.snippet = L"\u2026" + h.snippet;
        h.modified = n->modified;
        out.push_back(h);
        if ((int)out.size() >= max) break;
    }
    return out;
}

std::vector<Hit> Recent(int max) {
    Load();
    std::vector<const Note*> sorted;
    for (auto& n : g_notes) if (!n.deleted) sorted.push_back(&n);
    std::sort(sorted.begin(), sorted.end(), [](const Note* a, const Note* b) {
        if (a->pinned != b->pinned) return a->pinned;
        return a->modified > b->modified;
    });
    std::vector<Hit> out;
    for (auto* n : sorted) {
        Hit h{n->id, TitleOf(n->text), PreviewOf(n->text), n->modified};
        out.push_back(h);
        if ((int)out.size() >= max) break;
    }
    return out;
}

static void AppReloaded();
// The account sync wrote notes.txt: read it again; an open note follows unless it has unsaved typing.
void Reload() { g_loaded = false; Load(); AppReloaded(); }

// ---- the window ----

class NotesApp : public AppWindow {
public:
    std::wstring folderSel = L"*all";
    std::wstring noteSel;
    TextEdit editor, search, folderName;
    std::wstring loadedText;          // what the editor showed before the user typed (sync: is there unsaved typing?)
    bool namingFolder = false;
    std::wstring renameId;
    float listScroll = 0;
    double dirtyAt = 0;
    std::vector<std::wstring> shown;        // note ids in the list, in order
    struct RowHit { D2D1_RECT_F r; std::wstring id; };
    std::vector<RowHit> rowHits, folderHits;
    D2D1_RECT_F newBtn{}, checkBtn{}, delBtn{}, searchBox{}, newFolderBtn{}, folderNameBox{};

    NotesApp() {
        key = L"quasaros.notes";
        contentW = 920; contentH = 600; sidebarW = 196;
        editor.multiline = true;
        editor.styler = [](IDWriteTextLayout* l, const std::wstring& s) {
            size_t first = 0;
            while (first < s.size() && (s[first] == L'\n')) ++first;
            size_t end = s.find(L'\n', first);
            if (end == std::wstring::npos) end = s.size();
            if (end > first) {
                DWRITE_TEXT_RANGE r{(UINT32)first, (UINT32)(end - first)};
                l->SetFontSize(S(22), r);
                l->SetFontWeight(DWRITE_FONT_WEIGHT_BOLD, r);
            }
            for (size_t i = 0; i < s.size(); ++i)
                if ((s[i] == kOpen || s[i] == kDone) && (i == 0 || s[i - 1] == L'\n')) {
                    DWRITE_TEXT_RANGE r{(UINT32)i, (UINT32)std::min<size_t>(2, s.size() - i)};
                    l->SetFontSize(S(19), r);
                }
        };
        search.multiline = false;
        folderName.multiline = false;
    }

    std::wstring windowTitle() const override { return T(L"Notizen", L"Notes"); }

    float listW() const { return S(272); }
    D2D1_RECT_F listRect() const { auto b = body(); return D2D1::RectF(b.left, b.top, b.left + listW(), b.bottom); }
    D2D1_RECT_F editRect() const { auto b = body(); return D2D1::RectF(b.left + listW() + 1, b.top, b.right, b.bottom); }

    std::wstring folderTitle() const {
        if (folderSel == L"*all") return T(L"Alle Notizen", L"All Notes");
        if (folderSel == L"*trash") return T(L"Zuletzt gelöscht", L"Recently Deleted");
        for (auto& f : g_folders) if (f.id == folderSel) return f.name;
        return T(L"Notizen", L"Notes");
    }

    void collect() {
        shown.clear();
        std::wstring q = ToLower(search.text);
        std::vector<const Note*> v;
        for (auto& n : g_notes) {
            bool inTrash = n.deleted > 0;
            if (folderSel == L"*trash") { if (!inTrash) continue; }
            else {
                if (inTrash) continue;
                if (folderSel != L"*all" && n.folder != folderSel) continue;
            }
            if (!q.empty() && ToLower(n.text).find(q) == std::wstring::npos) continue;
            v.push_back(&n);
        }
        std::sort(v.begin(), v.end(), [](const Note* a, const Note* b) {
            if (a->pinned != b->pinned) return a->pinned;
            return a->modified > b->modified;
        });
        for (auto* n : v) shown.push_back(n->id);
    }

    void commitEditor() {
        Note* n = FindNote(noteSel);
        if (!n) return;
        // only what the user typed is saved: after a sync the note may be newer than the editor
        if (editor.text != loadedText && n->text != editor.text) {
            n->text = editor.text;
            n->modified = store::Now();
            Save();
        }
        loadedText = editor.text;
        dirtyAt = 0;
    }

    // After notes.txt came from the account: the list follows, and so does the open note unless
    // the user is typing in it (then their text wins when it is saved).
    void reloaded() {
        collect();
        Note* n = FindNote(noteSel);
        if (!n) {
            noteSel.clear();
            editor.set(L"");
            loadedText.clear();
            focus(nullptr);
        } else if (editor.text == loadedText && dirtyAt == 0 && n->text != editor.text) {
            size_t c = editor.caret;
            editor.set(n->text);
            editor.caret = editor.anchor = std::min(c, editor.text.size());
            loadedText = editor.text;
        }
        invalidate();
    }

    void select(const std::wstring& id) {
        commitEditor();
        // an empty note that is left goes away
        if (Note* old = FindNote(noteSel)) {
            if (old->id != id && StripBox(old->text).find_first_not_of(L" \n\t") == std::wstring::npos && !old->deleted) {
                std::wstring gone = old->id;
                g_notes.erase(std::remove_if(g_notes.begin(), g_notes.end(), [&](const Note& x) { return x.id == gone; }), g_notes.end());
                Save();
                shown.erase(std::remove(shown.begin(), shown.end(), gone), shown.end());
            }
        }
        noteSel = id;
        Note* n = FindNote(id);
        editor.set(n ? n->text : L"");
        loadedText = editor.text;
        editor.caret = editor.anchor = editor.text.size();
        if (n && !n->deleted) focus(&editor); else focus(nullptr);
        invalidate();
    }

    void newNote() {
        commitEditor();
        if (folderSel == L"*trash") folderSel = L"*all";
        Note n;
        n.id = store::NewId();
        n.folder = (folderSel == L"*all") ? L"default" : folderSel;
        n.created = n.modified = store::Now();
        g_notes.push_back(n);
        search.text.clear();
        collect();
        noteSel.clear();
        select(n.id);
    }

    void deleteNote(const std::wstring& id) {
        Note* n = FindNote(id);
        if (!n) return;
        if (id == noteSel) commitEditor();
        if (n->deleted) {
            // from Recently Deleted: gone for good (a tombstone stays for the sync)
            n->text.clear();
            n->modified = store::Now();
        } else {
            n->deleted = store::Now();
            n->modified = n->deleted;
        }
        Save();
        collect();
        if (id == noteSel) {
            noteSel.clear();
            select(shown.empty() ? L"" : shown.front());
        }
    }

    void toggleChecklistLine() {
        if (!FindNote(noteSel)) return;
        focus(&editor);
        size_t ls = editor.caret;
        while (ls > 0 && editor.text[ls - 1] != L'\n') --ls;
        if (ls < editor.text.size() && (editor.text[ls] == kOpen || editor.text[ls] == kDone)) {
            size_t n = (ls + 1 < editor.text.size() && editor.text[ls + 1] == L' ') ? 2 : 1;
            editor.text.erase(ls, n);
            editor.caret = editor.caret >= ls + n ? editor.caret - n : ls;
        } else {
            editor.text.insert(ls, std::wstring(1, kOpen) + L" ");
            editor.caret += 2;
        }
        editor.anchor = editor.caret;
        editor.changed = true;
    }

    void opened() override {
        Load();
        collect();
        if (noteSel.empty() || !FindNote(noteSel)) select(shown.empty() ? L"" : shown.front());
    }
    void closed() override { commitEditor(); select(L""); }
    void tick() override {
        if (editor.changed) { editor.changed = false; dirtyAt = NowSeconds(); }
        if (dirtyAt > 0 && NowSeconds() - dirtyAt > 0.8) { commitEditor(); collect(); invalidate(); }
    }

    bool toolbarControl(float px, float py) const override {
        return PtIn(newBtn, px, py) || PtIn(checkBtn, px, py) || PtIn(delBtn, px, py) || PtIn(searchBox, px, py);
    }

    // ---- drawing ----
    void drawSidebar(ID2D1DeviceContext* dc, const D2D1_RECT_F& r) override {
        AppPal p = Pal();
        folderHits.clear();
        float y = r.top + S(4);
        auto row = [&](const std::wstring& id, const std::wstring& name, int count, bool trash) {
            D2D1_RECT_F rr = D2D1::RectF(r.left + S(10), y, r.right - S(10), y + S(30));
            bool sel = folderSel == id;
            if (sel) dc->FillRoundedRectangle(D2D1::RoundedRect(rr, S(7), S(7)), Brush(dc, g.dark ? Rgba(1, 1, 1, 0.12f) : Rgba(0, 0, 0, 0.08f)));
            else if (hot(rr)) dc->FillRoundedRectangle(D2D1::RoundedRect(rr, S(7), S(7)), Brush(dc, p.hover));
            // folder glyph
            float gx = rr.left + S(12), gy = (rr.top + rr.bottom) / 2;
            D2D1_COLOR_F gc = trash ? p.sub : Hex(0xE5A50A);
            if (trash) {
                dc->DrawRectangle(D2D1::RectF(gx - S(4.5f), gy - S(3.5f), gx + S(4.5f), gy + S(6)), Brush(dc, gc), S(1.3f));
                dc->DrawLine(D2D1::Point2F(gx - S(6.5f), gy - S(4.5f)), D2D1::Point2F(gx + S(6.5f), gy - S(4.5f)), Brush(dc, gc), S(1.3f));
            } else {
                dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(gx - S(7), gy - S(4.5f), gx + S(7), gy + S(5.5f)), S(1.5f), S(1.5f)), Brush(dc, gc), S(1.3f));
                dc->DrawLine(D2D1::Point2F(gx - S(7), gy - S(2)), D2D1::Point2F(gx + S(7), gy - S(2)), Brush(dc, gc), S(1.1f));
            }
            if (!renameId.empty() && renameId == id) {
                folderNameBox = D2D1::RectF(rr.left + S(26), rr.top + S(3), rr.right - S(4), rr.bottom - S(3));
                DrawField(dc, folderNameBox, folderName, L"", 12.5f);
            } else {
                DrawText(dc, name, Font(S(13)), D2D1::RectF(rr.left + S(28), rr.top, rr.right - S(30), rr.bottom), p.text, true);
                DrawTextRight(dc, std::to_wstring(count), Font(S(12)), D2D1::RectF(rr.right - S(40), rr.top, rr.right - S(10), rr.bottom), p.sub, true);
            }
            folderHits.push_back({rr, id});
            y += S(32);
        };
        int all = 0, trash = 0;
        std::map<std::wstring, int> per;
        for (auto& n : g_notes) {
            if (n.deleted) { if (!n.text.empty()) ++trash; continue; }
            ++all;
            per[n.folder]++;
        }
        DrawText(dc, L"QuasarOS", Font(S(11), Weight::Semibold), D2D1::RectF(r.left + S(20), y, r.right, y + S(20)), p.sub, true);
        y += S(22);
        row(L"*all", T(L"Alle Notizen", L"All Notes"), all, false);
        for (auto& f : g_folders) if (!f.deleted) row(f.id, f.name, per[f.id], false);
        if (namingFolder) {
            folderNameBox = D2D1::RectF(r.left + S(36), y + S(3), r.right - S(14), y + S(27));
            DrawField(dc, folderNameBox, folderName, T(L"Name des Ordners", L"Folder name"), 12.5f);
            y += S(32);
        }
        if (trash) row(L"*trash", T(L"Zuletzt gelöscht", L"Recently Deleted"), trash, true);
        newFolderBtn = D2D1::RectF(r.left + S(10), r.bottom - S(40), r.right - S(10), r.bottom - S(10));
        if (hot(newFolderBtn)) dc->FillRoundedRectangle(D2D1::RoundedRect(newFolderBtn, S(7), S(7)), Brush(dc, p.hover));
        DrawPlusGlyph(dc, D2D1::Point2F(newFolderBtn.left + S(14), (newFolderBtn.top + newFolderBtn.bottom) / 2), S(5), p.sub, S(1.5f));
        DrawText(dc, T(L"Neuer Ordner", L"New Folder"), Font(S(13)), D2D1::RectF(newFolderBtn.left + S(28), newFolderBtn.top, newFolderBtn.right, newFolderBtn.bottom), p.sub, true);
    }

    void drawToolbar(ID2D1DeviceContext* dc, const D2D1_RECT_F& r) override {
        AppPal p = Pal();
        float lx = r.left + S(18);
        DrawText(dc, folderTitle(), Font(S(14), Weight::Bold), D2D1::RectF(lx, r.top + S(8), lx + listW() - S(30), r.top + S(27)), p.text, true);
        int n = (int)shown.size();
        DrawText(dc, std::to_wstring(n) + (n == 1 ? T(L" Notiz", L" note") : T(L" Notizen", L" notes")), Font(S(11)),
                 D2D1::RectF(lx, r.top + S(27), lx + listW() - S(30), r.top + S(44)), p.sub, true);
        float cy = (r.top + r.bottom) / 2;
        searchBox = D2D1::RectF(r.right - S(14) - S(190), cy - S(14), r.right - S(14), cy + S(14));
        DrawSearchField(dc, searchBox, search, T(L"Suchen", L"Search"));
        float bx = r.left + listW() + S(14);
        auto button = [&](D2D1_RECT_F& br, int kind) {
            br = D2D1::RectF(bx, cy - S(14), bx + S(34), cy + S(14));
            bx += S(40);
            if (hot(br)) dc->FillRoundedRectangle(D2D1::RoundedRect(br, S(6), S(6)), Brush(dc, p.hover));
            float cx = (br.left + br.right) / 2;
            D2D1_COLOR_F c = p.sub;
            if (kind == 0) {   // compose
                dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - S(7), cy - S(6), cx + S(6), cy + S(7)), S(2), S(2)), Brush(dc, c), S(1.4f));
                dc->DrawLine(D2D1::Point2F(cx - S(1), cy + S(1)), D2D1::Point2F(cx + S(8), cy - S(8)), Brush(dc, c), S(1.6f));
            } else if (kind == 1) {   // checklist
                for (int i = 0; i < 2; ++i) {
                    float yy = cy - S(4) + i * S(8);
                    dc->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx - S(5), yy), S(2.6f), S(2.6f)), Brush(dc, c), S(1.3f));
                    dc->DrawLine(D2D1::Point2F(cx - S(0.5f), yy), D2D1::Point2F(cx + S(8), yy), Brush(dc, c), S(1.4f));
                }
            } else {   // trash
                dc->DrawRectangle(D2D1::RectF(cx - S(5), cy - S(4), cx + S(5), cy + S(7)), Brush(dc, c), S(1.4f));
                dc->DrawLine(D2D1::Point2F(cx - S(7), cy - S(5.5f)), D2D1::Point2F(cx + S(7), cy - S(5.5f)), Brush(dc, c), S(1.4f));
                dc->DrawLine(D2D1::Point2F(cx - S(2), cy - S(8)), D2D1::Point2F(cx + S(2), cy - S(8)), Brush(dc, c), S(1.4f));
            }
        };
        button(newBtn, 0);
        button(checkBtn, 1);
        button(delBtn, 2);
    }

    void drawBody(ID2D1DeviceContext* dc, const D2D1_RECT_F& b) override {
        AppPal p = Pal();
        D2D1_RECT_F lr = listRect();
        dc->DrawLine(D2D1::Point2F(lr.right + 0.5f, lr.top), D2D1::Point2F(lr.right + 0.5f, lr.bottom), Brush(dc, p.sep), 1.0f);
        // list
        rowHits.clear();
        dc->PushAxisAlignedClip(lr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        float y = lr.top + S(8) - listScroll;
        bool pinnedHeader = false, restHeader = false;
        for (auto& id : shown) {
            Note* n = FindNote(id);
            if (!n) continue;
            if (n->pinned && !pinnedHeader && folderSel != L"*trash") {
                pinnedHeader = true;
                DrawText(dc, T(L"Angeheftet", L"Pinned"), Font(S(11), Weight::Semibold), D2D1::RectF(lr.left + S(20), y, lr.right, y + S(20)), p.sub, true);
                y += S(22);
            } else if (!n->pinned && pinnedHeader && !restHeader) {
                restHeader = true;
                DrawText(dc, T(L"Notizen", L"Notes"), Font(S(11), Weight::Semibold), D2D1::RectF(lr.left + S(20), y + S(6), lr.right, y + S(26)), p.sub, true);
                y += S(28);
            }
            D2D1_RECT_F rr = D2D1::RectF(lr.left + S(8), y, lr.right - S(8), y + S(62));
            bool sel = id == noteSel;
            if (sel) dc->FillRoundedRectangle(D2D1::RoundedRect(rr, S(8), S(8)), Brush(dc, focused == &editor ? Hex(0xFFD60A, 0.85f) : p.sel));
            else if (hot(rr)) dc->FillRoundedRectangle(D2D1::RoundedRect(rr, S(8), S(8)), Brush(dc, p.hover));
            std::wstring title = TitleOf(id == noteSel ? editor.text : n->text);
            D2D1_COLOR_F tc = (sel && focused == &editor) ? Hex(0x1D1D1F) : p.text;
            DrawText(dc, title, Font(S(13.5f), Weight::Bold), D2D1::RectF(rr.left + S(12), rr.top + S(9), rr.right - S(12), rr.top + S(28)), tc, true);
            std::wstring date = store::ShortDate(n->deleted ? n->deleted : n->modified);
            auto* df = Font(S(12));
            float dw = MeasureText(date, df).width;
            DrawText(dc, date, df, D2D1::RectF(rr.left + S(12), rr.top + S(32), rr.left + S(12) + dw + 2, rr.top + S(50)), tc, true);
            D2D1_COLOR_F pc = p.sub;
            if (sel && focused == &editor) pc = Rgba(0, 0, 0, 0.55f);
            DrawText(dc, PreviewOf(id == noteSel ? editor.text : n->text), df, D2D1::RectF(rr.left + S(18) + dw, rr.top + S(32), rr.right - S(12), rr.top + S(50)), pc, true);
            rowHits.push_back({rr, id});
            y += S(64);
        }
        if (shown.empty()) {
            DrawText(dc, search.text.empty() ? T(L"Keine Notizen", L"No Notes") : T(L"Keine Treffer", L"No Results"), Font(S(13), Weight::Regular, true),
                     D2D1::RectF(lr.left, lr.top + S(40), lr.right, lr.top + S(80)), p.sub);
        }
        float total = y + listScroll - lr.top;
        listScroll = std::clamp(listScroll, 0.0f, std::max(0.0f, total - (lr.bottom - lr.top)));
        dc->PopAxisAlignedClip();
        // editor
        D2D1_RECT_F er = editRect();
        Note* n = FindNote(noteSel);
        if (!n) {
            DrawText(dc, T(L"Keine Notiz ausgewählt", L"No note selected"), Font(S(14), Weight::Regular, true), er, p.faint);
            return;
        }
        DrawText(dc, store::LongDate(n->modified, true), Font(S(11.5f), Weight::Regular, true), D2D1::RectF(er.left, er.top + S(12), er.right, er.top + S(30)), p.sub);
        D2D1_RECT_F tr = D2D1::RectF(er.left + S(34), er.top + S(42), er.right - S(34), er.bottom - S(14));
        editor.draw(dc, tr, EditFont(S(14), true), p.text, n->deleted ? L"" : T(L"Neue Notiz", L"New Note"), p.faint);
        drawChecks(dc);
        if (n->deleted) {
            D2D1_RECT_F bar = D2D1::RectF(er.left + S(20), er.bottom - S(52), er.right - S(20), er.bottom - S(16));
            dc->FillRoundedRectangle(D2D1::RoundedRect(bar, S(9), S(9)), Brush(dc, p.card));
            DrawText(dc, T(L"Gelöschte Notizen werden nach 30 Tagen entfernt.", L"Deleted notes are removed after 30 days."), Font(S(12)),
                     D2D1::RectF(bar.left + S(14), bar.top, bar.right - S(140), bar.bottom), p.sub, true);
            restoreBtn = D2D1::RectF(bar.right - S(128), bar.top + S(6), bar.right - S(8), bar.bottom - S(6));
            DrawPushButton(dc, restoreBtn, T(L"Wiederherstellen", L"Recover"), true, hot(restoreBtn));
        }
    }
    D2D1_RECT_F restoreBtn{};

    // checklist boxes: the ○/● characters are covered by drawn circles
    void drawChecks(ID2D1DeviceContext* dc) {
        AppPal p = Pal();
        auto& s = editor.text;
        for (size_t i = 0; i < s.size(); ++i) {
            if (!((s[i] == kOpen || s[i] == kDone) && (i == 0 || s[i - 1] == L'\n'))) continue;
            D2D1_RECT_F cr{};
            if (!charRect(i, cr)) continue;
            float rad = S(8.5f);
            D2D1_POINT_2F c = D2D1::Point2F((cr.left + cr.right) / 2, (cr.top + cr.bottom) / 2);
            if (c.y < editor.box.top - rad || c.y > editor.box.bottom + rad) continue;
            dc->FillRectangle(D2D1::RectF(cr.left - S(1), cr.top, cr.right + S(1), cr.bottom), Brush(dc, p.bg));
            DrawCheck(dc, c, rad, s[i] == kDone, Hex(0xFFB800));
        }
    }

    bool charRect(size_t i, D2D1_RECT_F& out) {
        IDWriteTextLayout* l = nullptr;
        // the editor keeps its layout; ask it for the position through a hit test of the character
        (void)l;
        DWRITE_HIT_TEST_METRICS hm{};
        float px = 0, py = 0;
        ComPtr<IDWriteTextLayout> lay;
        if (!layoutFor(lay)) return false;
        if (FAILED(lay->HitTestTextPosition((UINT32)i, FALSE, &px, &py, &hm))) return false;
        out = D2D1::RectF(editor.box.left - editor.scrollX + hm.left, editor.box.top - editor.scrollY + hm.top,
                          editor.box.left - editor.scrollX + hm.left + hm.width, editor.box.top - editor.scrollY + hm.top + hm.height);
        return true;
    }
    bool layoutFor(ComPtr<IDWriteTextLayout>& lay) {
        float w = editor.box.right - editor.box.left;
        if (w <= 0) return false;
        if (FAILED(gfx.dw->CreateTextLayout(editor.text.c_str(), (UINT32)editor.text.size(), EditFont(S(14), true), w, 100000.0f, &lay))) return false;
        editor.styler(lay.Get(), editor.text);
        return true;
    }

    // ---- input ----
    void down(float px, float py, int button) override {
        if (PtIn(searchBox, px, py)) { focus(&search); return; }
        if (PtIn(newBtn, px, py)) { newNote(); return; }
        if (PtIn(checkBtn, px, py)) { toggleChecklistLine(); return; }
        if (PtIn(delBtn, px, py)) { if (!noteSel.empty()) deleteNote(noteSel); return; }
        if (namingFolder && PtIn(folderNameBox, px, py)) { focus(&folderName); return; }
        if (!renameId.empty() && PtIn(folderNameBox, px, py)) { focus(&folderName); return; }
        if (namingFolder || !renameId.empty()) finishFolderName(true);
        if (PtIn(newFolderBtn, px, py)) {
            namingFolder = true;
            folderName.set(L"");
            focus(&folderName);
            return;
        }
        for (auto& f : folderHits)
            if (PtIn(f.r, px, py)) {
                if (button == 1 && f.id[0] != L'*' && f.id != L"default") { folderMenu(f.id, px, py); return; }
                commitEditor();
                folderSel = f.id;
                search.text.clear();
                listScroll = 0;
                collect();
                noteSel.clear();
                select(shown.empty() ? L"" : shown.front());
                if (focused == &editor && folderSel != L"*trash") focus(nullptr);
                return;
            }
        for (auto& r : rowHits)
            if (PtIn(r.r, px, py)) {
                if (r.id != noteSel) select(r.id);
                if (button == 1) noteMenu(r.id, px, py);
                else if (focused != &editor) focus(nullptr);
                return;
            }
        if (PtIn(restoreBtn, px, py)) {
            if (Note* n = FindNote(noteSel)) {
                n->deleted = 0;
                n->modified = store::Now();
                bool folderOk = false;
                for (auto& f : g_folders) folderOk |= f.id == n->folder && !f.deleted;
                if (!folderOk) n->folder = L"default";
                Save();
                folderSel = n->folder;
                collect();
                select(n->id);
            }
            restoreBtn = {};
            return;
        }
        Note* n = FindNote(noteSel);
        if (n && !n->deleted && PtIn(editRect(), px, py)) {
            // a click on a checklist circle ticks it
            if (PtIn(editor.box, px, py)) {
                auto& s = editor.text;
                for (size_t i = 0; i < s.size(); ++i) {
                    if (!((s[i] == kOpen || s[i] == kDone) && (i == 0 || s[i - 1] == L'\n'))) continue;
                    D2D1_RECT_F cr{};
                    if (charRect(i, cr) && PtIn(D2D1::RectF(cr.left - S(4), cr.top, cr.right + S(4), cr.bottom), px, py)) {
                        s[i] = s[i] == kOpen ? kDone : kOpen;
                        editor.changed = true;
                        editor.set(s);
                        editor.caret = editor.anchor = std::min(i + 2, s.size());
                        focus(&editor);
                        return;
                    }
                }
            }
            focus(&editor);
            if (!PtIn(editor.box, px, py)) { editor.caret = editor.anchor = editor.text.size(); }
            return;
        }
        if (focused == &search && !PtIn(searchBox, px, py)) focus(nullptr);
    }

    void finishFolderName(bool keep) {
        std::wstring name = folderName.text;
        while (!name.empty() && name.back() == L' ') name.pop_back();
        if (keep && !name.empty()) {
            if (namingFolder) {
                Folder f{store::NewId(), name, store::Now(), 0};
                g_folders.push_back(f);
                folderSel = f.id;
            } else {
                for (auto& f : g_folders) if (f.id == renameId) { f.name = name; f.modified = store::Now(); }
            }
            Save();
            collect();
        }
        namingFolder = false;
        renameId.clear();
        if (focused == &folderName) focus(nullptr);
    }

    void folderMenu(const std::wstring& id, float px, float py) {
        std::vector<MenuItem> m;
        MenuItem ren; ren.text = T(L"Umbenennen", L"Rename");
        ren.action = [this, id] {
            renameId = id;
            for (auto& f : g_folders) if (f.id == id) folderName.set(f.name);
            focus(&folderName);
            folderName.anchor = 0;
            invalidate();
        };
        m.push_back(ren);
        MenuItem del; del.text = T(L"Ordner löschen", L"Delete Folder");
        del.action = [this, id] {
            double now = store::Now();
            for (auto& n : g_notes) if (n.folder == id && !n.deleted) { n.deleted = now; n.modified = now; }
            for (auto& f : g_folders) if (f.id == id) { f.deleted = now; f.modified = now; }
            if (folderSel == id) folderSel = L"*all";
            Save();
            collect();
            noteSel.clear();
            select(shown.empty() ? L"" : shown.front());
        };
        m.push_back(del);
        popup(m, px, py);
    }

    void noteMenu(const std::wstring& id, float px, float py) {
        Note* n = FindNote(id);
        if (!n) return;
        std::vector<MenuItem> m;
        if (!n->deleted) {
            MenuItem pin; pin.text = n->pinned ? T(L"Nicht mehr anheften", L"Unpin Note") : T(L"Notiz anheften", L"Pin Note");
            pin.action = [this, id] { if (Note* x = FindNote(id)) { x->pinned = !x->pinned; x->modified = store::Now(); Save(); collect(); invalidate(); } };
            m.push_back(pin);
            MenuItem mv; mv.text = T(L"Bewegen nach", L"Move to");
            for (auto& f : g_folders) {
                if (f.deleted) continue;
                MenuItem s; s.text = f.name; s.checked = f.id == n->folder;
                std::wstring fid = f.id;
                s.action = [this, id, fid] { if (Note* x = FindNote(id)) { x->folder = fid; x->modified = store::Now(); Save(); collect(); invalidate(); } };
                mv.sub.push_back(s);
            }
            m.push_back(mv);
            MenuItem cp; cp.text = T(L"Text kopieren", L"Copy Text");
            cp.action = [this, id] { if (Note* x = FindNote(id)) CopyToClipboard(x->text); };
            m.push_back(cp);
            m.push_back(MenuItem::Sep());
        }
        MenuItem del; del.text = n->deleted ? T(L"Endgültig löschen", L"Delete Permanently") : T(L"Löschen", L"Delete");
        del.action = [this, id] { deleteNote(id); };
        m.push_back(del);
        popup(m, px, py);
    }

    void move(float px, float py) override {}

    void wheel(float delta) override {
        if (PtIn(listRect(), mx, my)) listScroll = std::max(0.0f, listScroll - delta * S(60));
    }

    bool keyDown(UINT vk) override {
        bool ctrl = GetKeyState(VK_CONTROL) < 0;
        if (ctrl && vk == 'N') { newNote(); return true; }
        if (ctrl && vk == 'F') { focus(&search); search.anchor = 0; search.caret = search.text.size(); return true; }
        if (ctrl && GetKeyState(VK_SHIFT) < 0 && vk == 'L') { toggleChecklistLine(); return true; }
        if (focused == &folderName) {
            if (vk == VK_RETURN) { finishFolderName(true); return true; }
            if (vk == VK_ESCAPE) { finishFolderName(false); return true; }
            return false;
        }
        if (focused == &search) {
            if (vk == VK_ESCAPE) { search.text.clear(); collect(); focus(nullptr); return true; }
            if (vk == VK_RETURN || vk == VK_DOWN) { if (!shown.empty()) select(shown.front()); return true; }
            return false;
        }
        if (focused == &editor && vk == VK_RETURN && !ctrl) {
            // Return in a checklist line starts the next item; on an empty item it ends the list
            size_t ls = editor.caret;
            while (ls > 0 && editor.text[ls - 1] != L'\n') --ls;
            if (ls < editor.text.size() && (editor.text[ls] == kOpen || editor.text[ls] == kDone)) {
                size_t le = editor.text.find(L'\n', ls);
                if (le == std::wstring::npos) le = editor.text.size();
                std::wstring body = StripBox(editor.text.substr(ls, le - ls));
                if (body.empty()) {
                    editor.text.erase(ls, le - ls);
                    editor.caret = editor.anchor = ls;
                    editor.changed = true;
                    editor.set(editor.text);
                    editor.caret = editor.anchor = ls;
                    return true;
                }
                editor.insert(L"\n" + std::wstring(1, kOpen) + L" ");
                return true;
            }
            return false;
        }
        if (!focused) {
            if (vk == VK_DELETE || vk == VK_BACK) { if (!noteSel.empty()) deleteNote(noteSel); return true; }
            if (vk == VK_UP || vk == VK_DOWN) {
                auto it = std::find(shown.begin(), shown.end(), noteSel);
                int i = it == shown.end() ? -1 : (int)(it - shown.begin());
                i = std::clamp(i + (vk == VK_DOWN ? 1 : -1), 0, (int)shown.size() - 1);
                if (i >= 0 && i < (int)shown.size()) { select(shown[i]); focus(nullptr); }
                return true;
            }
            if (vk == VK_RETURN) { if (FindNote(noteSel)) focus(&editor); return true; }
        }
        return false;
    }

    void chr(wchar_t c) override {}

    void onChar(wchar_t c) override {
        AppWindow::onChar(c);
        if (focused == &search) { collect(); if (!shown.empty() && std::find(shown.begin(), shown.end(), noteSel) == shown.end()) select(shown.front()), focus(&search); }
    }
    bool onKey(UINT vk, bool down) override {
        bool r = AppWindow::onKey(vk, down);
        if (down && focused == &search && (vk == VK_BACK || vk == VK_DELETE || (GetKeyState(VK_CONTROL) < 0 && vk == 'V'))) collect();
        return r;
    }
};

static NotesApp* g_app = nullptr;
static void AppReloaded() { if (g_app && g_app->isOpen()) g_app->reloaded(); }

std::wstring Add(const std::wstring& text) {
    Load();
    if (g_app && g_app->isOpen()) g_app->commitEditor();   // what is being typed is saved first
    Note n;
    n.id = store::NewId();
    n.folder = L"default";
    n.created = n.modified = store::Now();
    n.text = text;
    g_notes.push_back(n);
    Save();
    if (g_app && g_app->isOpen()) { g_app->collect(); g_app->invalidate(); }
    Log(L"notes: added a note from Spotlight");
    return n.id;
}

void Open(const std::wstring& arg) {
    if (!g_app) g_app = new NotesApp();
    g_app->openApp();
    if (arg == L"*new") {   // Quick Note (hot corner, Spotlight): a new note, ready for typing
        g_app->newNote();
        g_app->focus(&g_app->editor);
        g_app->invalidate();
        return;
    }
    if (!arg.empty() && FindNote(arg)) {
        Note* n = FindNote(arg);
        g_app->folderSel = n->deleted ? L"*trash" : L"*all";
        g_app->search.text.clear();
        g_app->collect();
        g_app->select(arg);
    }
}
bool IsOpen() { return g_app && g_app->isOpen(); }
void Close() { if (g_app) g_app->closeApp(); }
HWND Window() { return g_app ? g_app->hwnd : nullptr; }

// headless: "demo" fills sample notes in a temporary list (not saved), "search <text>", "new"
void TestOpenNote(const std::wstring& id) {
    if (!g_app) g_app = new NotesApp();
    g_app->openApp();
    g_app->folderSel = L"*all";
    g_app->collect();
    g_app->select(id);
}
void TestType(const std::wstring& text) { if (g_app) { for (wchar_t c : text) g_app->editor.chr(c); g_app->dirtyAt = NowSeconds(); } }
std::wstring TestEditorText() { return g_app ? g_app->editor.text : L""; }
void TestCommit() { if (g_app) g_app->commitEditor(); }

void TestCmd(const std::wstring& cmd) {
    if (!g_app) g_app = new NotesApp();
    std::wistringstream ws(cmd);
    std::wstring op;
    ws >> op;
    std::wstring rest;
    std::getline(ws, rest);
    if (!rest.empty() && rest[0] == L' ') rest.erase(0, 1);
    if (op == L"demo") {
        Load();
        double now = store::Now();
        Folder w{L"work", T(L"Arbeit", L"Work"), now, 0};
        g_folders.push_back(w);
        auto add = [&](const std::wstring& folder, const std::wstring& text, double ago, bool pin) {
            Note n;
            n.id = store::NewId(); n.folder = folder; n.text = text; n.created = now - ago - 3600; n.modified = now - ago; n.pinned = pin;
            g_notes.push_back(n);
            return n.id;
        };
        add(L"default", L"Einkaufsliste\n\u25CF Milch\n\u25CB Brot\n\u25CB Äpfel\n\u25CF Kaffee", 600, true);
        std::wstring id = add(L"work", L"Ideen für QuasarOS 3.0\nStage Manager mit Gruppen links am Rand.\nQuick Look mit der Leertaste.\n\n\u25CF Notizen-App\n\u25CB Kalender mit Terminen\n\u25CB Bildschirmzeit", 120, false);
        add(L"default", L"Rezept Tomatensuppe\n500 g Tomaten, 1 Zwiebel, Knoblauch, Salz, Pfeffer.", 86400 * 1.2, false);
        add(L"work", L"Meeting Notizen\nRelease am Freitag, danach Feedback sammeln.", 86400 * 3, false);
        add(L"default", L"Bücher\nProject Hail Mary, Dune, Der Hobbit", 86400 * 12, false);
        g_app->openApp();
        g_app->folderSel = L"*all";
        g_app->collect();
        g_app->select(id);
    } else if (op == L"search") {
        g_app->openApp();
        g_app->search.text = rest;
        g_app->focus(&g_app->search);
        g_app->collect();
        if (!g_app->shown.empty()) g_app->select(g_app->shown.front());
        g_app->focus(&g_app->search);
    } else if (op == L"folder") {
        g_app->openApp();
        g_app->commitEditor();
        g_app->folderSel = rest;
        g_app->collect();
        g_app->noteSel.clear();
        g_app->select(g_app->shown.empty() ? L"" : g_app->shown.front());
    } else if (op == L"quick") {   // Quick Note as the hot corner opens it, then typing
        Open(L"*new");
        for (wchar_t c : rest) g_app->onChar(c);
    } else if (op == L"new") {
        g_app->openApp();
        g_app->newNote();
        for (wchar_t c : rest) g_app->editor.chr(c);
    }
    g_app->invalidate();
}

} // namespace q::notes
