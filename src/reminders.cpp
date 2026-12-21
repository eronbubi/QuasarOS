// QuasarOS - Reminders: lists, smart lists (Today, Scheduled, All, Flagged, Completed), due dates
// with notifications in the Dynamic Island, flags and priorities. Stored in reminders.txt.
#include "appwin.h"
#include "qapps.h"
#include "reminders.h"
#include "island.h"
#include "calendar.h"
#include <sstream>
#include <set>

namespace q::reminders {

struct List { std::wstring id, name; uint32_t color = 0x0A84FF; double modified = 0, deleted = 0; };
struct Rem {
    std::wstring id, list, title, notes;
    double due = 0, done = 0, created = 0, modified = 0, deleted = 0;
    bool hasTime = false, flag = false, notified = false;
    int prio = 0;
};

static std::vector<List> g_lists;
static std::vector<Rem> g_rems;
static bool g_loaded = false;
static const uint32_t kColors[] = {0xFF3B30, 0xFF9F0A, 0xFFCC00, 0x34C759, 0x0A84FF, 0x5E5CE6, 0xBF5AF2, 0xA2845E};

static std::wstring FilePath() { return store::Path(L"reminders.txt"); }

static void Load() {
    if (g_loaded) return;
    g_loaded = true;
    g_lists.clear();
    g_rems.clear();
    for (auto& line : store::ReadLines(FilePath())) {
        auto f = store::Split(line);
        if (f.size() >= 6 && f[0] == L"L") {
            List l;
            l.id = f[1]; l.name = store::Unesc(f[2]); l.color = (uint32_t)wcstoul(f[3].c_str(), nullptr, 16);
            l.modified = _wtof(f[4].c_str()); l.deleted = _wtof(f[5].c_str());
            g_lists.push_back(l);
        } else if (f.size() >= 14 && f[0] == L"R") {
            Rem r;
            r.id = f[1]; r.list = f[2]; r.title = store::Unesc(f[3]); r.notes = store::Unesc(f[4]);
            r.due = _wtof(f[5].c_str()); r.hasTime = f[6] == L"1"; r.flag = f[7] == L"1"; r.prio = _wtoi(f[8].c_str());
            r.done = _wtof(f[9].c_str()); r.created = _wtof(f[10].c_str()); r.modified = _wtof(f[11].c_str());
            r.deleted = _wtof(f[12].c_str()); r.notified = f[13] == L"1";
            g_rems.push_back(r);
        }
    }
    bool has = false;
    for (auto& l : g_lists) has |= l.id == L"default";
    if (!has) g_lists.insert(g_lists.begin(), List{L"default", T(L"Erinnerungen", L"Reminders"), 0x0A84FF, 0, 0});
}

static void Save() {
    std::vector<std::wstring> lines;
    wchar_t buf[160];
    for (auto& l : g_lists) {
        swprintf_s(buf, L"%06X\t%.0f\t%.0f", l.color, l.modified, l.deleted);
        lines.push_back(L"L\t" + l.id + L"\t" + store::Esc(l.name) + L"\t" + buf);
    }
    for (auto& r : g_rems) {
        swprintf_s(buf, L"%.0f\t%d\t%d\t%d\t%.0f\t%.0f\t%.0f\t%.0f\t%d", r.due, r.hasTime ? 1 : 0, r.flag ? 1 : 0, r.prio, r.done, r.created, r.modified, r.deleted, r.notified ? 1 : 0);
        lines.push_back(L"R\t" + r.id + L"\t" + r.list + L"\t" + store::Esc(r.title) + L"\t" + store::Esc(r.notes) + L"\t" + buf);
    }
    store::WriteLines(FilePath(), lines);
    store::Touched(L"reminders");
}

static void AppReloaded();
// The account sync wrote reminders.txt: read it again; the open reminder follows unless it is being typed in.
void Reload() { g_loaded = false; Load(); AppReloaded(); }

static List* FindList(const std::wstring& id) { for (auto& l : g_lists) if (l.id == id) return &l; return nullptr; }
static Rem* FindRem(const std::wstring& id) { for (auto& r : g_rems) if (r.id == id) return &r; return nullptr; }
static uint32_t ColorOf(const Rem& r) { List* l = FindList(r.list); return l ? l->color : 0x0A84FF; }

static double StartOfDay(double t) {
    SYSTEMTIME st = store::ToLocal(t);
    st.wHour = st.wMinute = st.wSecond = st.wMilliseconds = 0;
    return store::FromLocal(st);
}
static bool IsToday(const Rem& r) { return r.due > 0 && StartOfDay(r.due) <= StartOfDay(store::Now()); }
static bool Overdue(const Rem& r) {
    if (r.due <= 0 || r.done) return false;
    double now = store::Now();
    return r.hasTime ? r.due < now : StartOfDay(r.due) < StartOfDay(now);
}

static std::wstring DueText(const Rem& r) {
    if (r.due <= 0) return L"";
    double now = store::Now();
    std::wstring d;
    if (store::DayKey(r.due) == store::DayKey(now)) d = T(L"Heute", L"Today");
    else if (store::DayKey(r.due) == store::DayKey(now + 86400)) d = T(L"Morgen", L"Tomorrow");
    else if (store::DayKey(r.due) == store::DayKey(now - 86400)) d = T(L"Gestern", L"Yesterday");
    else {
        SYSTEMTIME st = store::ToLocal(r.due);
        wchar_t buf[64] = L"";
        GetDateFormatEx(LocaleName(), DATE_SHORTDATE, &st, nullptr, buf, 64, nullptr);
        d = buf;
    }
    if (r.hasTime) d += L", " + store::TimeText(r.due);
    return d;
}

static Item ToItem(const Rem& r) {
    Item i;
    i.id = r.id; i.title = r.title.empty() ? T(L"Neue Erinnerung", L"New Reminder") : r.title; i.due = r.due; i.hasTime = r.hasTime; i.flag = r.flag;
    i.color = ColorOf(r);
    List* l = FindList(r.list);
    i.list = l ? l->name : L"";
    return i;
}

std::vector<Item> Today(int max) {
    Load();
    std::vector<const Rem*> v;
    for (auto& r : g_rems) if (!r.deleted && !r.done && IsToday(r)) v.push_back(&r);
    std::sort(v.begin(), v.end(), [](const Rem* a, const Rem* b) { return a->due < b->due; });
    std::vector<Item> out;
    for (auto* r : v) { out.push_back(ToItem(*r)); if ((int)out.size() >= max) break; }
    return out;
}

std::vector<Item> Search(const std::wstring& query, int max) {
    Load();
    std::vector<Item> out;
    std::wstring q = ToLower(query);
    if (q.empty()) return out;
    for (auto& r : g_rems) {
        if (r.deleted || r.done) continue;
        if (ToLower(r.title).find(q) == std::wstring::npos && ToLower(r.notes).find(q) == std::wstring::npos) continue;
        out.push_back(ToItem(r));
        if ((int)out.size() >= max) break;
    }
    return out;
}

static void RefreshApp();

std::vector<Item> OpenList(int max) {
    Load();
    std::vector<const Rem*> v;
    for (auto& r : g_rems) if (!r.deleted && !r.done) v.push_back(&r);
    std::sort(v.begin(), v.end(), [](const Rem* a, const Rem* b) {
        if ((a->due > 0) != (b->due > 0)) return a->due > 0;
        if (a->due != b->due) return a->due < b->due;
        return a->created < b->created;
    });
    std::vector<Item> out;
    for (auto* r : v) { out.push_back(ToItem(*r)); if ((int)out.size() >= max) break; }
    return out;
}

void Add(const std::wstring& title, double due, bool hasTime) {
    Load();
    Rem r;
    r.id = store::NewId(); r.list = L"default"; r.title = title; r.created = r.modified = store::Now();
    r.due = due > 0 ? due : 0;
    r.hasTime = due > 0 && hasTime;
    g_rems.push_back(r);
    Save();
    RefreshApp();
}

int OpenCount() {
    Load();
    int n = 0;
    for (auto& r : g_rems) if (!r.deleted && !r.done) ++n;
    return n;
}

int DueCount() {
    Load();
    int n = 0;
    for (auto& r : g_rems) if (!r.deleted && !r.done && IsToday(r)) ++n;
    return n;
}

static class RemindersApp* g_app = nullptr;

void Complete(const std::wstring& id) {
    Load();
    if (Rem* r = FindRem(id)) { r->done = r->done ? 0 : store::Now(); r->modified = store::Now(); Save(); RefreshApp(); }
}

void Tick() {
    Load();
    double now = store::Now();
    bool changed = false;
    for (auto& r : g_rems) {
        if (r.deleted || r.done || r.notified || r.due <= 0) continue;
        double at = r.hasTime ? r.due : StartOfDay(r.due) + 9 * 3600;   // all-day reminders at 9:00
        if (at > now || now - at > 6 * 3600) continue;
        r.notified = true;
        changed = true;
        std::wstring id = r.id;
        IslandNotify(T(L"Erinnerungen", L"Reminders"), r.title.empty() ? T(L"Neue Erinnerung", L"New Reminder") : r.title, DueText(r),
                     L"quasaros:reminders", [id] { Open(id); });
    }
    if (changed) Save();
}

// ---- the window ----

enum Smart { sToday, sScheduled, sAll, sFlagged, sDone };

class RemindersApp : public AppWindow {
public:
    std::wstring sel = L"*today";            // *today *scheduled *all *flagged *done or a list id
    std::wstring remSel;
    TextEdit title, notes, listName, search;
    bool namingList = false;
    std::wstring renameList;
    bool showDone = false;
    float scroll = 0;
    std::map<std::wstring, double> justDone;
    struct Hit { D2D1_RECT_F r; std::wstring id; int kind; };   // kind 0 row, 1 check, 2 flag, 3 date chip, 4 prio chip, 5 info
    std::vector<Hit> hits, sideHits;
    D2D1_RECT_F addRow{}, addListBtn{}, listNameBox{}, showDoneBtn{}, searchBox{}, titleBox{}, notesBox{};

    RemindersApp() {
        key = L"quasaros.reminders";
        contentW = 880; contentH = 580; sidebarW = 240;
        title.multiline = false; notes.multiline = false; listName.multiline = false; search.multiline = false;
    }
    std::wstring windowTitle() const override { return T(L"Erinnerungen", L"Reminders"); }

    uint32_t selColor() const {
        if (sel == L"*today") return 0x0A84FF;
        if (sel == L"*scheduled") return 0xFF3B30;
        if (sel == L"*all") return g.dark ? 0xE5E5EA : 0x3A3A3C;
        if (sel == L"*flagged") return 0xFF9F0A;
        if (sel == L"*done") return 0x8E8E93;
        for (auto& l : g_lists) if (l.id == sel) return l.color;
        return 0x0A84FF;
    }
    std::wstring selName() const {
        if (sel == L"*today") return T(L"Heute", L"Today");
        if (sel == L"*scheduled") return T(L"Geplant", L"Scheduled");
        if (sel == L"*all") return T(L"Alle", L"All");
        if (sel == L"*flagged") return T(L"Markiert", L"Flagged");
        if (sel == L"*done") return T(L"Erledigt", L"Completed");
        for (auto& l : g_lists) if (l.id == sel) return l.name;
        return L"";
    }

    bool visibleIn(const Rem& r, const std::wstring& s, bool done) const {
        if (r.deleted) return false;
        bool recently = justDone.count(r.id) != 0;
        bool isDone = r.done > 0 && !recently;
        if (!search.text.empty()) {
            std::wstring q = ToLower(search.text);
            return !isDone && (ToLower(r.title).find(q) != std::wstring::npos || ToLower(r.notes).find(q) != std::wstring::npos);
        }
        if (s == L"*done") return r.done > 0;
        if (isDone && !done) return false;
        if (s == L"*today") return IsToday(r);
        if (s == L"*scheduled") return r.due > 0;
        if (s == L"*all") return true;
        if (s == L"*flagged") return r.flag;
        return r.list == s;
    }
    int countFor(const std::wstring& s) const {
        int n = 0;
        for (auto& r : g_rems) if (visibleIn(r, s, false) && (s == L"*done" || !r.done)) ++n;
        return n;
    }
    static int listIndex(const std::wstring& id) {
        for (int i = 0; i < (int)g_lists.size(); ++i) if (g_lists[i].id == id) return i;
        return 999;
    }
    std::vector<Rem*> rows() {
        std::vector<Rem*> v;
        for (auto& r : g_rems) if (visibleIn(r, sel, showDone)) v.push_back(&r);
        std::stable_sort(v.begin(), v.end(), [&](Rem* a, Rem* b) {
            bool ad = a->done && !justDone.count(a->id), bd = b->done && !justDone.count(b->id);
            if (ad != bd) return !ad;
            if (sel == L"*scheduled" || sel == L"*today") {
                if (a->due != b->due) return a->due < b->due;
            }
            if (sel == L"*done") return a->done > b->done;
            if (sel == L"*all" && a->list != b->list) return listIndex(a->list) < listIndex(b->list);
            return a->created < b->created;
        });
        return v;
    }

    std::wstring loadedTitle, loadedNotes;   // what the fields showed before the user typed
    // Return in the title of a reminder without a date: "Zahnarzt morgen 10 Uhr" becomes
    // "Zahnarzt", due tomorrow at 10:00, like the Mac's Reminders
    void applyQuickDate() {
        Rem* r = FindRem(remSel);
        // a new reminder (its title was empty) may carry the list's default day, which the typed date replaces
        if (!r || title.text == loadedTitle || (r->due > 0 && !loadedTitle.empty())) return;
        std::wstring t;
        double s = 0, e = 0;
        bool allDay = false;
        if (!calendar::ParseQuick(title.text, t, s, e, allDay) || t.empty()) return;
        r->due = s;
        r->hasTime = !allDay;
        r->notified = false;
        r->modified = store::Now();
        title.set(t);
        Save();
    }
    void commit() {
        Rem* r = FindRem(remSel);
        if (!r) return;
        bool ch = false;
        // only what the user typed is saved: after a sync the reminder may be newer than the fields
        if (title.text != loadedTitle && r->title != title.text) { r->title = title.text; ch = true; }
        if (notes.text != loadedNotes && r->notes != notes.text) { r->notes = notes.text; ch = true; }
        loadedTitle = title.text;
        loadedNotes = notes.text;
        if (ch) { r->modified = store::Now(); Save(); }
    }
    void reloaded() {
        Rem* r = FindRem(remSel);
        if (!r) {
            remSel.clear();
            title.set(L"");
            notes.set(L"");
            loadedTitle.clear();
            loadedNotes.clear();
            focus(nullptr);
        } else {
            if (title.text == loadedTitle && r->title != title.text) { size_t c = title.caret; title.set(r->title); title.caret = title.anchor = std::min(c, title.text.size()); loadedTitle = title.text; }
            if (notes.text == loadedNotes && r->notes != notes.text) { size_t c = notes.caret; notes.set(r->notes); notes.caret = notes.anchor = std::min(c, notes.text.size()); loadedNotes = notes.text; }
        }
        invalidate();
    }
    void selectRem(const std::wstring& id, bool edit) {
        commit();
        // an empty new reminder that is left goes away
        if (Rem* old = FindRem(remSel)) {
            if (old->id != id && old->title.empty() && old->notes.empty()) {
                std::wstring gone = old->id;
                g_rems.erase(std::remove_if(g_rems.begin(), g_rems.end(), [&](const Rem& x) { return x.id == gone; }), g_rems.end());
                Save();
            }
        }
        remSel = id;
        Rem* r = FindRem(id);
        title.set(r ? r->title : L"");
        notes.set(r ? r->notes : L"");
        loadedTitle = title.text;
        loadedNotes = notes.text;
        focus(r && edit ? &title : nullptr);
    }
    void newRem() {
        commit();
        Rem r;
        r.id = store::NewId();
        r.list = (sel[0] == L'*') ? L"default" : sel;
        r.created = r.modified = store::Now();
        if (sel == L"*today" || sel == L"*scheduled") r.due = StartOfDay(store::Now());
        if (sel == L"*flagged") r.flag = true;
        if (sel == L"*done") sel = L"default";
        g_rems.push_back(r);
        search.text.clear();
        remSel.clear();
        selectRem(r.id, true);
    }
    void toggleDone(const std::wstring& id) {
        Rem* r = FindRem(id);
        if (!r) return;
        if (r->done) { r->done = 0; justDone.erase(id); }
        else { r->done = store::Now(); justDone[id] = NowSeconds(); PlayUiSound(UiSound::Pop); }
        r->modified = store::Now();
        Save();
    }
    void deleteRem(const std::wstring& id) {
        Rem* r = FindRem(id);
        if (!r) return;
        r->deleted = r->modified = store::Now();
        r->title.clear(); r->notes.clear();
        Save();
        if (id == remSel) { remSel.clear(); focus(nullptr); }
    }

    void opened() override { Load(); }
    void closed() override { commit(); selectRem(L"", false); }
    void tick() override {
        double t = NowSeconds();
        bool ch = false;
        for (auto it = justDone.begin(); it != justDone.end();) {
            if (t - it->second > 1.6) { it = justDone.erase(it); ch = true; } else ++it;
        }
        if (ch) invalidate();
        if (focused == &title || focused == &notes) {
            Rem* r = FindRem(remSel);
            if (r && (title.text != loadedTitle || notes.text != loadedNotes)) { commit(); }
        }
    }
    bool toolbarControl(float px, float py) const override { return PtIn(searchBox, px, py); }

    void drawToolbar(ID2D1DeviceContext* dc, const D2D1_RECT_F& r) override {
        float cy = (r.top + r.bottom) / 2;
        searchBox = D2D1::RectF(r.right - S(14) - S(200), cy - S(14), r.right - S(14), cy + S(14));
        DrawSearchField(dc, searchBox, search, T(L"Suchen", L"Search"));
    }

    void drawSidebar(ID2D1DeviceContext* dc, const D2D1_RECT_F& r) override {
        AppPal p = Pal();
        sideHits.clear();
        struct T5 { const wchar_t* de; const wchar_t* en; const wchar_t* id; uint32_t c; };
        // i18n-table: {de, en} pairs below are translated with T()
        const T5 tiles[] = {{L"Heute", L"Today", L"*today", 0x0A84FF}, {L"Geplant", L"Scheduled", L"*scheduled", 0xFF3B30},
                            {L"Alle", L"All", L"*all", g.dark ? 0x8E8E93u : 0x3A3A3Cu}, {L"Markiert", L"Flagged", L"*flagged", 0xFF9F0A},
                            {L"Erledigt", L"Completed", L"*done", 0x8E8E93}};
        float tw = (r.right - r.left - S(30)) / 2, th = S(62);
        for (int i = 0; i < 5; ++i) {
            float tx = r.left + S(10) + (i % 2) * (tw + S(10)), ty = r.top + S(2) + (i / 2) * (th + S(10));
            D2D1_RECT_F tr = D2D1::RectF(tx, ty, tx + tw, ty + th);
            bool on = sel == tiles[i].id && search.text.empty();
            dc->FillRoundedRectangle(D2D1::RoundedRect(tr, S(10), S(10)), Brush(dc, on ? Hex(tiles[i].c) : (g.dark ? Hex(0x3A3A3C) : Hex(0xFFFFFF))));
            if (!on) dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(tr.left + 0.5f, tr.top + 0.5f, tr.right - 0.5f, tr.bottom - 0.5f), S(10), S(10)), Brush(dc, p.sep), 1.0f);
            D2D1_POINT_2F ic = D2D1::Point2F(tr.left + S(20), tr.top + S(20));
            dc->FillEllipse(D2D1::Ellipse(ic, S(12), S(12)), Brush(dc, on ? Hex(0xFFFFFF) : Hex(tiles[i].c)));
            D2D1_COLOR_F gc = on ? Hex(tiles[i].c) : Hex(0xFFFFFF);
            drawSmartGlyph(dc, i, ic, gc);
            DrawTextRight(dc, std::to_wstring(countFor(tiles[i].id)), Font(S(20), Weight::Bold), D2D1::RectF(tr.left, tr.top + S(6), tr.right - S(12), tr.top + S(34)),
                          on ? Hex(0xFFFFFF) : p.text);
            DrawText(dc, T(tiles[i].de, tiles[i].en), Font(S(12.5f), Weight::Semibold), D2D1::RectF(tr.left + S(10), tr.top + S(38), tr.right - S(6), tr.bottom - S(4)),
                     on ? Hex(0xFFFFFF) : p.sub, true);
            sideHits.push_back({tr, tiles[i].id, 0});
        }
        float y = r.top + S(2) + 3 * (th + S(10)) + S(6);
        DrawText(dc, T(L"Meine Listen", L"My Lists"), Font(S(11.5f), Weight::Semibold), D2D1::RectF(r.left + S(18), y, r.right, y + S(20)), p.sub, true);
        y += S(24);
        for (auto& l : g_lists) {
            if (l.deleted) continue;
            D2D1_RECT_F rr = D2D1::RectF(r.left + S(10), y, r.right - S(10), y + S(32));
            bool on = sel == l.id && search.text.empty();
            if (on) dc->FillRoundedRectangle(D2D1::RoundedRect(rr, S(7), S(7)), Brush(dc, g.dark ? Rgba(1, 1, 1, 0.12f) : Rgba(0, 0, 0, 0.08f)));
            else if (hot(rr)) dc->FillRoundedRectangle(D2D1::RoundedRect(rr, S(7), S(7)), Brush(dc, p.hover));
            D2D1_POINT_2F c = D2D1::Point2F(rr.left + S(16), (rr.top + rr.bottom) / 2);
            dc->FillEllipse(D2D1::Ellipse(c, S(10), S(10)), Brush(dc, Hex(l.color)));
            // list glyph: three short lines
            for (int k = -1; k <= 1; ++k)
                dc->DrawLine(D2D1::Point2F(c.x - S(4), c.y + k * S(3)), D2D1::Point2F(c.x + S(4), c.y + k * S(3)), Brush(dc, Hex(0xFFFFFF)), S(1.2f));
            if (renameList == l.id) {
                listNameBox = D2D1::RectF(rr.left + S(32), rr.top + S(4), rr.right - S(4), rr.bottom - S(4));
                DrawField(dc, listNameBox, listName, L"", 12.5f);
            } else {
                DrawText(dc, l.name, Font(S(13)), D2D1::RectF(rr.left + S(34), rr.top, rr.right - S(36), rr.bottom), p.text, true);
                DrawTextRight(dc, std::to_wstring(countFor(l.id)), Font(S(12.5f)), D2D1::RectF(rr.right - S(40), rr.top, rr.right - S(10), rr.bottom), p.sub, true);
            }
            sideHits.push_back({rr, l.id, 1});
            y += S(34);
        }
        if (namingList) {
            listNameBox = D2D1::RectF(r.left + S(42), y + S(4), r.right - S(14), y + S(28));
            DrawField(dc, listNameBox, listName, T(L"Name der Liste", L"List name"), 12.5f);
            y += S(34);
        }
        addListBtn = D2D1::RectF(r.left + S(10), r.bottom - S(40), r.right - S(10), r.bottom - S(10));
        if (hot(addListBtn)) dc->FillRoundedRectangle(D2D1::RoundedRect(addListBtn, S(7), S(7)), Brush(dc, p.hover));
        DrawPlusGlyph(dc, D2D1::Point2F(addListBtn.left + S(14), (addListBtn.top + addListBtn.bottom) / 2), S(5), p.sub, S(1.5f));
        DrawText(dc, T(L"Liste hinzufügen", L"Add List"), Font(S(13)), D2D1::RectF(addListBtn.left + S(28), addListBtn.top, addListBtn.right, addListBtn.bottom), p.sub, true);
    }

    void drawSmartGlyph(ID2D1DeviceContext* dc, int i, D2D1_POINT_2F c, D2D1_COLOR_F col) {
        auto* b = Brush(dc, col);
        float w = S(1.5f);
        if (i == 0) {   // today: a calendar page
            dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(c.x - S(5.5f), c.y - S(5), c.x + S(5.5f), c.y + S(5.5f)), S(1.5f), S(1.5f)), b, w);
            dc->DrawLine(D2D1::Point2F(c.x - S(5.5f), c.y - S(2)), D2D1::Point2F(c.x + S(5.5f), c.y - S(2)), b, w);
        } else if (i == 1) {   // scheduled: a calendar with a dot
            dc->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(c.x - S(5.5f), c.y - S(5), c.x + S(5.5f), c.y + S(5.5f)), S(1.5f), S(1.5f)), b, w);
            dc->FillEllipse(D2D1::Ellipse(D2D1::Point2F(c.x + S(1.5f), c.y + S(1.8f)), S(1.6f), S(1.6f)), b);
        } else if (i == 2) {   // all: a tray
            dc->DrawLine(D2D1::Point2F(c.x - S(5), c.y - S(3)), D2D1::Point2F(c.x + S(5), c.y - S(3)), b, w);
            dc->DrawLine(D2D1::Point2F(c.x - S(5), c.y + S(0.5f)), D2D1::Point2F(c.x + S(5), c.y + S(0.5f)), b, w);
            dc->DrawLine(D2D1::Point2F(c.x - S(5), c.y + S(4)), D2D1::Point2F(c.x + S(5), c.y + S(4)), b, w);
        } else if (i == 3) {   // flagged: a flag
            dc->DrawLine(D2D1::Point2F(c.x - S(4), c.y - S(6)), D2D1::Point2F(c.x - S(4), c.y + S(6)), b, w);
            dc->FillRectangle(D2D1::RectF(c.x - S(4), c.y - S(6), c.x + S(5), c.y), b);
        } else {   // completed: a check
            dc->DrawLine(D2D1::Point2F(c.x - S(5), c.y), D2D1::Point2F(c.x - S(1.5f), c.y + S(4)), b, S(1.8f));
            dc->DrawLine(D2D1::Point2F(c.x - S(1.5f), c.y + S(4)), D2D1::Point2F(c.x + S(5.5f), c.y - S(4.5f)), b, S(1.8f));
        }
    }

    void drawBody(ID2D1DeviceContext* dc, const D2D1_RECT_F& b) override {
        AppPal p = Pal();
        hits.clear();
        float y = b.top + S(12) - scroll;
        bool searching = !search.text.empty();
        DrawText(dc, searching ? TF(L"Ergebnisse für „%s“", L"Results for \u201C%s\u201D", search.text) : selName(), Font(S(26), Weight::Bold),
                 D2D1::RectF(b.left + S(28), y, b.right - S(160), y + S(40)), searching ? p.text : Hex(selColor()), true);
        if (!searching && sel != L"*done") {
            int n = countFor(sel);
            DrawTextRight(dc, std::to_wstring(n), Font(S(26), Weight::Bold), D2D1::RectF(b.right - S(140), y, b.right - S(28), y + S(40)), Hex(selColor()), true);
        }
        y += S(46);
        if (!searching && sel != L"*done") {
            showDoneBtn = RectF(b.left + S(28), y, S(220), S(20));
            DrawText(dc, showDone ? T(L"Erledigte ausblenden", L"Hide Completed") : T(L"Erledigte einblenden", L"Show Completed"), Font(S(12)), showDoneBtn,
                     hot(showDoneBtn) ? Accent() : p.sub, true);
            y += S(26);
        } else showDoneBtn = {};
        auto list = rows();
        std::wstring lastGroup;
        for (Rem* r : list) {
            // groups: Scheduled by day, All by list
            std::wstring group;
            if (sel == L"*scheduled" && !searching) group = store::LongDate(r->due, false);
            else if (sel == L"*all" && !searching) { List* l = FindList(r->list); group = l ? l->name : L""; }
            if (!group.empty() && group != lastGroup) {
                lastGroup = group;
                y += S(6);
                DrawText(dc, group, Font(S(14), Weight::Bold), D2D1::RectF(b.left + S(28), y, b.right - S(28), y + S(22)),
                         sel == L"*all" ? Hex(ColorOf(*r)) : p.text, true);
                y += S(28);
            }
            bool selected = r->id == remSel;
            float rowH = S(44);
            bool hasSub = !r->notes.empty() || r->due > 0 || r->flag || selected;
            if (hasSub) rowH = S(56);
            if (selected) rowH = S(74);
            D2D1_RECT_F rr = D2D1::RectF(b.left + S(14), y, b.right - S(14), y + rowH);
            if (selected) dc->FillRoundedRectangle(D2D1::RoundedRect(rr, S(8), S(8)), Brush(dc, p.sel));
            bool doneNow = r->done > 0;
            D2D1_POINT_2F cc = D2D1::Point2F(rr.left + S(22), rr.top + S(20));
            DrawCheck(dc, cc, S(9.5f), doneNow, Hex(ColorOf(*r)));
            hits.push_back({D2D1::RectF(cc.x - S(13), cc.y - S(13), cc.x + S(13), cc.y + S(13)), r->id, 1});
            float tx = rr.left + S(44);
            std::wstring pr = r->prio == 3 ? L"!!! " : r->prio == 2 ? L"!! " : r->prio == 1 ? L"! " : L"";
            if (selected) {
                titleBox = D2D1::RectF(tx, rr.top + S(9), rr.right - S(46), rr.top + S(31));
                title.multiline = false;
                title.draw(dc, titleBox, EditFont(S(14), false), p.text, T(L"Neue Erinnerung", L"New Reminder"), p.faint);
                notesBox = D2D1::RectF(tx, rr.top + S(31), rr.right - S(46), rr.top + S(49));
                notes.draw(dc, notesBox, EditFont(S(12), false), p.sub, T(L"Notizen hinzufügen", L"Add Note"), p.faint);
                // chips: date, flag, priority
                float cx = tx, cy = rr.top + S(52);
                auto chip = [&](const std::wstring& text, bool on, D2D1_COLOR_F col, int kind) {
                    float w = MeasureText(text, Font(S(11.5f))).width + S(18);
                    D2D1_RECT_F c = D2D1::RectF(cx, cy, cx + w, cy + S(18));
                    dc->FillRoundedRectangle(D2D1::RoundedRect(c, S(9), S(9)), Brush(dc, on ? col : p.field));
                    DrawText(dc, text, Font(S(11.5f), Weight::Medium, true), c, on ? Hex(0xFFFFFF) : p.sub, true);
                    hits.push_back({c, r->id, kind});
                    cx += w + S(6);
                };
                chip(r->due > 0 ? DueText(*r) : T(L"Datum hinzufügen", L"Add Date"), r->due > 0, Overdue(*r) ? Hex(0xFF3B30) : Accent(), 3);
                chip(T(L"Markiert", L"Flagged"), r->flag, Hex(0xFF9F0A), 2);
                // i18n-table: {de, en} pairs below are translated with T()
                const wchar_t* pr[4][2] = {{L"Keine Priorität", L"No Priority"}, {L"Niedrig", L"Low"}, {L"Mittel", L"Medium"}, {L"Hoch", L"High"}};
                chip(T(pr[r->prio][0], pr[r->prio][1]), r->prio > 0, Hex(0xFF3B30), 4);
            } else {
                D2D1_COLOR_F tc = doneNow ? p.sub : p.text;
                float px = tx;
                if (!pr.empty()) {
                    DrawText(dc, pr, Font(S(14), Weight::Bold), D2D1::RectF(px, rr.top + S(9), px + S(40), rr.top + S(31)), Hex(ColorOf(*r)), true);
                    px += MeasureText(pr, Font(S(14), Weight::Bold)).width;
                }
                DrawText(dc, r->title.empty() ? T(L"Neue Erinnerung", L"New Reminder") : r->title, Font(S(14)), D2D1::RectF(px, rr.top + S(9), rr.right - S(40), rr.top + S(31)), tc, true);
                std::wstring sub;
                if (r->due > 0) sub = DueText(*r);
                if (!r->notes.empty()) sub += (sub.empty() ? L"" : L"  \u00B7  ") + r->notes;
                if (!sub.empty())
                    DrawText(dc, sub, Font(S(12)), D2D1::RectF(tx, rr.top + S(31), rr.right - S(40), rr.top + S(49)), Overdue(*r) ? Hex(0xFF3B30) : p.sub, true);
            }
            if (r->flag) {
                float fx = rr.right - S(24), fy = rr.top + S(20);
                dc->DrawLine(D2D1::Point2F(fx - S(4), fy - S(7)), D2D1::Point2F(fx - S(4), fy + S(7)), Brush(dc, Hex(0xFF9F0A)), S(1.5f));
                dc->FillRectangle(D2D1::RectF(fx - S(4), fy - S(7), fx + S(5), fy), Brush(dc, Hex(0xFF9F0A)));
            }
            hits.push_back({rr, r->id, 0});
            dc->DrawLine(D2D1::Point2F(tx, rr.bottom), D2D1::Point2F(rr.right, rr.bottom), Brush(dc, p.sep), 1.0f);
            y += rowH + S(2);
        }
        if (!searching && sel != L"*done") {
            addRow = D2D1::RectF(b.left + S(14), y + S(4), b.right - S(14), y + S(40));
            DrawPlusGlyph(dc, D2D1::Point2F(addRow.left + S(22), (addRow.top + addRow.bottom) / 2), S(6), hot(addRow) ? Hex(selColor()) : p.faint, S(1.6f));
            DrawText(dc, T(L"Neue Erinnerung", L"New Reminder"), Font(S(14)), D2D1::RectF(addRow.left + S(44), addRow.top, addRow.right, addRow.bottom),
                     hot(addRow) ? Hex(selColor()) : p.faint, true);
            y += S(46);
        } else addRow = {};
        if (list.empty() && (searching || sel == L"*done"))
            DrawText(dc, searching ? T(L"Keine Treffer", L"No Results") : T(L"Keine erledigten Erinnerungen", L"No Completed Reminders"), Font(S(14), Weight::Regular, true),
                     D2D1::RectF(b.left, b.top + S(140), b.right, b.top + S(180)), p.sub);
        float total = y + scroll - b.top;
        scroll = std::clamp(scroll, 0.0f, std::max(0.0f, total - (b.bottom - b.top) + S(20)));
    }

    void dateMenu(const std::wstring& id, float px, float py) {
        auto set = [this, id](double due, bool hasTime) {
            if (Rem* r = FindRem(id)) { r->due = due; r->hasTime = hasTime; r->notified = false; r->modified = store::Now(); Save(); invalidate(); }
        };
        double today = StartOfDay(store::Now());
        std::vector<MenuItem> m;
        auto item = [&](const std::wstring& t, double due, bool hasTime) { MenuItem i; i.text = t; i.action = [set, due, hasTime] { set(due, hasTime); }; m.push_back(i); };
        item(T(L"Heute", L"Today"), today, false);
        item(T(L"Heute Abend (18:00)", L"This Evening (6 PM)"), today + 18 * 3600, true);
        item(T(L"Morgen", L"Tomorrow"), today + 86400, false);
        item(T(L"Morgen früh (9:00)", L"Tomorrow Morning (9 AM)"), today + 86400 + 9 * 3600, true);
        item(T(L"Nächstes Wochenende", L"Next Weekend"), [&] {
            SYSTEMTIME st = store::ToLocal(today);
            int add = (6 - st.wDayOfWeek + 7) % 7; if (add == 0) add = 7;
            return today + add * 86400.0;
        }(), false);
        item(T(L"Nächste Woche", L"Next Week"), today + 7 * 86400, false);
        MenuItem time; time.text = T(L"Uhrzeit", L"Time");
        Rem* r = FindRem(id);
        double base = (r && r->due > 0) ? StartOfDay(r->due) : today;
        for (int hh = 7; hh <= 22; ++hh) {
            for (int mm = 0; mm < 60; mm += 30) {
                MenuItem t;
                wchar_t buf[16];
                swprintf_s(buf, L"%02d:%02d", hh, mm);
                t.text = buf;
                double due = base + hh * 3600 + mm * 60;
                t.action = [set, due] { set(due, true); };
                time.sub.push_back(t);
            }
        }
        m.push_back(time);
        if (r && r->due > 0) {
            m.push_back(MenuItem::Sep());
            item(T(L"Datum entfernen", L"Remove Date"), 0, false);
        }
        popup(m, px, py);
    }

    void prioMenu(const std::wstring& id, float px, float py) {
        std::vector<MenuItem> m;
        // i18n-table: {de, en} pairs below are translated with T()
        const wchar_t* pr[4][2] = {{L"Keine", L"None"}, {L"Niedrig", L"Low"}, {L"Mittel", L"Medium"}, {L"Hoch", L"High"}};
        Rem* r = FindRem(id);
        for (int i = 0; i < 4; ++i) {
            MenuItem it; it.text = T(pr[i][0], pr[i][1]); it.checked = r && r->prio == i;
            it.action = [this, id, i] { if (Rem* x = FindRem(id)) { x->prio = i; x->modified = store::Now(); Save(); invalidate(); } };
            m.push_back(it);
        }
        popup(m, px, py);
    }

    void remMenu(const std::wstring& id, float px, float py) {
        std::vector<MenuItem> m;
        Rem* r = FindRem(id);
        if (!r) return;
        MenuItem fl; fl.text = r->flag ? T(L"Markierung entfernen", L"Unflag") : T(L"Markieren", L"Flag");
        fl.action = [this, id] { if (Rem* x = FindRem(id)) { x->flag = !x->flag; x->modified = store::Now(); Save(); invalidate(); } };
        m.push_back(fl);
        MenuItem mv; mv.text = T(L"Bewegen nach", L"Move to");
        for (auto& l : g_lists) {
            if (l.deleted) continue;
            MenuItem s; s.text = l.name; s.checked = l.id == r->list;
            std::wstring lid = l.id;
            s.action = [this, id, lid] { if (Rem* x = FindRem(id)) { x->list = lid; x->modified = store::Now(); Save(); invalidate(); } };
            mv.sub.push_back(s);
        }
        m.push_back(mv);
        m.push_back(MenuItem::Sep());
        MenuItem del; del.text = T(L"Löschen", L"Delete");
        del.action = [this, id] { deleteRem(id); invalidate(); };
        m.push_back(del);
        popup(m, px, py);
    }

    void listMenu(const std::wstring& id, float px, float py) {
        std::vector<MenuItem> m;
        MenuItem ren; ren.text = T(L"Umbenennen", L"Rename");
        ren.action = [this, id] { renameList = id; if (List* l = FindList(id)) listName.set(l->name); focus(&listName); listName.anchor = 0; invalidate(); };
        m.push_back(ren);
        MenuItem col; col.text = T(L"Farbe", L"Colour");
        // i18n-table: {de, en} pairs below are translated with T()
        const wchar_t* cn[8][2] = {{L"Rot", L"Red"}, {L"Orange", L"Orange"}, {L"Gelb", L"Yellow"}, {L"Grün", L"Green"}, {L"Blau", L"Blue"}, {L"Indigo", L"Indigo"}, {L"Lila", L"Purple"}, {L"Braun", L"Brown"}};
        for (int i = 0; i < 8; ++i) {
            MenuItem c; c.text = T(cn[i][0], cn[i][1]);
            List* l = FindList(id);
            c.checked = l && l->color == kColors[i];
            uint32_t cv = kColors[i];
            c.action = [this, id, cv] { if (List* x = FindList(id)) { x->color = cv; x->modified = store::Now(); Save(); invalidate(); } };
            col.sub.push_back(c);
        }
        m.push_back(col);
        if (id != L"default") {
            m.push_back(MenuItem::Sep());
            MenuItem del; del.text = T(L"Liste löschen", L"Delete List");
            del.action = [this, id] {
                double now = store::Now();
                for (auto& r : g_rems) if (r.list == id && !r.deleted) { r.deleted = now; r.modified = now; r.title.clear(); r.notes.clear(); }
                if (List* l = FindList(id)) { l->deleted = now; l->modified = now; }
                if (sel == id) sel = L"*today";
                Save();
                invalidate();
            };
            m.push_back(del);
        }
        popup(m, px, py);
    }

    void finishListName(bool keep) {
        std::wstring name = listName.text;
        while (!name.empty() && name.back() == L' ') name.pop_back();
        if (keep && !name.empty()) {
            if (namingList) {
                int used = 0;
                for (auto& l : g_lists) if (!l.deleted) ++used;
                List l{store::NewId(), name, kColors[(used + 3) % 8], store::Now(), 0};
                g_lists.push_back(l);
                sel = l.id;
            } else if (List* l = FindList(renameList)) { l->name = name; l->modified = store::Now(); }
            Save();
        }
        namingList = false;
        renameList.clear();
        if (focused == &listName) focus(nullptr);
    }

    void down(float px, float py, int button) override {
        if (PtIn(searchBox, px, py)) { commit(); focus(&search); return; }
        if ((namingList || !renameList.empty()) && PtIn(listNameBox, px, py)) { focus(&listName); return; }
        if (namingList || !renameList.empty()) finishListName(true);
        if (PtIn(addListBtn, px, py)) { namingList = true; listName.set(L""); focus(&listName); return; }
        for (auto& h : sideHits)
            if (PtIn(h.r, px, py)) {
                if (button == 1 && h.kind == 1) { listMenu(h.id, px, py); return; }
                commit();
                selectRem(L"", false);
                sel = h.id;
                search.text.clear();
                scroll = 0;
                return;
            }
        if (PtIn(showDoneBtn, px, py)) { showDone = !showDone; return; }
        if (PtIn(addRow, px, py)) { newRem(); return; }
        if (remSel.size() && PtIn(titleBox, px, py)) { focus(&title); return; }
        if (remSel.size() && PtIn(notesBox, px, py)) { focus(&notes); return; }
        for (auto& h : hits) {
            if (!PtIn(h.r, px, py)) continue;
            if (h.kind == 1) { toggleDone(h.id); return; }
            if (h.kind == 2) { if (Rem* r = FindRem(h.id)) { r->flag = !r->flag; r->modified = store::Now(); Save(); } return; }
            if (h.kind == 3) { dateMenu(h.id, px, py); return; }
            if (h.kind == 4) { prioMenu(h.id, px, py); return; }
            if (h.kind == 0) {
                if (h.id != remSel) selectRem(h.id, button == 0);
                if (button == 1) remMenu(h.id, px, py);
                return;
            }
        }
        // empty space: leave editing, or start a new reminder below the last one
        if (PtIn(body(), px, py)) {
            if (!remSel.empty()) { selectRem(L"", false); return; }
            if (sel != L"*done" && search.text.empty() && clicks >= 2) newRem();
        }
    }

    void wheel(float delta) override { if (PtIn(body(), mx, my)) scroll = std::max(0.0f, scroll - delta * S(60)); }

    bool keyDown(UINT vk) override {
        bool ctrl = GetKeyState(VK_CONTROL) < 0;
        if (ctrl && vk == 'N') { newRem(); return true; }
        if (ctrl && vk == 'F') { commit(); focus(&search); return true; }
        if (focused == &listName) {
            if (vk == VK_RETURN) { finishListName(true); return true; }
            if (vk == VK_ESCAPE) { finishListName(false); return true; }
            return false;
        }
        if (focused == &search) {
            if (vk == VK_ESCAPE) { search.text.clear(); focus(nullptr); return true; }
            return false;
        }
        if (focused == &title || focused == &notes) {
            if (vk == VK_RETURN) {
                // Return makes the next reminder, like on the Mac (an empty one ends the input)
                if (focused == &title && title.text.empty()) { selectRem(L"", false); return true; }
                if (focused == &title) applyQuickDate();
                commit();
                if (focused == &notes) { selectRem(L"", false); return true; }
                newRem();
                return true;
            }
            if (vk == VK_TAB) { focus(focused == &title ? &notes : &title); return true; }
            if (vk == VK_ESCAPE) { selectRem(L"", false); return true; }
            return false;
        }
        if (!remSel.empty()) {
            if (vk == VK_DELETE || vk == VK_BACK) { deleteRem(remSel); return true; }
            if (vk == VK_RETURN) { focus(&title); return true; }
            if (vk == VK_SPACE) { toggleDone(remSel); return true; }
        }
        return false;
    }
};

static void RefreshApp() { if (g_app) g_app->invalidate(); }
static void AppReloaded() { if (g_app && g_app->isOpen()) g_app->reloaded(); }

void Open(const std::wstring& arg) {
    if (!g_app) g_app = new RemindersApp();
    g_app->openApp();
    if (!arg.empty()) {
        Load();
        if (Rem* r = FindRem(arg)) {
            g_app->sel = r->list;
            g_app->search.text.clear();
            g_app->selectRem(arg, false);
        }
    }
}
bool IsOpen() { return g_app && g_app->isOpen(); }
void Close() { if (g_app) g_app->closeApp(); }
HWND Window() { return g_app ? g_app->hwnd : nullptr; }

void TestCmd(const std::wstring& cmd) {
    if (!g_app) g_app = new RemindersApp();
    std::wistringstream ws(cmd);
    std::wstring op;
    ws >> op;
    std::wstring rest;
    std::getline(ws, rest);
    if (!rest.empty() && rest[0] == L' ') rest.erase(0, 1);
    if (op == L"demo") {
        Load();
        double now = store::Now(), today = StartOfDay(now);
        g_lists.push_back(List{L"shop", T(L"Einkaufen", L"Shopping"), 0x34C759, now, 0});
        g_lists.push_back(List{L"work", T(L"Arbeit", L"Work"), 0xFF9F0A, now, 0});
        auto add = [&](const std::wstring& list, const std::wstring& t, double due, bool hasTime, bool flag, int prio, const std::wstring& notes = L"") {
            Rem r;
            r.id = store::NewId(); r.list = list; r.title = t; r.due = due; r.hasTime = hasTime; r.flag = flag; r.prio = prio; r.notes = notes;
            r.created = r.modified = now - (double)(g_rems.size()) * 60; r.notified = true;
            g_rems.push_back(r);
            return r.id;
        };
        add(L"default", T(L"Mama anrufen", L"Call mum"), today + 18 * 3600, true, false, 0);
        add(L"default", T(L"Paket abholen", L"Pick up parcel"), today - 86400, false, true, 2, T(L"Post am Bahnhof", L"Post office at the station"));
        add(L"shop", T(L"Milch", L"Milk"), 0, false, false, 0);
        add(L"shop", T(L"Kaffeebohnen", L"Coffee beans"), today, false, false, 0);
        add(L"work", T(L"QuasarOS 3.0 testen", L"Test QuasarOS 3.0"), today + 86400 + 9 * 3600, true, true, 3);
        add(L"work", T(L"Release-Notes schreiben", L"Write release notes"), today + 2 * 86400, false, false, 1);
        Rem* d = FindRem(add(L"default", T(L"Zahnarzt Termin machen", L"Book dentist"), 0, false, false, 0));
        d->done = now - 3600;
        g_app->openApp();
        g_app->sel = L"*today";
    } else if (op == L"quicktitle") {   // a new reminder typed with Return, as in the app
        g_app->openApp();
        g_app->newRem();
        g_app->title.set(rest);
        g_app->keyDown(VK_RETURN);
        for (auto& r : g_rems)
            if (r.id == g_app->remSel || (!r.deleted && r.due > 0 && r.title.size() && rest.find(r.title) == 0 && store::Now() - r.created < 5))
                Log(L"reminders quicktitle: \"%s\" due %s", r.title.c_str(), DueText(r).c_str());
    } else if (op == L"list") {
        g_app->openApp();
        g_app->sel = rest;
    } else if (op == L"select") {
        g_app->openApp();
        auto rows = g_app->rows();
        int i = _wtoi(rest.c_str());
        if (i >= 0 && i < (int)rows.size()) g_app->selectRem(rows[i]->id, true);
    } else if (op == L"notify") {
        // the next due reminder, as notification now
        Load();
        for (auto& r : g_rems) if (!r.done && !r.deleted && r.due > 0) {
            IslandNotify(T(L"Erinnerungen", L"Reminders"), r.title, DueText(r), L"quasaros:reminders");
            break;
        }
    }
    g_app->invalidate();
}

} // namespace q::reminders
