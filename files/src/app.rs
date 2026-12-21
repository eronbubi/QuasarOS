// The file manager window: Windows Explorer structure (address bar, command bar, navigation
// pane, details list, status bar) in macOS Finder colours, with macOS-style icons.
use crate::edit::TextEdit;
use crate::fsys::{self, Drive, Item, Loc};
use crate::i18n::{self, f1, f2, tr, T};
use crate::gfx::*;
use crate::icons::{self, Glyph, IconCache};
use crate::menu::{self, MItem};
use crate::ops;
use crate::quicklook::{QlHot, QuickLook};
use crate::scroll::Scroller;
use crate::tags;
use crate::theme::*;
use std::collections::HashMap;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::mpsc::{channel, Receiver, Sender};
use std::sync::Arc;
use windows::core::*;
use windows::Win32::Foundation::*;
use windows::Win32::Graphics::Gdi::InvalidateRect;
use windows::Win32::Storage::FileSystem::*;
use windows::Win32::System::Threading::*;
use windows::Win32::UI::Input::KeyboardAndMouse::*;
use windows::Win32::UI::Shell::*;
use windows::Win32::UI::WindowsAndMessaging::*;

pub const WM_DATA: u32 = WM_APP + 1;
pub const WM_DIRCHANGED: u32 = WM_APP + 2;
pub const T_ANIM: usize = 1;
pub const T_CARET: usize = 2;
pub const T_RELOAD: usize = 3;
pub const T_SETTINGS: usize = 4;
pub const T_TYPE: usize = 5;
pub const T_SLOW: usize = 7;
pub const T_TIP: usize = 8;
pub const T_RENDER: usize = 40;

/// A refresh waits this long for more change notifications, but never longer than RELOAD_MAX
/// after the first one (continuous writes must not starve it).
const RELOAD_WAIT_MS: u64 = 150;
const RELOAD_MAX_MS: u64 = 1000;

// Layout in design pixels
const SIDE_W: f32 = 212.0;
const TOP_H: f32 = 52.0;
const CMD_H: f32 = 42.0;
const HEAD_H: f32 = 28.0;
const ROW_H: f32 = 26.0;
const STATUS_H: f32 = 28.0;
const TILE_W: f32 = 108.0;
const TILE_H: f32 = 116.0;

enum Data {
    Listed { gen: u64, res: std::result::Result<Vec<Item>, String>, free: Option<u64> },
    Found { gen: u64, items: Vec<Item>, done: bool },
    Pc { gen: u64, drives: Vec<Drive> },
    Drives { drives: Vec<Drive> },
    PathChecked { token: u64, path: String, dir: bool, exists: bool },
}

#[derive(Clone, Copy, PartialEq, Eq)]
pub enum Sort {
    Name,
    Date,
    Type,
    Size,
    Added,
}

impl Sort {
    fn code(self) -> u8 {
        match self {
            Sort::Name => 0,
            Sort::Date => 1,
            Sort::Type => 2,
            Sort::Size => 3,
            Sort::Added => 4,
        }
    }
    fn from_code(c: u8) -> Option<Sort> {
        Some(match c {
            0 => Sort::Name,
            1 => Sort::Date,
            2 => Sort::Type,
            3 => Sort::Size,
            4 => Sort::Added,
            _ => return None,
        })
    }
}

/// Sort order per folder, like Finder: every folder keeps its own. Downloads starts with the newest
/// first (Date Added). Saved as files-sort.txt next to settings.ini, one "<code> <asc> <path>" per line.
fn sort_file() -> Option<std::path::PathBuf> {
    Some(crate::theme::quasar_settings_path()?.with_file_name("files-sort.txt"))
}

fn load_sorts() -> HashMap<String, (Sort, bool)> {
    let mut m = HashMap::new();
    if let Some(text) = sort_file().and_then(|p| std::fs::read_to_string(p).ok()) {
        for line in text.lines() {
            let mut it = line.splitn(3, ' ');
            if let (Some(c), Some(a), Some(path)) = (it.next(), it.next(), it.next()) {
                if let (Ok(c), Some(path)) = (c.parse::<u8>(), Some(path.to_lowercase())) {
                    if let Some(s) = Sort::from_code(c) {
                        m.insert(path, (s, a == "1"));
                    }
                }
            }
        }
    }
    m
}

fn save_sorts(m: &HashMap<String, (Sort, bool)>) {
    if let Some(p) = sort_file() {
        let mut lines: Vec<String> = m.iter().map(|(path, (s, a))| format!("{} {} {}", s.code(), if *a { 1 } else { 0 }, path)).collect();
        lines.sort();
        if lines.len() > 500 {
            lines.truncate(500);
        }
        let _ = std::fs::write(p, lines.join("\n") + "\n");
    }
}

#[derive(Clone, Copy, PartialEq, Eq)]
pub enum Mode {
    List,
    Icons,
}

#[derive(Clone, Copy, PartialEq, Eq)]
enum Focus {
    Content,
    Path,
    Search,
    Rename,
}

#[derive(Clone, Copy, PartialEq, Debug)]
pub enum Hot {
    None,
    Light(u8),
    Back,
    Fwd,
    Up,
    Refresh,
    Path,
    Crumb(usize),
    Search,
    SearchClear,
    Cmd(u8),
    Side(usize),
    Head(u8),
    Row(usize),
    Empty,
    Scroll,
    Pc(usize),
}

#[derive(Clone)]
enum SideKind {
    Header,
    Place(String, Glyph),
    Pc,
    Drive(String, bool),
    Trash,
    Tag(usize),
    Recent,
}

#[derive(Clone)]
struct Side {
    label: String,
    kind: SideKind,
}

#[derive(Clone)]
enum PcTile {
    Folder(String, String, Glyph),
    Drive(Drive),
}

/// Stops the folder watcher thread. The thread waits on its own duplicate of the event, so each
/// side closes only its own handle.
struct Watcher {
    stop: HANDLE,
}

impl Drop for Watcher {
    fn drop(&mut self) {
        unsafe {
            let _ = SetEvent(self.stop);
            let _ = CloseHandle(self.stop);
        }
    }
}

pub struct App {
    pub hwnd: HWND,
    pub gfx: Gfx,
    pub theme: Theme,
    pub w: f32,
    pub h: f32,
    active: bool,
    loc: Loc,
    back: Vec<Loc>,
    fwd: Vec<Loc>,
    items: Vec<Item>,
    view: Vec<usize>,
    sel: Vec<bool>,
    anchor: Option<usize>,
    cursor: Option<usize>,
    sort: Sort,
    /// Sort order per folder (lower-case path), see load_sorts.
    sorts: HashMap<String, (Sort, bool)>,
    downloads: String,
    asc: bool,
    mode: Mode,
    scroll: f32,
    /// content scrolling (smooth, inertia, rubber band); `scroll` is the shown offset
    sc: Scroller,
    side_sc: Scroller,
    side_scroll: f32,
    gen: u64,
    loading: bool,
    error: Option<String>,
    tx: Sender<Data>,
    rx: Receiver<Data>,
    search_stop: Arc<AtomicBool>,
    watcher: Option<Watcher>,
    side: Vec<Side>,
    pc: Vec<PcTile>,
    pc_rects: Vec<Rect>,
    pc_sel: Option<usize>,
    crumbs: Vec<(String, Loc)>,
    crumb_rects: Vec<Rect>,
    hot: Hot,
    focus: Focus,
    path_edit: TextEdit,
    search: TextEdit,
    rename: TextEdit,
    rename_path: String,
    rename_tag: Option<usize>, // a colour tag renamed in the sidebar (rename_path is then empty)
    caret_on: bool,
    icons: IconCache,
    types: HashMap<String, String>,
    assoc: HashMap<String, bool>,
    glyphs: HashMap<String, Glyph>,
    hide_ext: bool,
    show_hidden: bool,
    press: Option<(f32, f32, Hot, bool)>, // x, y, what, row was already selected
    marquee: Option<(f32, f32, f32, f32)>,
    marquee_base: Vec<bool>,
    drop_row: Option<usize>,
    drop_active: bool,
    pending_select: Option<String>,
    pending_rename: bool,
    typed: String,
    openwith: Vec<(String, String)>,
    free: Option<u64>,
    settings_stamp: Option<std::time::SystemTime>,
    side_menu_target: Option<usize>,
    /// Window closed while operations run: hidden until they end.
    pub closing: bool,
    /// Path of the item under the last mouse press (rows can move while the button is down).
    press_path: Option<String>,
    /// Item that the slow second click will rename.
    slow_click: Option<String>,
    /// Drives from the last background scan (sidebar, breadcrumb names).
    drives: Vec<Drive>,
    /// Sort keys (UTF-16 names) parallel to `items`.
    keys: Vec<HSTRING>,
    /// First pending change notification (refresh debounce).
    reload_first: Option<std::time::Instant>,
    pending_tries: u8,
    path_token: u64,
    /// Text widths (design px) of the labelled command buttons New, Sort, View.
    label_w: [f32; 3],
    /// Tooltip: element under the mouse and whether its tip is showing.
    tip: Option<(Hot, bool)>,
    /// Quick Look panel (Space)
    ql: Option<Box<QuickLook>>,
    ql_pending: bool,
    /// the WM_CHAR of a Space that toggled Quick Look is not type-ahead
    eat_space: bool,
    /// headless render (`--render`)
    render: Option<Render>,
}

/// State of a headless `--render` run.
pub struct Render {
    out: String,
    acts: Vec<String>,
    step: usize,
    started: std::time::Instant,
    wait_until: Option<std::time::Instant>,
    phase: u8,
}

type Marks = (Option<String>, Option<String>);

fn post(hwnd: isize, msg: u32) {
    unsafe {
        let _ = PostMessageW(HWND(hwnd as *mut _), msg, WPARAM(0), LPARAM(0));
    }
}

fn down(vk: VIRTUAL_KEY) -> bool {
    unsafe { GetKeyState(vk.0 as i32) < 0 }
}

impl App {
    pub fn new(hwnd: HWND, scale: f32, start: Loc) -> App {
        let (tx, rx) = channel();
        let theme = Theme::load();
        let mut glyphs = HashMap::new();
        let known = [
            (FOLDERID_Desktop, Glyph::Desktop),
            (FOLDERID_Downloads, Glyph::Downloads),
            (FOLDERID_Documents, Glyph::Documents),
            (FOLDERID_Pictures, Glyph::Pictures),
            (FOLDERID_Music, Glyph::Music),
            (FOLDERID_Videos, Glyph::Videos),
            (FOLDERID_Profile, Glyph::Home),
            (FOLDERID_ProgramFiles, Glyph::Apps),
        ];
        for (id, gl) in known.iter() {
            if let Some(p) = fsys::known_folder(id) {
                glyphs.insert(p.to_lowercase(), *gl);
            }
        }
        let mut app = App {
            hwnd,
            gfx: Gfx::new(scale),
            theme,
            w: 1.0,
            h: 1.0,
            active: true,
            loc: Loc::Pc,
            back: Vec::new(),
            fwd: Vec::new(),
            items: Vec::new(),
            view: Vec::new(),
            sel: Vec::new(),
            anchor: None,
            cursor: None,
            sort: Sort::Name,
            sorts: load_sorts(),
            downloads: fsys::known_folder(&FOLDERID_Downloads).map(|p| p.to_lowercase()).unwrap_or_default(),
            asc: true,
            mode: Mode::List,
            scroll: 0.0,
            sc: Scroller::default(),
            side_sc: Scroller::default(),
            side_scroll: 0.0,
            gen: 0,
            loading: false,
            error: None,
            tx,
            rx,
            search_stop: Arc::new(AtomicBool::new(false)),
            watcher: None,
            side: Vec::new(),
            pc: Vec::new(),
            pc_rects: Vec::new(),
            pc_sel: None,
            crumbs: Vec::new(),
            crumb_rects: Vec::new(),
            hot: Hot::None,
            focus: Focus::Content,
            path_edit: TextEdit::default(),
            search: TextEdit::default(),
            rename: TextEdit::default(),
            rename_path: String::new(),
            rename_tag: None,
            caret_on: true,
            icons: IconCache::new(hwnd),
            types: HashMap::new(),
            assoc: HashMap::new(),
            glyphs,
            hide_ext: fsys::explorer_flag("HideFileExt").unwrap_or(1) != 0,
            show_hidden: fsys::explorer_flag("Hidden").unwrap_or(2) == 1,
            press: None,
            marquee: None,
            marquee_base: Vec::new(),
            drop_row: None,
            drop_active: false,
            pending_select: None,
            pending_rename: false,
            typed: String::new(),
            openwith: Vec::new(),
            free: None,
            settings_stamp: None,
            side_menu_target: None,
            closing: false,
            press_path: None,
            slow_click: None,
            drives: Vec::new(),
            keys: Vec::new(),
            reload_first: None,
            pending_tries: 0,
            path_token: 0,
            label_w: [40.0, 60.0, 60.0],
            tip: None,
            ql: None,
            ql_pending: false,
            eat_space: false,
            render: None,
        };
        i18n::set_lang(i18n::from_settings());
        app.update_label_widths();
        if let Some(m) = crate::theme::quasar_setting("filesMode") {
            app.mode = if m == 1 { Mode::Icons } else { Mode::List };
        }
        if std::env::args().any(|a| a == "--icons") {
            app.mode = Mode::Icons;
        }
        if std::env::args().any(|a| a == "--list") {
            app.mode = Mode::List;
        }
        crate::theme::dlog("side");
        app.build_side();
        app.scan_drives();
        crate::theme::dlog("go");
        app.go(start, true);
        crate::theme::dlog("new done");
        unsafe {
            SetTimer(hwnd, T_SETTINGS, 2000, None);
        }
        app
    }

    pub fn s(&self, v: f32) -> f32 {
        v * self.gfx.scale
    }

    fn inv(&self) {
        unsafe {
            let _ = InvalidateRect(self.hwnd, None, false);
        }
    }

    // ---- Sidebar ------------------------------------------------------------------
    fn build_side(&mut self) {
        let mut v = vec![Side { label: tr(T::Favorites).into(), kind: SideKind::Header }];
        v.push(Side { label: tr(T::Recents).into(), kind: SideKind::Recent });
        let favs = [
            (FOLDERID_Desktop, tr(T::Desktop), Glyph::Desktop),
            (FOLDERID_Downloads, tr(T::Downloads), Glyph::Downloads),
            (FOLDERID_Documents, tr(T::Documents), Glyph::Documents),
            (FOLDERID_Pictures, tr(T::Pictures), Glyph::Pictures),
            (FOLDERID_Music, tr(T::Music), Glyph::Music),
            (FOLDERID_Videos, tr(T::Movies), Glyph::Videos),
        ];
        for (id, name, gl) in favs.iter() {
            if let Some(p) = fsys::known_folder(id) {
                v.push(Side { label: (*name).into(), kind: SideKind::Place(p, *gl) });
            }
        }
        if let Some(p) = fsys::known_folder(&FOLDERID_Profile) {
            v.push(Side { label: fsys::leaf(&p), kind: SideKind::Place(p, Glyph::Home) });
        }
        v.push(Side { label: tr(T::Locations).into(), kind: SideKind::Header });
        v.push(Side { label: tr(T::ThisPc).into(), kind: SideKind::Pc });
        for d in &self.drives {
            v.push(Side { label: d.name.clone(), kind: SideKind::Drive(d.root.clone(), d.removable) });
        }
        v.push(Side { label: tr(T::Trash).into(), kind: SideKind::Trash });
        v.push(Side { label: tr(T::Tags).into(), kind: SideKind::Header });
        for i in 0..TAG_NAMES.len() {
            v.push(Side { label: tag_name(i), kind: SideKind::Tag(i) });
        }
        self.side = v;
    }

    /// Reads the drive list on a background thread (names and free space of removable, optical
    /// and network drives can take seconds).
    fn scan_drives(&self) {
        let tx = self.tx.clone();
        let hw = self.hwnd.0 as isize;
        std::thread::spawn(move || {
            let drives = fsys::drives();
            let _ = tx.send(Data::Drives { drives });
            post(hw, WM_DATA);
        });
    }

    /// Display name of a drive root from the cached drive list, without touching the drive.
    fn root_label(&self, root: &str) -> String {
        if let Some(d) = self.drives.iter().find(|d| d.root.eq_ignore_ascii_case(root)) {
            return d.name.clone();
        }
        let t = root.trim_end_matches('\\');
        if t.starts_with("\\\\") {
            return fsys::leaf(t);
        }
        t.to_string()
    }

    fn side_rows(&self) -> Vec<(Rect, usize)> {
        let mut out = Vec::new();
        let mut y = self.s(TOP_H + 4.0) - self.side_scroll;
        for (i, sd) in self.side.iter().enumerate() {
            let h = if matches!(sd.kind, SideKind::Header) { self.s(if i == 0 { 22.0 } else { 34.0 }) } else { self.s(28.0) };
            out.push((ltrb(self.s(10.0), y, self.s(SIDE_W - 10.0), y + h), i));
            y += h;
        }
        out
    }

    fn side_target(&self, i: usize) -> Option<Loc> {
        match &self.side.get(i)?.kind {
            SideKind::Place(p, _) => Some(Loc::Dir(p.clone())),
            SideKind::Pc => Some(Loc::Pc),
            SideKind::Drive(r, _) => Some(Loc::Dir(r.clone())),
            SideKind::Tag(i) => Some(Loc::Tag(*i as u8)),
            SideKind::Recent => Some(Loc::Recent),
            _ => None,
        }
    }

    // ---- Navigation ---------------------------------------------------------------
    pub fn go(&mut self, loc: Loc, record: bool) {
        self.commit_rename();
        if record && self.gen > 0 && loc != self.loc {
            self.back.push(self.loc.clone());
            self.fwd.clear();
        }
        self.search_stop.store(true, Ordering::Relaxed);
        self.ql_close();
        let was_recent = matches!(self.loc, Loc::Recent);
        self.loc = loc;
        if let Loc::Dir(path) = &self.loc {
            let key = path.trim_end_matches('\\').to_lowercase();
            let (s, a) = match self.sorts.get(&key) {
                Some(v) => *v,
                None if !self.downloads.is_empty() && key == self.downloads => (Sort::Added, false),
                None => (Sort::Name, true),
            };
            self.sort = s;
            self.asc = a;
        }
        if matches!(self.loc, Loc::Recent) {
            // newest first, like Finder's Recents ("Date Added" is the time last opened here)
            self.sort = Sort::Added;
            self.asc = false;
        } else if was_recent && !matches!(self.loc, Loc::Dir(_)) {
            // Tags and search results do not keep the Recents order
            self.sort = Sort::Name;
            self.asc = true;
        }
        self.gen += 1;
        self.loading = true;
        self.error = None;
        self.set_scroll(0.0);
        self.pc_sel = None;
        // Nothing of the old folder stays selectable while the new one loads.
        self.items.clear();
        self.keys.clear();
        self.view.clear();
        self.sel.clear();
        self.cursor = None;
        self.anchor = None;
        self.press = None;
        self.press_path = None;
        self.marquee = None;
        self.drop_row = None;
        self.free = None;
        self.reload_first = None;
        self.path_token += 1;
        self.typed.clear();
        self.kill_slow_click();
        unsafe {
            let _ = KillTimer(self.hwnd, T_RELOAD);
        }
        self.focus = if matches!(self.loc, Loc::Search { .. }) { Focus::Search } else { Focus::Content };
        if !matches!(self.loc, Loc::Search { .. }) {
            self.search.set("");
        }
        self.build_crumbs();
        self.start_load(false);
        self.update_title();
        self.inv();
    }

    fn start_load(&mut self, keep: bool) {
        let gen = self.gen;
        let tx = self.tx.clone();
        let hw = self.hwnd.0 as isize;
        let hidden = self.show_hidden;
        if !keep {
            self.watcher = None;
        }
        match self.loc.clone() {
            Loc::Dir(d) => {
                std::thread::spawn(move || {
                    let res = fsys::list_dir(&d, hidden);
                    let free = fsys::free_space(&d);
                    let _ = tx.send(Data::Listed { gen, res, free });
                    post(hw, WM_DATA);
                });
                if !keep {
                    if let Loc::Dir(d) = &self.loc {
                        self.watch(d.clone());
                    }
                }
            }
            Loc::Pc => {
                std::thread::spawn(move || {
                    let drives = fsys::drives();
                    let _ = tx.send(Data::Pc { gen, drives });
                    post(hw, WM_DATA);
                });
            }
            Loc::Recent => {
                self.items.clear();
                self.keys.clear();
                self.sel.clear();
                self.view.clear();
                std::thread::spawn(move || {
                    unsafe {
                        let _ = windows::Win32::System::Com::CoInitializeEx(None, windows::Win32::System::Com::COINIT_APARTMENTTHREADED);
                    }
                    // the newest come first, in batches, so the list fills while older links resolve
                    fsys::recent_files_each(150, |items| {
                        let _ = tx.send(Data::Found { gen, items, done: false });
                        post(hw, WM_DATA);
                    });
                    unsafe {
                        windows::Win32::System::Com::CoUninitialize();
                    }
                    let _ = tx.send(Data::Found { gen, items: Vec::new(), done: true });
                    post(hw, WM_DATA);
                });
            }
            Loc::Tag(c) => {
                self.items.clear();
                self.keys.clear();
                self.sel.clear();
                self.view.clear();
                std::thread::spawn(move || {
                    let items: Vec<Item> = tags::tagged(c as usize).iter().filter_map(|p| fsys::item_for(p)).collect();
                    let _ = tx.send(Data::Found { gen, items, done: false });
                    let _ = tx.send(Data::Found { gen, items: Vec::new(), done: true });
                    post(hw, WM_DATA);
                });
            }
            Loc::Search { root, query } => {
                let stop = Arc::new(AtomicBool::new(false));
                self.search_stop = stop.clone();
                self.items.clear();
                self.keys.clear();
                self.sel.clear();
                self.view.clear();
                std::thread::spawn(move || {
                    let tx2 = tx.clone();
                    fsys::search(&root, &query, hidden, stop, |batch| {
                        let ok = tx2.send(Data::Found { gen, items: batch, done: false }).is_ok();
                        post(hw, WM_DATA);
                        ok
                    });
                    let _ = tx.send(Data::Found { gen, items: Vec::new(), done: true });
                    post(hw, WM_DATA);
                });
            }
        }
    }

    fn watch(&mut self, dir: String) {
        unsafe {
            let Ok(stop) = CreateEventW(None, true, false, None) else { return };
            let mut mine = HANDLE::default();
            let me = GetCurrentProcess();
            if DuplicateHandle(me, stop, me, &mut mine, 0, false, DUPLICATE_SAME_ACCESS).is_err() {
                let _ = CloseHandle(stop);
                return;
            }
            let hw = self.hwnd.0 as isize;
            let gen = self.gen;
            let stop_raw = mine.0 as isize;
            std::thread::spawn(move || {
                // This thread owns its duplicate of the stop event and closes only that one.
                let stop = HANDLE(stop_raw as *mut _);
                let filter = FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_ATTRIBUTES;
                if let Ok(ch) = FindFirstChangeNotificationW(&HSTRING::from(dir.as_str()), false, filter) {
                    loop {
                        let r = WaitForMultipleObjects(&[ch, stop], false, INFINITE);
                        if r.0 != 0 {
                            break;
                        }
                        let _ = PostMessageW(HWND(hw as *mut _), WM_DIRCHANGED, WPARAM(gen as usize), LPARAM(0));
                        if FindNextChangeNotification(ch).is_err() {
                            break;
                        }
                    }
                    let _ = FindCloseChangeNotification(ch);
                }
                let _ = CloseHandle(stop);
            });
            self.watcher = Some(Watcher { stop });
        }
    }

    pub fn dir_changed(&mut self, gen: u64) {
        if gen != self.gen {
            return;
        }
        // Debounce, but with a deadline: a folder that changes all the time still refreshes.
        let now = std::time::Instant::now();
        let first = *self.reload_first.get_or_insert(now);
        let left = RELOAD_MAX_MS.saturating_sub(now.duration_since(first).as_millis() as u64);
        if left == 0 {
            self.reload();
            return;
        }
        unsafe {
            SetTimer(self.hwnd, T_RELOAD, RELOAD_WAIT_MS.min(left) as u32, None);
        }
    }

    pub fn reload(&mut self) {
        unsafe {
            let _ = KillTimer(self.hwnd, T_RELOAD);
        }
        self.reload_first = None;
        if matches!(self.loc, Loc::Dir(_)) {
            self.start_load(true);
        }
    }

    fn refresh(&mut self) {
        let keep = self.scroll;
        self.reload();
        if matches!(self.loc, Loc::Pc) {
            self.start_load(false);
        }
        self.scan_drives();
        self.set_scroll(keep);
    }

    fn build_crumbs(&mut self) {
        let mut c = vec![(tr(T::ThisPc).to_string(), Loc::Pc)];
        match &self.loc {
            Loc::Dir(d) => {
                let mut parts: Vec<String> = Vec::new();
                let mut cur = Some(d.clone());
                while let Some(p) = cur {
                    parts.push(p.clone());
                    cur = fsys::parent(&p);
                }
                parts.reverse();
                for (i, p) in parts.iter().enumerate() {
                    let label = if i == 0 { self.root_label(p) } else { fsys::leaf(p) };
                    c.push((label, Loc::Dir(p.clone())));
                }
            }
            Loc::Search { root, query } => {
                c.push((f2(T::SearchIn, query, &fsys::leaf(root)), self.loc.clone()));
            }
            Loc::Tag(t) => {
                c.push((tag_name(*t as usize), self.loc.clone()));
            }
            Loc::Recent => {
                c.push((tr(T::Recents).to_string(), self.loc.clone()));
            }
            Loc::Pc => {}
        }
        self.crumbs = c;
    }

    fn update_title(&self) {
        let t = match &self.loc {
            Loc::Pc => tr(T::ThisPc).to_string(),
            Loc::Dir(d) => {
                if fsys::parent(d).is_none() {
                    self.root_label(d)
                } else {
                    fsys::leaf(d)
                }
            }
            Loc::Search { query, .. } => f1(T::SearchTitle, query),
            Loc::Tag(t) => tag_name(*t as usize),
            Loc::Recent => tr(T::Recents).to_string(),
        };
        unsafe {
            let _ = SetWindowTextW(self.hwnd, &HSTRING::from(t));
        }
    }

    fn go_back(&mut self) {
        if let Some(l) = self.back.pop() {
            self.fwd.push(self.loc.clone());
            self.go(l, false);
        }
    }
    fn go_fwd(&mut self) {
        if let Some(l) = self.fwd.pop() {
            self.back.push(self.loc.clone());
            self.go(l, false);
        }
    }
    fn go_up(&mut self) {
        match &self.loc {
            Loc::Dir(d) => {
                let child = d.clone();
                let target = fsys::parent(d).map(Loc::Dir).unwrap_or(Loc::Pc);
                self.go(target, true);
                self.pending_select = Some(child);
            }
            Loc::Search { root, .. } => {
                let r = root.clone();
                self.go(Loc::Dir(r), true);
            }
            Loc::Pc | Loc::Tag(_) | Loc::Recent => {}
        }
    }

    // ---- Data from worker threads ---------------------------------------------------
    pub fn on_data(&mut self) {
        while let Ok(d) = self.rx.try_recv() {
            match d {
                Data::Listed { gen, res, free } => {
                    if gen != self.gen {
                        continue;
                    }
                    self.loading = false;
                    self.free = free;
                    let marks = self.marks();
                    match res {
                        Ok(items) => {
                            let keep: std::collections::HashSet<String> = self.selected_paths().iter().map(|p| p.to_lowercase()).collect();
                            self.items = items;
                            self.sel = self.items.iter().map(|it| !keep.is_empty() && keep.contains(&it.path.to_lowercase())).collect();
                            self.error = None;
                        }
                        Err(e) => {
                            self.items.clear();
                            self.sel.clear();
                            self.error = Some(e);
                        }
                    }
                    self.keys = self.items.iter().map(|it| HSTRING::from(it.name.as_str())).collect();
                    self.view.clear();
                    self.rebuild_view_keep(marks);
                    self.apply_pending();
                }
                Data::Found { gen, items, done } => {
                    if gen != self.gen {
                        continue;
                    }
                    if done {
                        self.loading = false;
                    }
                    let n = items.len();
                    self.keys.extend(items.iter().map(|it| HSTRING::from(it.name.as_str())));
                    self.items.extend(items);
                    self.sel.extend(std::iter::repeat(false).take(n));
                    self.rebuild_view();
                }
                Data::Drives { drives } => {
                    self.drives = drives;
                    self.build_side();
                    self.build_crumbs();
                    self.update_title();
                }
                Data::PathChecked { token, path, dir, exists } => {
                    if token != self.path_token {
                        continue;
                    }
                    if dir {
                        let d = if path.len() == 2 && path.ends_with(':') { format!("{path}\\") } else { path };
                        self.go(Loc::Dir(d), true);
                    } else {
                        // files, shell: paths and URLs
                        let _ = exists;
                        let hwnd = self.hwnd;
                        crate::defer(move || ops::open(hwnd, &path));
                    }
                }
                Data::Pc { gen, drives } => {
                    self.drives = drives.clone();
                    self.build_side();
                    if gen != self.gen {
                        continue;
                    }
                    self.loading = false;
                    let mut tiles = Vec::new();
                    for (id, name, gl) in [
                        (FOLDERID_Desktop, tr(T::Desktop), Glyph::Desktop),
                        (FOLDERID_Documents, tr(T::Documents), Glyph::Documents),
                        (FOLDERID_Downloads, tr(T::Downloads), Glyph::Downloads),
                        (FOLDERID_Pictures, tr(T::Pictures), Glyph::Pictures),
                        (FOLDERID_Music, tr(T::Music), Glyph::Music),
                        (FOLDERID_Videos, tr(T::Movies), Glyph::Videos),
                    ] {
                        if let Some(p) = fsys::known_folder(&id) {
                            tiles.push(PcTile::Folder(name.into(), p, gl));
                        }
                    }
                    for d in drives {
                        tiles.push(PcTile::Drive(d));
                    }
                    self.pc = tiles;
                    self.items.clear();
                    self.keys.clear();
                    self.sel.clear();
                    self.view.clear();
                }
            }
        }
        self.inv();
    }

    fn apply_pending(&mut self) {
        if let Some(p) = self.pending_select.take() {
            let found = self.view.iter().position(|&i| self.items[i].path.eq_ignore_ascii_case(&p));
            match found {
                Some(v) => {
                    self.pending_tries = 0;
                    self.select_only(v);
                    self.ensure_visible(v);
                    if self.pending_rename {
                        self.pending_rename = false;
                        self.start_rename();
                    }
                }
                None => {
                    // The change notification may come before the item exists: try again on the
                    // next listings (a few times, without touching the disk here).
                    if self.pending_rename && self.pending_tries < 4 {
                        self.pending_tries += 1;
                        self.pending_select = Some(p);
                    } else {
                        self.pending_rename = false;
                        self.pending_tries = 0;
                    }
                }
            }
        }
    }

    pub fn display_name(&self, it: &Item) -> String {
        if !it.dir && !it.ext.is_empty() {
            let always = matches!(it.ext.as_str(), "lnk" | "url" | "appref-ms");
            if self.hide_ext || always {
                // cut at the real dot of the original name (the lower-case extension can have
                // another byte length)
                if let Some(i) = it.name.rfind('.') {
                    if i > 0 {
                        return it.name[..i].to_string();
                    }
                }
            }
        }
        it.name.clone()
    }

    fn type_of(&mut self, i: usize) -> String {
        let it = &self.items[i];
        let key = if it.dir { "/".to_string() } else { it.ext.clone() };
        if let Some(t) = self.types.get(&key) {
            return t.clone();
        }
        let t = fsys::type_name(&it.ext, it.dir);
        self.types.insert(key, t.clone());
        t
    }

    /// Paths of the cursor and anchor rows, so they can be found again after the view changed.
    fn marks(&self) -> Marks {
        let path = |v: Option<usize>| v.and_then(|v| self.view.get(v)).and_then(|&i| self.items.get(i)).map(|it| it.path.clone());
        (path(self.cursor), path(self.anchor))
    }

    fn restore_marks(&mut self, m: Marks) {
        self.cursor = m.0.and_then(|p| self.view_pos(&p));
        self.anchor = m.1.and_then(|p| self.view_pos(&p));
    }

    /// Row of an item path in the current view.
    fn view_pos(&self, path: &str) -> Option<usize> {
        self.view.iter().position(|&i| self.items[i].path.eq_ignore_ascii_case(path))
    }

    fn rebuild_view(&mut self) {
        let m = self.marks();
        self.rebuild_view_keep(m);
    }

    /// The user picked a sort order: this folder keeps it.
    fn sort_changed(&mut self) {
        if let Loc::Dir(path) = &self.loc {
            let key = path.trim_end_matches('\\').to_lowercase();
            self.sorts.insert(key, (self.sort, self.asc));
            save_sorts(&self.sorts);
        }
        self.rebuild_view();
    }

    /// The date column shows the date added while sorting by it, else the date modified.
    fn date_sort(&self) -> Sort {
        if self.sort == Sort::Added {
            Sort::Added
        } else {
            Sort::Date
        }
    }

    fn rebuild_view_keep(&mut self, marks: Marks) {
        let q = if matches!(self.loc, Loc::Search { .. }) { String::new() } else { self.search.string().to_lowercase() };
        let mut v: Vec<usize> = (0..self.items.len()).filter(|&i| q.is_empty() || self.items[i].name.to_lowercase().contains(&q)).collect();
        if self.sort == Sort::Type {
            for &i in &v {
                let _ = self.type_of(i);
            }
        }
        if self.keys.len() != self.items.len() {
            self.keys = self.items.iter().map(|it| HSTRING::from(it.name.as_str())).collect();
        }
        let items = &self.items;
        let keys = &self.keys;
        let types = &self.types;
        let sort = self.sort;
        let asc = self.asc;
        // Logical (Explorer) name order on precomputed UTF-16 keys: no allocation per comparison.
        let name_cmp = |a: usize, b: usize| unsafe { StrCmpLogicalW(&keys[a], &keys[b]).cmp(&0) };
        v.sort_by(|&a, &b| {
            let (x, y) = (&items[a], &items[b]);
            if x.dir != y.dir && sort != Sort::Added {
                return y.dir.cmp(&x.dir); // folders first (by date added mixed, like Finder's Downloads)
            }
            let o = match sort {
                Sort::Name => name_cmp(a, b),
                Sort::Date => x.mtime.cmp(&y.mtime).then_with(|| name_cmp(a, b)),
                Sort::Added => x.ctime.cmp(&y.ctime).then_with(|| x.mtime.cmp(&y.mtime)).then_with(|| name_cmp(a, b)),
                Sort::Size => x.size.cmp(&y.size).then_with(|| name_cmp(a, b)),
                Sort::Type => {
                    let tx = types.get(if x.dir { "/" } else { &x.ext }).map(|s| s.as_str()).unwrap_or("");
                    let ty = types.get(if y.dir { "/" } else { &y.ext }).map(|s| s.as_str()).unwrap_or("");
                    tx.cmp(ty).then_with(|| name_cmp(a, b))
                }
            };
            if asc {
                o
            } else {
                o.reverse()
            }
        });
        self.view = v;
        self.restore_marks(marks);
        self.clamp_scroll();
    }

    // ---- Selection ------------------------------------------------------------------
    fn selected_paths(&self) -> Vec<String> {
        self.view.iter().filter(|&&i| self.sel.get(i).copied().unwrap_or(false)).map(|&i| self.items[i].path.clone()).collect()
    }

    fn selected_items(&self) -> Vec<Item> {
        self.view.iter().filter(|&&i| self.sel.get(i).copied().unwrap_or(false)).map(|&i| self.items[i].clone()).collect()
    }

    /// Selected items that are visible (the search filter can hide selected ones).
    fn selected_count(&self) -> usize {
        self.view.iter().filter(|&&i| self.sel.get(i).copied().unwrap_or(false)).count()
    }

    fn select_only(&mut self, v: usize) {
        for s in self.sel.iter_mut() {
            *s = false;
        }
        if let Some(&i) = self.view.get(v) {
            self.sel[i] = true;
        }
        self.anchor = Some(v);
        self.cursor = Some(v);
    }

    fn select_range(&mut self, to: usize, add: bool) {
        let a = self.anchor.unwrap_or(to);
        if !add {
            for s in self.sel.iter_mut() {
                *s = false;
            }
        }
        for v in a.min(to)..=a.max(to) {
            if let Some(&i) = self.view.get(v) {
                self.sel[i] = true;
            }
        }
        self.cursor = Some(to);
    }

    fn select_all(&mut self) {
        for &i in &self.view {
            self.sel[i] = true;
        }
    }

    fn clear_sel(&mut self) {
        for s in self.sel.iter_mut() {
            *s = false;
        }
    }

    // ---- Geometry -------------------------------------------------------------------
    fn content(&self) -> Rect {
        ltrb(self.s(SIDE_W), self.s(TOP_H + CMD_H), self.w, self.h - self.s(STATUS_H))
    }

    fn rows_top(&self) -> f32 {
        let c = self.content();
        if self.mode == Mode::List || matches!(self.loc, Loc::Search { .. }) {
            c.top + self.s(HEAD_H)
        } else {
            c.top + self.s(8.0)
        }
    }

    /// Search results and tag lists: items from many folders, shown as a list with "Where".
    fn results(&self) -> bool {
        matches!(self.loc, Loc::Search { .. } | Loc::Tag(_) | Loc::Recent)
    }

    fn list_mode(&self) -> bool {
        self.mode == Mode::List || matches!(self.loc, Loc::Search { .. })
    }

    fn cols(&self) -> usize {
        let c = self.content();
        (((c.right - c.left) - self.s(16.0)) / self.s(TILE_W)).floor().max(1.0) as usize
    }

    fn content_height(&self) -> f32 {
        if matches!(self.loc, Loc::Pc) {
            return self.pc_rects.iter().map(|r| r.bottom).fold(0.0, f32::max) + self.scroll - self.content().top + self.s(16.0);
        }
        if self.list_mode() {
            self.view.len() as f32 * self.s(ROW_H) + self.s(HEAD_H + 12.0)
        } else {
            let rows = (self.view.len() + self.cols() - 1) / self.cols();
            rows as f32 * self.s(TILE_H) + self.s(24.0)
        }
    }

    fn max_scroll(&self) -> f32 {
        let c = self.content();
        (self.content_height() - (c.bottom - c.top)).max(0.0)
    }

    fn clamp_scroll(&mut self) {
        let m = self.max_scroll();
        self.sc.limit(m);
        self.scroll = self.sc.pos;
        if self.sc.animating() {
            self.start_anim();
        }
    }

    fn item_rect(&self, v: usize) -> Rect {
        let c = self.content();
        if self.list_mode() {
            let y = self.rows_top() + v as f32 * self.s(ROW_H) - self.scroll;
            ltrb(c.left + self.s(8.0), y, c.right - self.s(8.0), y + self.s(ROW_H))
        } else {
            let cols = self.cols();
            let total = cols as f32 * self.s(TILE_W);
            let x0 = c.left + ((c.right - c.left) - total) / 2.0;
            let (col, row) = (v % cols, v / cols);
            rect(x0 + col as f32 * self.s(TILE_W), self.rows_top() + row as f32 * self.s(TILE_H) - self.scroll, self.s(TILE_W), self.s(TILE_H))
        }
    }

    fn item_at(&self, x: f32, y: f32) -> Option<usize> {
        let c = self.content();
        if !inside(&c, x, y) || y < self.rows_top() {
            return None;
        }
        if self.list_mode() {
            let v = ((y - self.rows_top() + self.scroll) / self.s(ROW_H)).floor();
            if v < 0.0 {
                return None;
            }
            let v = v as usize;
            if v < self.view.len() && x < c.right - self.s(8.0) {
                return Some(v);
            }
            None
        } else {
            for v in 0..self.view.len() {
                let r = self.item_rect(v);
                if r.bottom < c.top {
                    continue;
                }
                if r.top > c.bottom {
                    break;
                }
                let hit = ltrb(r.left + self.s(10.0), r.top + self.s(4.0), r.right - self.s(10.0), r.bottom - self.s(6.0));
                if inside(&hit, x, y) {
                    return Some(v);
                }
            }
            None
        }
    }

    fn ensure_visible(&mut self, v: usize) {
        let c = self.content();
        let r = self.item_rect(v);
        let top = self.rows_top();
        let mut to = self.scroll;
        if r.top < top {
            to = self.scroll - (top - r.top);
        } else if r.bottom > c.bottom {
            to = self.scroll + (r.bottom - c.bottom);
        }
        let to = to.clamp(0.0, self.max_scroll());
        if to != self.scroll {
            self.set_scroll(to);
        }
        self.inv();
    }

    // Toolbar geometry
    fn nav_rect(&self, i: usize) -> Rect {
        rect(self.s(SIDE_W + 14.0) + i as f32 * self.s(32.0), self.s(TOP_H / 2.0 - 14.0), self.s(28.0), self.s(28.0))
    }
    fn search_rect(&self) -> Rect {
        let w = self.s(220.0).min((self.w - self.s(SIDE_W)) * 0.3);
        rect(self.w - self.s(14.0) - w, self.s(TOP_H / 2.0 - 15.0), w, self.s(30.0))
    }
    fn path_rect(&self) -> Rect {
        let l = self.nav_rect(3).left + self.s(4.0);
        let r = self.search_rect().left - self.s(10.0);
        ltrb(l, self.s(TOP_H / 2.0 - 15.0), r.max(l + self.s(60.0)), self.s(TOP_H / 2.0 + 15.0))
    }
    fn refresh_rect(&self) -> Rect {
        let p = self.path_rect();
        rect(p.right - self.s(30.0), p.top + self.s(1.0), self.s(28.0), self.s(28.0))
    }
    fn light_center(&self, i: usize) -> (f32, f32) {
        (self.s(20.0) + i as f32 * self.s(20.0), self.s(TOP_H / 2.0))
    }

    /// Command bar buttons: (id, rect, label)
    fn cmd_buttons(&self) -> Vec<(u8, Rect, &'static str)> {
        let y = self.s(TOP_H + 7.0);
        let h = self.s(28.0);
        let mut x = self.s(SIDE_W + 12.0);
        let mut out = Vec::new();
        // labelled buttons are as wide as their text in the UI language (+ glyph and chevron)
        let lw = |k: usize| self.label_w[k] + 56.0;
        let specs: [(u8, &str, f32); 10] = [
            (0, tr(T::New), lw(0)),
            (1, "", 32.0),
            (2, "", 32.0),
            (3, "", 32.0),
            (4, "", 32.0),
            (5, "", 32.0),
            (6, tr(T::Sort), lw(1)),
            (7, tr(T::View), lw(2)),
            (8, "", 32.0),
            (255, "", 0.0),
        ];
        for (id, label, w) in specs.iter() {
            if *id == 255 {
                break;
            }
            if *id == 1 || *id == 6 || *id == 8 {
                x += self.s(10.0);
            }
            out.push((*id, rect(x, y, self.s(*w), h), *label));
            x += self.s(*w) + self.s(2.0);
        }
        // view switch at the right
        let r = self.w - self.s(14.0);
        out.push((9, rect(r - self.s(64.0), y, self.s(32.0), h), ""));
        out.push((10, rect(r - self.s(32.0), y, self.s(32.0), h), ""));
        out
    }

    fn cmd_enabled(&self, id: u8) -> bool {
        let dir = matches!(self.loc, Loc::Dir(_));
        let any = self.selected_count() > 0;
        match id {
            0 => dir,
            1 | 2 | 5 => any,
            3 => dir && ops::has_files(),
            4 => self.selected_count() == 1,
            8 => any || dir,
            _ => true,
        }
    }

    // ---- Hit testing --------------------------------------------------------------------
    pub fn hit(&self, x: f32, y: f32) -> Hot {
        let s = |v: f32| self.s(v);
        if y < s(TOP_H) {
            for i in 0..3 {
                let (cx, cy) = self.light_center(i);
                if (x - cx).abs() <= s(9.0) && (y - cy).abs() <= s(9.0) {
                    return Hot::Light(i as u8);
                }
            }
            if x < s(SIDE_W) {
                return Hot::None;
            }
            for (i, h) in [Hot::Back, Hot::Fwd, Hot::Up].iter().enumerate() {
                if inside(&self.nav_rect(i), x, y) {
                    return *h;
                }
            }
            let sr = self.search_rect();
            if inside(&sr, x, y) {
                if !self.search.text.is_empty() && x > sr.right - s(26.0) {
                    return Hot::SearchClear;
                }
                return Hot::Search;
            }
            let pr = self.path_rect();
            if inside(&pr, x, y) {
                if inside(&self.refresh_rect(), x, y) {
                    return Hot::Refresh;
                }
                if self.focus != Focus::Path {
                    for (i, r) in self.crumb_rects.iter().enumerate() {
                        if inside(r, x, y) {
                            return Hot::Crumb(i);
                        }
                    }
                }
                return Hot::Path;
            }
            return Hot::None;
        }
        if x < s(SIDE_W) {
            for (r, i) in self.side_rows() {
                if inside(&r, x, y) && !matches!(self.side[i].kind, SideKind::Header) {
                    return Hot::Side(i);
                }
            }
            return Hot::None;
        }
        if y < s(TOP_H + CMD_H) {
            for (id, r, _) in self.cmd_buttons() {
                if inside(&r, x, y) {
                    return Hot::Cmd(id);
                }
            }
            return Hot::None;
        }
        let c = self.content();
        if !inside(&c, x, y) {
            return Hot::None;
        }
        if self.max_scroll() > 0.0 && x > c.right - s(12.0) {
            return Hot::Scroll;
        }
        if matches!(self.loc, Loc::Pc) {
            for (i, r) in self.pc_rects.iter().enumerate() {
                if inside(r, x, y) {
                    return Hot::Pc(i);
                }
            }
            return Hot::Empty;
        }
        if self.list_mode() && y < c.top + s(HEAD_H) {
            let cols = self.col_edges();
            for k in 0..4 {
                if x >= cols[k] && x < cols[k + 1] {
                    return Hot::Head(k as u8);
                }
            }
            return Hot::None;
        }
        match self.item_at(x, y) {
            Some(v) => Hot::Row(v),
            None => Hot::Empty,
        }
    }

    /// Whether a client point is a window drag area (title bar zones).
    pub fn caption_at(&self, x: f32, y: f32) -> bool {
        if y >= self.s(TOP_H) {
            return false;
        }
        matches!(self.hit(x, y), Hot::None)
    }

    fn col_edges(&self) -> [f32; 5] {
        let c = self.content();
        let l = c.left + self.s(8.0);
        let r = c.right - self.s(8.0);
        let size = self.s(90.0);
        let typ = self.s(170.0).min((r - l) * 0.22);
        let date = self.s(150.0).min((r - l) * 0.22);
        let name_r = (r - size - typ - date).max(l + self.s(120.0));
        [l, name_r, name_r + date, name_r + date + typ, r]
    }

    // ---- Painting -------------------------------------------------------------------------
    pub fn paint(&mut self) {
        if !self.gfx.ensure(self.hwnd) {
            return;
        }
        if self.icons.pump(&self.gfx) {}
        let t = self.theme.clone();
        unsafe {
            self.gfx.rt().BeginDraw();
            self.gfx.rt().Clear(Some(&t.bg));
        }
        self.paint_content(&t);
        self.paint_chrome(&t);
        let r = unsafe { self.gfx.rt().EndDraw(None, None) };
        if r.is_err() {
            self.gfx.drop_target();
            self.icons.clear();
            self.inv();
        }
    }

    fn paint_chrome(&mut self, t: &Theme) {
        let g = &self.gfx;
        let s = |v: f32| v * g.scale;
        let (w, h) = (self.w, self.h);
        // toolbar + command bar background
        g.fill(ltrb(s(SIDE_W), 0.0, w, s(TOP_H + CMD_H)), t.toolbar);
        g.fill(ltrb(s(SIDE_W), s(TOP_H + CMD_H) - 1.0, w, s(TOP_H + CMD_H)), t.sep);
        // sidebar
        g.fill(ltrb(0.0, 0.0, s(SIDE_W), h), t.sidebar);
        g.fill(ltrb(s(SIDE_W) - 1.0, 0.0, s(SIDE_W), h), t.sep);
        // status bar
        g.fill(ltrb(s(SIDE_W), h - s(STATUS_H), w, h), t.toolbar);
        g.fill(ltrb(s(SIDE_W), h - s(STATUS_H), w, h - s(STATUS_H) + 1.0), t.sep);

        // traffic lights
        let fills = [0xFF5F57u32, 0xFEBC2E, 0x28C840];
        let hover_lights = matches!(self.hot, Hot::Light(_));
        for i in 0..3 {
            let (cx, cy) = self.light_center(i);
            let c = if self.active || hover_lights { hex(fills[i], 1.0) } else if t.dark { hex(0x4C4C4E, 1.0) } else { hex(0xD6D6D8, 1.0) };
            g.fill_circle(cx, cy, s(6.0), c);
            if hover_lights {
                let k = s(2.6);
                let gc = rgba(0.0, 0.0, 0.0, 0.55);
                match i {
                    0 => {
                        g.line(cx - k, cy - k, cx + k, cy + k, gc, s(1.1));
                        g.line(cx - k, cy + k, cx + k, cy - k, gc, s(1.1));
                    }
                    1 => g.line(cx - s(3.2), cy, cx + s(3.2), cy, gc, s(1.2)),
                    _ => {
                        g.line(cx - s(3.0), cy, cx + s(3.0), cy, gc, s(1.2));
                        g.line(cx, cy - s(3.0), cx, cy + s(3.0), gc, s(1.2));
                    }
                }
            }
        }

        // sidebar items (scrollable below the title area)
        g.clip(ltrb(0.0, s(TOP_H), s(SIDE_W) - 1.0, h));
        for (r, i) in self.side_rows() {
            if r.bottom < s(TOP_H) || r.top > h {
                continue;
            }
            let sd = &self.side[i];
            if let SideKind::Header = sd.kind {
                g.text(&sd.label, ltrb(r.left + s(8.0), r.bottom - s(22.0), r.right, r.bottom), s(11.0), Weight::Semibold, t.text2, Align::Left);
                continue;
            }
            let selected = match (&sd.kind, &self.loc) {
                (SideKind::Place(p, _), Loc::Dir(d)) => p.eq_ignore_ascii_case(d),
                (SideKind::Drive(p, _), Loc::Dir(d)) => p.eq_ignore_ascii_case(d),
                (SideKind::Pc, Loc::Pc) => true,
                (SideKind::Tag(a), Loc::Tag(b)) => *a == *b as usize,
                (SideKind::Recent, Loc::Recent) => true,
                _ => false,
            };
            if selected {
                g.fill_rr(r, s(6.0), t.side_sel);
            } else if self.hot == Hot::Side(i) {
                g.fill_rr(r, s(6.0), t.hover);
            }
            if self.drop_active && self.hot == Hot::Side(i) {
                g.stroke_rr(inflate(&r, -1.0), s(6.0), t.accent, s(2.0));
            }
            let cx = r.left + s(18.0);
            let cy = (r.top + r.bottom) / 2.0;
            let gc = t.accent;
            match &sd.kind {
                SideKind::Place(_, gl) => icons::symbol(g, *gl, cx, cy, s(14.0), gc, s(1.5)),
                SideKind::Pc => {
                    g.stroke_rr(ltrb(cx - s(7.5), cy - s(6.0), cx + s(7.5), cy + s(4.0)), s(1.5), gc, s(1.5));
                    g.line(cx - s(4.0), cy + s(7.0), cx + s(4.0), cy + s(7.0), gc, s(1.5));
                }
                SideKind::Drive(_, _) => {
                    g.stroke_rr(ltrb(cx - s(7.5), cy - s(4.5), cx + s(7.5), cy + s(4.5)), s(2.0), gc, s(1.5));
                    g.fill_circle(cx + s(4.0), cy + s(1.5), s(1.1), gc);
                }
                SideKind::Trash => {
                    g.line(cx - s(6.5), cy - s(5.0), cx + s(6.5), cy - s(5.0), gc, s(1.5));
                    g.stroke_rr(ltrb(cx - s(5.0), cy - s(5.0), cx + s(5.0), cy + s(7.0)), s(1.5), gc, s(1.5));
                    g.line(cx - s(2.0), cy - s(7.0), cx + s(2.0), cy - s(7.0), gc, s(1.5));
                }
                SideKind::Tag(i) => g.fill_circle(cx, cy, s(5.5), hex(tags::COLORS[*i], 1.0)),
                SideKind::Recent => {
                    // a clock
                    g.stroke_circle(cx, cy, s(7.0), gc, s(1.5));
                    g.line(cx, cy, cx, cy - s(4.2), gc, s(1.5));
                    g.line(cx, cy, cx + s(3.2), cy + s(1.6), gc, s(1.5));
                }
                SideKind::Header => {}
            }
            if let (SideKind::Tag(k), true) = (&sd.kind, self.focus == Focus::Rename) {
                if self.rename_tag == Some(*k) {
                    let er = ltrb(r.left + s(30.0), r.top + s(2.0), r.right - s(4.0), r.bottom - s(2.0));
                    g.fill_rr(er, s(3.0), t.bg);
                    g.stroke_rr(er, s(3.0), t.accent, s(2.0));
                    edit_draw(g, &self.rename, ltrb(er.left + s(3.0), er.top, er.right - s(3.0), er.bottom), s(13.0), t, self.caret_on);
                    continue;
                }
            }
            g.text(&sd.label, ltrb(r.left + s(34.0), r.top, r.right - s(4.0), r.bottom), s(13.0), Weight::Regular, t.text, Align::Left);
        }
        // overlay scroll bar while the sidebar scrolls
        let sm = self.side_max();
        if sm > 0.0 && self.side_sc.last_move.elapsed().as_millis() < 900 {
            let top = s(TOP_H + 4.0);
            let vis = self.side_view();
            let over = if self.side_scroll < 0.0 { -self.side_scroll } else { (self.side_scroll - sm).max(0.0) };
            let th = ((vis / (vis + sm) * vis).max(s(30.0)) - over).max(s(10.0));
            let ty = top + (self.side_scroll / sm).clamp(0.0, 1.0) * (vis - th);
            g.fill_rr(rect(s(SIDE_W) - s(9.0), ty + s(2.0), s(5.0), th - s(4.0)), s(2.5), if t.dark { rgba(1.0, 1.0, 1.0, 0.35) } else { rgba(0.0, 0.0, 0.0, 0.32) });
        }
        g.unclip();

        // nav buttons
        let can = [!self.back.is_empty(), !self.fwd.is_empty(), !matches!(self.loc, Loc::Pc)];
        for i in 0..3 {
            let r = self.nav_rect(i);
            let hot = matches!((i, self.hot), (0, Hot::Back) | (1, Hot::Fwd) | (2, Hot::Up));
            if hot && can[i] {
                g.fill_rr(r, s(6.0), t.hover);
            }
            let c = if can[i] { t.text } else { t.text3 };
            let (cx, cy) = ((r.left + r.right) / 2.0, (r.top + r.bottom) / 2.0);
            match i {
                0 => {
                    g.line(cx + s(3.0), cy - s(6.0), cx - s(3.0), cy, c, s(1.8));
                    g.line(cx - s(3.0), cy, cx + s(3.0), cy + s(6.0), c, s(1.8));
                }
                1 => {
                    g.line(cx - s(3.0), cy - s(6.0), cx + s(3.0), cy, c, s(1.8));
                    g.line(cx + s(3.0), cy, cx - s(3.0), cy + s(6.0), c, s(1.8));
                }
                _ => {
                    g.line(cx, cy - s(6.0), cx, cy + s(6.0), c, s(1.7));
                    g.line(cx - s(5.0), cy - s(1.0), cx, cy - s(6.0), c, s(1.7));
                    g.line(cx + s(5.0), cy - s(1.0), cx, cy - s(6.0), c, s(1.7));
                }
            }
        }

        // path field
        let pr = self.path_rect();
        g.fill_rr(pr, s(8.0), t.field);
        self.crumb_rects.clear();
        let mut caret = None;
        if self.focus == Focus::Path {
            g.stroke_rr(inflate(&pr, s(1.5)), s(9.5), with_alpha(t.accent, 0.55), s(3.0));
            let tr = ltrb(pr.left + s(10.0), pr.top, pr.right - s(34.0), pr.bottom);
            caret = Some(edit_draw(g, &self.path_edit, tr, s(13.0), t, self.caret_on));
        } else {
            // breadcrumbs, the right-most parts win when space is short
            let mut widths: Vec<f32> = self.crumbs.iter().map(|(l, _)| g.text_w(l, s(13.0), Weight::Regular) + s(10.0)).collect();
            let avail = pr.right - pr.left - s(44.0);
            let sepw = s(16.0);
            let mut first = 0;
            while first + 1 < widths.len() && widths[first..].iter().sum::<f32>() + sepw * (widths.len() - first) as f32 > avail {
                first += 1;
            }
            let mut x = pr.left + s(6.0);
            let mut rects = vec![Rect::default(); self.crumbs.len()];
            for i in first..self.crumbs.len() {
                if i > first {
                    let cy = (pr.top + pr.bottom) / 2.0;
                    let cx = x + sepw / 2.0;
                    g.line(cx - s(2.0), cy - s(4.0), cx + s(2.0), cy, t.text2, s(1.3));
                    g.line(cx + s(2.0), cy, cx - s(2.0), cy + s(4.0), t.text2, s(1.3));
                    x += sepw;
                }
                let w = widths[i].min(pr.right - s(36.0) - x).max(0.0);
                let r = ltrb(x, pr.top + s(3.0), x + w, pr.bottom - s(3.0));
                if self.hot == Hot::Crumb(i) {
                    g.fill_rr(r, s(5.0), t.hover);
                }
                let last = i + 1 == self.crumbs.len();
                g.text(&self.crumbs[i].0, ltrb(r.left + s(5.0), r.top, r.right, r.bottom), s(13.0), if last { Weight::Medium } else { Weight::Regular }, t.text, Align::Left);
                rects[i] = r;
                x += w;
            }
            widths.clear();
            self.crumb_rects = rects;
        }
        // refresh button inside the path field
        let rr = self.refresh_rect();
        if self.hot == Hot::Refresh {
            g.fill_rr(inflate(&rr, -s(2.0)), s(5.0), t.hover);
        }
        {
            let (cx, cy) = ((rr.left + rr.right) / 2.0, (rr.top + rr.bottom) / 2.0);
            let rad = s(5.5);
            if let Some(geo) = g.path(|k| unsafe {
                k.BeginFigure(pt(cx + rad, cy), windows::Win32::Graphics::Direct2D::Common::D2D1_FIGURE_BEGIN_HOLLOW);
                k.AddArc(&windows::Win32::Graphics::Direct2D::D2D1_ARC_SEGMENT {
                    point: pt(cx, cy - rad),
                    size: windows::Win32::Graphics::Direct2D::Common::D2D_SIZE_F { width: rad, height: rad },
                    rotationAngle: 0.0,
                    sweepDirection: windows::Win32::Graphics::Direct2D::D2D1_SWEEP_DIRECTION_CLOCKWISE,
                    arcSize: windows::Win32::Graphics::Direct2D::D2D1_ARC_SIZE_LARGE,
                });
                k.EndFigure(windows::Win32::Graphics::Direct2D::Common::D2D1_FIGURE_END_OPEN);
            }) {
                g.stroke_geom(&geo, t.text2, s(1.5));
            }
            g.line(cx, cy - rad, cx + s(3.0), cy - rad - s(2.5), t.text2, s(1.5));
            g.line(cx, cy - rad, cx + s(3.0), cy - rad + s(2.5), t.text2, s(1.5));
        }

        // search field
        let sr = self.search_rect();
        g.fill_rr(sr, s(8.0), t.field);
        if self.focus == Focus::Search {
            g.stroke_rr(inflate(&sr, s(1.5)), s(9.5), with_alpha(t.accent, 0.55), s(3.0));
        }
        {
            let (cx, cy) = (sr.left + s(15.0), (sr.top + sr.bottom) / 2.0);
            g.stroke_circle(cx - s(1.0), cy - s(1.0), s(4.5), t.text2, s(1.5));
            g.line(cx + s(2.4), cy + s(2.4), cx + s(5.5), cy + s(5.5), t.text2, s(1.6));
        }
        let str_ = ltrb(sr.left + s(28.0), sr.top, sr.right - s(26.0), sr.bottom);
        if self.search.text.is_empty() && self.focus != Focus::Search {
            g.text(tr(T::Search), str_, s(13.0), Weight::Regular, t.text2, Align::Left);
        } else {
            let c = edit_draw(g, &self.search, str_, s(13.0), t, self.caret_on);
            if self.focus == Focus::Search {
                caret = Some(c);
            }
        }
        if !self.search.text.is_empty() {
            let (cx, cy) = (sr.right - s(14.0), (sr.top + sr.bottom) / 2.0);
            g.fill_circle(cx, cy, s(6.5), t.text3);
            g.line(cx - s(2.5), cy - s(2.5), cx + s(2.5), cy + s(2.5), t.field, s(1.4));
            g.line(cx - s(2.5), cy + s(2.5), cx + s(2.5), cy - s(2.5), t.field, s(1.4));
        }
        let _ = caret;

        // command bar
        for (id, r, label) in self.cmd_buttons() {
            let en = self.cmd_enabled(id);
            let on = (id == 9 && self.mode == Mode::List) || (id == 10 && self.mode == Mode::Icons);
            if id == 9 || id == 10 {
                if id == 9 {
                    let seg = ltrb(r.left, r.top, r.right + s(32.0), r.bottom);
                    g.fill_rr(seg, s(7.0), t.field);
                }
                if on {
                    g.fill_rr(inflate(&r, -s(2.0)), s(5.5), if t.dark { hex(0x636366, 1.0) } else { hex(0xFFFFFF, 1.0) });
                }
            } else if self.hot == Hot::Cmd(id) && en {
                g.fill_rr(r, s(6.0), t.hover);
            }
            let c = if en { t.text } else { t.text3 };
            let gx = if label.is_empty() { (r.left + r.right) / 2.0 } else { r.left + s(16.0) };
            let gy = (r.top + r.bottom) / 2.0;
            cmd_glyph(g, id, gx, gy, c);
            if !label.is_empty() {
                g.text(label, ltrb(r.left + s(30.0), r.top, r.right - s(14.0), r.bottom), s(13.0), Weight::Regular, c, Align::Left);
                if id == 0 || id == 6 || id == 7 {
                    let cx = r.right - s(11.0);
                    g.line(cx - s(3.0), gy - s(1.5), cx, gy + s(1.5), t.text2, s(1.3));
                    g.line(cx, gy + s(1.5), cx + s(3.0), gy - s(1.5), t.text2, s(1.3));
                }
            }
        }

        // status bar text
        let status = self.status_text();
        g.text(&status, ltrb(s(SIDE_W), h - s(STATUS_H), w, h), s(11.0), Weight::Regular, t.text2, Align::Center);

        // focus ring for the window edge when dropping onto the open folder
        if self.drop_active && self.drop_row.is_none() && matches!(self.hot, Hot::Empty | Hot::Row(_) | Hot::None) {
            let c = self.content();
            g.stroke_rr(inflate(&c, -s(3.0)), s(6.0), t.accent, s(2.5));
        }
        self.paint_tip(t);
    }

    fn status_text(&self) -> String {
        let free = self.free.map(|f| format!("{}{}", i18n::comma(), f1(T::Available, &fsys::fmt_size(f)))).unwrap_or_default();
        match &self.loc {
            Loc::Pc => i18n::drives(self.pc.iter().filter(|p| matches!(p, PcTile::Drive(_))).count() as u64),
            _ => {
                if self.loading && self.items.is_empty() {
                    return tr(T::Loading).into();
                }
                let n = self.view.len();
                let k = self.selected_count();
                if k > 0 {
                    let size: u64 = self.view.iter().filter(|&&i| self.sel[i] && !self.items[i].dir).map(|&i| self.items[i].size).sum();
                    let sz = if size > 0 { format!(" ({})", fsys::fmt_size(size)) } else { String::new() };
                    format!("{}{sz}{free}", f2(T::SelectedOf, &i18n::int(k as u64), &i18n::int(n as u64)))
                } else {
                    format!("{}{free}", i18n::items(n as u64))
                }
            }
        }
    }

    fn paint_content(&mut self, t: &Theme) {
        let c = self.content();
        self.gfx.clip(c);
        match self.loc {
            Loc::Pc => self.paint_pc(t),
            _ => {
                if self.list_mode() {
                    self.paint_list(t);
                } else {
                    self.paint_icons(t);
                }
            }
        }
        // empty / error / loading hints
        let g = &self.gfx;
        let s = |v: f32| v * g.scale;
        if !matches!(self.loc, Loc::Pc) && self.view.is_empty() {
            let msg = if let Some(e) = &self.error {
                f1(T::CantOpen, e)
            } else if self.loading {
                if matches!(self.loc, Loc::Search { .. }) { tr(T::Searching).into() } else { String::new() }
            } else if matches!(self.loc, Loc::Tag(_)) {
                tr(T::NoTagged).into()
            } else if matches!(self.loc, Loc::Recent) {
                tr(T::NoRecents).into()
            } else if !self.search.text.is_empty() || matches!(self.loc, Loc::Search { .. }) {
                tr(T::NoResults).into()
            } else {
                tr(T::EmptyFolder).into()
            };
            g.text(&msg, ltrb(c.left, c.top + s(80.0), c.right, c.top + s(120.0)), s(13.0), Weight::Regular, t.text2, Align::Center);
        }
        // scroll bar (overlay)
        let ms = self.max_scroll();
        if ms > 0.0 {
            let vis = c.bottom - c.top;
            let total = vis + ms;
            // the thumb gets shorter while the content is pulled past an end (rubber band)
            let over = if self.scroll < 0.0 { -self.scroll } else { (self.scroll - ms).max(0.0) };
            let th = ((vis / total * vis).max(s(30.0)) - over).max(s(10.0));
            let ty = c.top + (self.scroll / ms).clamp(0.0, 1.0) * (vis - th);
            let wide_ = self.hot == Hot::Scroll || matches!(self.press, Some((_, _, Hot::Scroll, _)));
            let bw = if wide_ { s(8.0) } else { s(5.0) };
            g.fill_rr(rect(c.right - bw - s(3.0), ty + s(2.0), bw, th - s(4.0)), bw / 2.0, if t.dark { rgba(1.0, 1.0, 1.0, 0.35) } else { rgba(0.0, 0.0, 0.0, 0.32) });
        }
        if let Some((x0, y0, x1, y1)) = self.marquee {
            let r = ltrb(x0.min(x1), y0.min(y1), x0.max(x1), y0.max(y1));
            g.fill(r, with_alpha(t.accent, 0.15));
            g.stroke_rr(r, 0.0, with_alpha(t.accent, 0.8), 1.0);
        }
        self.gfx.unclip();
    }

    fn paint_list(&mut self, t: &Theme) {
        let c = self.content();
        let edges = self.col_edges();
        let s = self.gfx.scale;
        let search = self.results();
        let row_h = ROW_H * s;
        let top = self.rows_top();
        let first = (((self.scroll) / row_h).floor().max(0.0)) as usize;
        let count = ((c.bottom - top) / row_h).ceil() as usize + 2;
        let focused = self.active && self.focus == Focus::Content;
        // rows
        for v in first..(first + count).min(self.view.len()) {
            let i = self.view[v];
            let r = self.item_rect(v);
            let sel = self.sel[i];
            if sel {
                self.gfx.fill_rr(r, 5.0 * s, if focused || self.active { t.accent } else { t.sel_inactive });
            } else if v % 2 == 1 {
                self.gfx.fill_rr(r, 5.0 * s, t.stripe);
            }
            if self.drop_active && self.drop_row == Some(v) {
                self.gfx.stroke_rr(inflate(&r, -1.0), 5.0 * s, t.accent, 2.0 * s);
            }
            let txt = if sel && self.active { hex(0xFFFFFF, 1.0) } else { t.text };
            let sub = if sel && self.active { rgba(1.0, 1.0, 1.0, 0.85) } else { t.text2 };
            let isz = 18.0 * s;
            let ir = rect(r.left + 8.0 * s, r.top + (row_h - isz) / 2.0, isz, isz);
            let it = self.items[i].clone();
            draw_icon(&self.gfx, &mut self.icons, &mut self.assoc, &self.glyphs, &it, ir, t.dark);
            let name = self.display_name(&it);
            let renaming = self.focus == Focus::Rename && it.path.eq_ignore_ascii_case(&self.rename_path);
            let bits = tags::get(&it.path);
            if !renaming {
                let dots = if bits != 0 { bits.count_ones() as f32 * 7.0 * s + 12.0 * s } else { 0.0 };
                let right = edges[1] - 8.0 * s - dots;
                self.gfx.text(&name, ltrb(r.left + 34.0 * s, r.top, right, r.bottom), 13.0 * s, Weight::Regular, txt, Align::Left);
                if bits != 0 {
                    let nw = self.gfx.text_w(&name, 13.0 * s, Weight::Regular).min(right - (r.left + 34.0 * s));
                    draw_tag_dots(&self.gfx, bits, r.left + 34.0 * s + nw + 10.0 * s, (r.top + r.bottom) / 2.0, s, sel && self.active);
                }
            }
            self.gfx.text(&fsys::fmt_date(if self.sort == Sort::Added { it.ctime } else { it.mtime }), ltrb(edges[1] + 4.0 * s, r.top, edges[2] - 6.0 * s, r.bottom), 13.0 * s, Weight::Regular, sub, Align::Left);
            let third = if search { fsys::parent(&it.path).unwrap_or_default() } else { self.type_of(i) };
            self.gfx.text(&third, ltrb(edges[2] + 4.0 * s, r.top, edges[3] - 6.0 * s, r.bottom), 13.0 * s, Weight::Regular, sub, Align::Left);
            let size = if it.dir { "--".to_string() } else { fsys::fmt_size(it.size) };
            self.gfx.text(&size, ltrb(edges[3], r.top, edges[4] - 10.0 * s, r.bottom), 13.0 * s, Weight::Regular, sub, Align::Right);
            if renaming {
                let er = ltrb(r.left + 31.0 * s, r.top + 2.0 * s, edges[1] - 4.0 * s, r.bottom - 2.0 * s);
                self.gfx.fill_rr(er, 3.0 * s, t.bg);
                self.gfx.stroke_rr(er, 3.0 * s, t.accent, 2.0 * s);
                edit_draw(&self.gfx, &self.rename, ltrb(er.left + 3.0 * s, er.top, er.right - 3.0 * s, er.bottom), 13.0 * s, t, self.caret_on);
            }
        }
        // column header (drawn last so rows scroll under it)
        let g = &self.gfx;
        let hr = ltrb(c.left, c.top, c.right, c.top + HEAD_H * s);
        g.fill(hr, t.bg);
        g.fill(ltrb(c.left + 8.0 * s, hr.bottom - 1.0, c.right - 8.0 * s, hr.bottom), t.sep);
        let added = self.sort == Sort::Added;
        let added_name = if matches!(self.loc, Loc::Recent) { tr(T::ColOpened) } else { tr(T::ColAdded) };
        let names = [tr(T::ColName), if added { added_name } else { tr(T::ColDate) }, if search { tr(T::ColWhere) } else { tr(T::ColKind) }, tr(T::ColSize)];
        let keys = [Sort::Name, self.date_sort(), Sort::Type, Sort::Size];
        for k in 0..4 {
            let r = ltrb(edges[k], hr.top, edges[k + 1], hr.bottom);
            if self.hot == Hot::Head(k as u8) {
                g.fill_rr(inflate(&r, -2.0 * s), 4.0 * s, t.hover);
            }
            let active = self.sort == keys[k];
            let align = if k == 3 { Align::Right } else { Align::Left };
            let tr = if k == 3 { ltrb(r.left, r.top, r.right - 10.0 * s, r.bottom) } else { ltrb(r.left + if k == 0 { 34.0 * s } else { 4.0 * s }, r.top, r.right - 14.0 * s, r.bottom) };
            g.text(names[k], tr, 11.5 * s, if active { Weight::Semibold } else { Weight::Regular }, if active { t.text } else { t.text2 }, align);
            if active {
                let cx = if k == 3 { r.left + 10.0 * s } else { r.right - 12.0 * s };
                let cy = (r.top + r.bottom) / 2.0;
                let d = if self.asc { -1.0 } else { 1.0 };
                g.line(cx - 3.5 * s, cy - d * 1.8 * s, cx, cy + d * 1.8 * s, t.text2, 1.3 * s);
                g.line(cx, cy + d * 1.8 * s, cx + 3.5 * s, cy - d * 1.8 * s, t.text2, 1.3 * s);
            }
            if k > 0 {
                g.fill(ltrb(r.left, r.top + 7.0 * s, r.left + 1.0, r.bottom - 7.0 * s), t.sep);
            }
        }
    }

    fn paint_icons(&mut self, t: &Theme) {
        let c = self.content();
        let s = self.gfx.scale;
        let fmt = self.gfx.fmt_wrap(12.0 * s, Weight::Regular);
        for v in 0..self.view.len() {
            let r = self.item_rect(v);
            if r.bottom < c.top {
                continue;
            }
            if r.top > c.bottom {
                break;
            }
            let i = self.view[v];
            let it = self.items[i].clone();
            let sel = self.sel[i];
            let isz = 64.0 * s;
            let ir = rect(r.left + (r.right - r.left - isz) / 2.0, r.top + 6.0 * s, isz, isz);
            if sel {
                self.gfx.fill_rr(inflate(&ir, 5.0 * s), 8.0 * s, if t.dark { rgba(1.0, 1.0, 1.0, 0.12) } else { rgba(0.0, 0.0, 0.0, 0.08) });
            }
            if self.drop_active && self.drop_row == Some(v) {
                self.gfx.stroke_rr(inflate(&ir, 5.0 * s), 8.0 * s, t.accent, 2.0 * s);
            }
            draw_icon(&self.gfx, &mut self.icons, &mut self.assoc, &self.glyphs, &it, ir, t.dark);
            let name = self.display_name(&it);
            let lr = ltrb(r.left + 4.0 * s, ir.bottom + 8.0 * s, r.right - 4.0 * s, ir.bottom + 8.0 * s + 32.0 * s);
            let renaming = self.focus == Focus::Rename && it.path.eq_ignore_ascii_case(&self.rename_path);
            if renaming {
                let er = ltrb(r.left + 2.0 * s, lr.top, r.right - 2.0 * s, lr.top + 20.0 * s);
                self.gfx.fill_rr(er, 3.0 * s, t.bg);
                self.gfx.stroke_rr(er, 3.0 * s, t.accent, 2.0 * s);
                edit_draw(&self.gfx, &self.rename, ltrb(er.left + 3.0 * s, er.top, er.right - 3.0 * s, er.bottom), 12.0 * s, t, self.caret_on);
                continue;
            }
            if sel {
                let tw = self.gfx.text_w(&name, 12.0 * s, Weight::Regular).min(lr.right - lr.left) + 10.0 * s;
                let lines = if self.gfx.text_w(&name, 12.0 * s, Weight::Regular) > lr.right - lr.left { 2.0 } else { 1.0 };
                let cx = (lr.left + lr.right) / 2.0;
                self.gfx.fill_rr(ltrb(cx - tw / 2.0, lr.top - 1.0 * s, cx + tw / 2.0, lr.top + lines * 16.0 * s + 2.0 * s), 4.0 * s, if self.active { t.accent } else { t.sel_inactive });
            }
            let tc = if sel && self.active { hex(0xFFFFFF, 1.0) } else { t.text };
            self.gfx.text_with(&name, lr, &fmt, tc);
            let bits = tags::get(&it.path);
            if bits != 0 {
                let w = bits.count_ones() as f32 * 7.0 * s;
                draw_tag_dots(&self.gfx, bits, (ir.left + ir.right) / 2.0 - w / 2.0 + 3.5 * s, ir.bottom + 2.0 * s, s, false);
            }
        }
    }

    fn paint_pc(&mut self, t: &Theme) {
        let c = self.content();
        let s = self.gfx.scale;
        let mut rects = Vec::new();
        let x0 = c.left + 24.0 * s;
        let mut y = c.top + 18.0 * s - self.scroll;
        let avail = c.right - x0 - 16.0 * s;
        let g = &self.gfx;
        // folders
        g.text(tr(T::Folders), ltrb(x0, y, c.right, y + 20.0 * s), 13.0 * s, Weight::Semibold, t.text, Align::Left);
        y += 28.0 * s;
        let fw = 200.0 * s;
        let fh = 58.0 * s;
        let per = ((avail / fw).floor() as usize).max(1);
        let folders: Vec<usize> = (0..self.pc.len()).filter(|&i| matches!(self.pc[i], PcTile::Folder(..))).collect();
        let drives: Vec<usize> = (0..self.pc.len()).filter(|&i| matches!(self.pc[i], PcTile::Drive(_))).collect();
        rects.resize(self.pc.len(), Rect::default());
        for (k, &i) in folders.iter().enumerate() {
            let r = rect(x0 + (k % per) as f32 * fw, y + (k / per) as f32 * fh, fw - 8.0 * s, fh - 8.0 * s);
            rects[i] = r;
        }
        y += ((folders.len() + per - 1) / per) as f32 * fh + 18.0 * s;
        g.text(tr(T::DevicesDrives), ltrb(x0, y, c.right, y + 20.0 * s), 13.0 * s, Weight::Semibold, t.text, Align::Left);
        y += 28.0 * s;
        let dw = 270.0 * s;
        let dh = 70.0 * s;
        let per = ((avail / dw).floor() as usize).max(1);
        for (k, &i) in drives.iter().enumerate() {
            rects[i] = rect(x0 + (k % per) as f32 * dw, y + (k / per) as f32 * dh, dw - 10.0 * s, dh - 10.0 * s);
        }
        for (i, tile) in self.pc.iter().enumerate() {
            let r = rects[i];
            let sel = self.pc_sel == Some(i);
            if sel {
                g.fill_rr(r, 8.0 * s, if self.active { with_alpha(t.accent, 0.18) } else { t.sel_inactive });
            } else if self.hot == Hot::Pc(i) {
                g.fill_rr(r, 8.0 * s, t.hover);
            }
            match tile {
                PcTile::Folder(name, _, gl) => {
                    icons::folder(g, rect(r.left + 6.0 * s, r.top + 4.0 * s, 42.0 * s, 42.0 * s), *gl);
                    g.text(name, ltrb(r.left + 58.0 * s, r.top, r.right - 6.0 * s, r.bottom), 13.0 * s, Weight::Regular, t.text, Align::Left);
                }
                PcTile::Drive(d) => {
                    icons::drive(g, rect(r.left + 6.0 * s, r.top + 6.0 * s, 48.0 * s, 48.0 * s), d.removable, t.dark);
                    let tx = r.left + 64.0 * s;
                    g.text(&d.name, ltrb(tx, r.top + 4.0 * s, r.right - 8.0 * s, r.top + 22.0 * s), 13.0 * s, Weight::Regular, t.text, Align::Left);
                    if d.total > 0 {
                        let used = 1.0 - d.free as f32 / d.total as f32;
                        let bar = ltrb(tx, r.top + 27.0 * s, r.right - 12.0 * s, r.top + 33.0 * s);
                        g.fill_rr(bar, 3.0 * s, t.field);
                        let fill = ltrb(bar.left, bar.top, bar.left + (bar.right - bar.left) * used.clamp(0.0, 1.0), bar.bottom);
                        g.fill_rr(fill, 3.0 * s, if used > 0.9 { hex(0xFF3B30, 1.0) } else { t.accent });
                        let info = f2(T::FreeOf, &fsys::fmt_size(d.free), &fsys::fmt_size(d.total));
                        g.text(&info, ltrb(tx, r.top + 36.0 * s, r.right - 8.0 * s, r.top + 54.0 * s), 11.0 * s, Weight::Regular, t.text2, Align::Left);
                    }
                }
            }
        }
        self.pc_rects = rects;
    }

    // ---- Mouse ---------------------------------------------------------------------------
    pub fn mouse_move(&mut self, x: f32, y: f32) {
        if let Some((px, py, what, _)) = self.press {
            match what {
                Hot::Scroll => {
                    let c = self.content();
                    let ms = self.max_scroll();
                    let vis = c.bottom - c.top;
                    let th = (vis / (vis + ms) * vis).max(self.s(30.0));
                    let k = ms / (vis - th).max(1.0);
                    let v = (self.scroll + (y - py) * k).clamp(0.0, ms);
                    self.set_scroll(v);
                    self.press = Some((x, y, what, false));
                    self.inv();
                    return;
                }
                Hot::Row(_) => {
                    if (x - px).abs() + (y - py).abs() > self.s(6.0) && self.focus != Focus::Rename {
                        self.press = None;
                        // The rows can have changed since the press (refresh, search results):
                        // find the pressed item again by its path.
                        let Some(v) = self.press_path.take().and_then(|p| self.view_pos(&p)) else { return };
                        self.kill_slow_click();
                        if !self.sel[self.view[v]] {
                            self.select_only(v);
                        }
                        let paths = self.selected_paths();
                        self.inv();
                        unsafe {
                            let _ = ReleaseCapture();
                        }
                        let hwnd = self.hwnd;
                        crate::defer(move || {
                            ops::drag_out(hwnd, &paths);
                        });
                        return;
                    }
                }
                Hot::Empty => {
                    if (x - px).abs() + (y - py).abs() > self.s(4.0) || self.marquee.is_some() {
                        self.marquee = Some((px, py, x, y));
                        self.update_marquee();
                        self.inv();
                        return;
                    }
                }
                _ => {}
            }
        }
        let h = self.hit(x, y);
        if h != self.hot {
            self.hot = h;
            self.inv();
        }
        self.update_tip();
    }

    fn update_marquee(&mut self) {
        let Some((x0, y0, x1, y1)) = self.marquee else { return };
        let m = ltrb(x0.min(x1), y0.min(y1), x0.max(x1), y0.max(y1));
        for v in 0..self.view.len() {
            let r = self.item_rect(v);
            let hit = if self.list_mode() {
                r.bottom > m.top && r.top < m.bottom && m.left < r.left + self.s(300.0)
            } else {
                let ir = ltrb(r.left + self.s(16.0), r.top + self.s(4.0), r.right - self.s(16.0), r.bottom - self.s(10.0));
                ir.right > m.left && ir.left < m.right && ir.bottom > m.top && ir.top < m.bottom
            };
            let i = self.view[v];
            let base = self.marquee_base.get(i).copied().unwrap_or(false);
            self.sel[i] = base || hit;
        }
    }

    pub fn mouse_leave(&mut self) {
        if self.hot != Hot::None {
            self.hot = Hot::None;
            self.inv();
        }
        self.hide_tip();
    }

    pub fn mouse_down(&mut self, x: f32, y: f32) {
        menu::close_all();
        self.kill_slow_click();
        self.hide_tip();
        let h = self.hit(x, y);
        self.hot = h;
        self.press_path = None;
        let ctrl = down(VK_CONTROL);
        let shift = down(VK_SHIFT);
        if self.focus == Focus::Rename && (self.rename_tag.is_some() || !matches!(h, Hot::Row(_))) {
            self.commit_rename();
        }
        match h {
            Hot::Path => {
                if self.focus != Focus::Path {
                    let text = match &self.loc {
                        Loc::Dir(d) => d.clone(),
                        Loc::Search { root, .. } => root.clone(),
                        Loc::Pc | Loc::Tag(_) | Loc::Recent => String::new(),
                    };
                    self.path_edit = TextEdit::new(&text);
                    self.path_edit.select_all();
                    self.set_focus(Focus::Path);
                } else {
                    let pr = self.path_rect();
                    let idx = self.gfx.hit_index(&self.path_edit.string(), self.s(13.0), Weight::Regular, x - pr.left - self.s(10.0));
                    self.path_edit.caret = idx;
                    if !shift {
                        self.path_edit.anchor = idx;
                    }
                }
            }
            Hot::Search => {
                let sr = self.search_rect();
                if self.focus == Focus::Search {
                    let idx = self.gfx.hit_index(&self.search.string(), self.s(13.0), Weight::Regular, x - sr.left - self.s(28.0));
                    self.search.caret = idx;
                    if !shift {
                        self.search.anchor = idx;
                    }
                } else {
                    self.search.select_all();
                }
                self.set_focus(Focus::Search);
            }
            Hot::Scroll => {
                self.press = Some((x, y, h, false));
                unsafe { SetCapture(self.hwnd) };
            }
            Hot::Row(v) => {
                if self.focus != Focus::Content && self.focus != Focus::Rename {
                    self.set_focus(Focus::Content);
                }
                let i = self.view[v];
                self.press_path = Some(self.items[i].path.clone());
                let was = self.sel[i];
                if ctrl {
                    self.sel[i] = !self.sel[i];
                    self.anchor = Some(v);
                    self.cursor = Some(v);
                } else if shift {
                    self.select_range(v, false);
                } else if !was {
                    self.select_only(v);
                }
                self.press = Some((x, y, h, was && !ctrl && !shift));
                unsafe { SetCapture(self.hwnd) };
            }
            Hot::Empty => {
                self.set_focus(Focus::Content);
                if !ctrl && !shift {
                    self.clear_sel();
                }
                self.pc_sel = None;
                self.marquee_base = self.sel.clone();
                self.press = Some((x, y, h, false));
                unsafe { SetCapture(self.hwnd) };
            }
            Hot::Pc(i) => {
                self.set_focus(Focus::Content);
                self.pc_sel = Some(i);
            }
            _ => {
                if !matches!(h, Hot::None) && self.focus != Focus::Content && !matches!(h, Hot::Cmd(_)) {
                    self.set_focus(Focus::Content);
                }
                self.press = Some((x, y, h, false));
            }
        }
        self.inv();
    }

    pub fn mouse_up(&mut self, x: f32, y: f32) {
        unsafe {
            let _ = ReleaseCapture();
        }
        let press = self.press.take();
        if self.marquee.take().is_some() {
            self.inv();
            return;
        }
        let h = self.hit(x, y);
        let press_path = self.press_path.take();
        let Some((_, _, what, was_selected)) = press else { return };
        if what != h {
            return;
        }
        match h {
            Hot::Light(0) => unsafe {
                let _ = PostMessageW(self.hwnd, WM_CLOSE, WPARAM(0), LPARAM(0));
            },
            Hot::Light(1) => {
                let hwnd = self.hwnd;
                crate::defer(move || unsafe {
                    let _ = ShowWindow(hwnd, SW_MINIMIZE);
                });
            }
            Hot::Light(_) => self.toggle_zoom(),
            Hot::Back => self.go_back(),
            Hot::Fwd => self.go_fwd(),
            Hot::Up => self.go_up(),
            Hot::Refresh => self.refresh(),
            Hot::Crumb(i) => {
                if let Some((_, l)) = self.crumbs.get(i).cloned() {
                    if l != self.loc {
                        self.go(l, true);
                    }
                }
            }
            Hot::SearchClear => {
                self.search.set("");
                if let Loc::Search { root, .. } = self.loc.clone() {
                    self.go(Loc::Dir(root), true);
                } else {
                    self.rebuild_view();
                }
            }
            Hot::Side(i) => {
                if let Some(l) = self.side_target(i) {
                    self.go(l, true);
                } else if matches!(self.side[i].kind, SideKind::Trash) {
                    let _ = std::process::Command::new("explorer.exe").arg("shell:RecycleBinFolder").spawn();
                }
            }
            Hot::Cmd(id) => {
                if self.cmd_enabled(id) {
                    self.command(id);
                }
            }
            Hot::Head(k) => {
                let key = [Sort::Name, self.date_sort(), Sort::Type, Sort::Size][k as usize];
                if self.sort == key {
                    self.asc = !self.asc;
                } else {
                    self.sort = key;
                    self.asc = key == Sort::Name || key == Sort::Type;
                }
                self.sort_changed();
            }
            Hot::Row(v) => {
                // A plain click on an already selected item selects only it (multi-drag did not happen).
                let same = press_path.as_deref().map(|p| self.view.get(v).map(|&i| self.items[i].path.eq_ignore_ascii_case(p)).unwrap_or(false)).unwrap_or(false);
                if was_selected && same && !down(VK_CONTROL) && !down(VK_SHIFT) {
                    let only = self.selected_count() == 1;
                    self.select_only(v);
                    // Slow second click on the name starts renaming, like Finder and Explorer.
                    if only && self.focus == Focus::Content {
                        self.slow_click = press_path;
                        unsafe {
                            SetTimer(self.hwnd, T_SLOW, GetDoubleClickTime() + 50, None);
                        }
                    }
                }
            }
            _ => {}
        }
        self.ql_follow();
        self.inv();
    }

    fn kill_slow_click(&mut self) {
        if self.slow_click.take().is_some() {
            unsafe {
                let _ = KillTimer(self.hwnd, T_SLOW);
            }
        }
    }

    /// The slow second click renames only the item that was clicked, if it is still the one
    /// selected item.
    pub fn slow_click_timer(&mut self) {
        unsafe {
            let _ = KillTimer(self.hwnd, T_SLOW);
        }
        let Some(p) = self.slow_click.take() else { return };
        let paths = self.selected_paths();
        if paths.len() == 1 && paths[0].eq_ignore_ascii_case(&p) && self.focus == Focus::Content && self.active && self.press.is_none() {
            self.start_rename();
        }
    }

    fn toggle_zoom(&self) {
        let hwnd = self.hwnd;
        crate::defer(move || unsafe {
            let _ = ShowWindow(hwnd, if IsZoomed(hwnd).as_bool() { SW_RESTORE } else { SW_MAXIMIZE });
        });
    }

    pub fn double_click(&mut self, x: f32, y: f32) {
        self.kill_slow_click();
        match self.hit(x, y) {
            Hot::Row(v) => {
                self.select_only(v);
                self.open_selection();
            }
            Hot::Pc(i) => self.open_pc(i),
            Hot::Head(_) | Hot::Empty => {}
            Hot::None if y < self.s(TOP_H) => self.toggle_zoom(),
            _ => {}
        }
    }

    fn open_pc(&mut self, i: usize) {
        match self.pc.get(i).cloned() {
            Some(PcTile::Folder(_, p, _)) => self.go(Loc::Dir(p), true),
            Some(PcTile::Drive(d)) => self.go(Loc::Dir(d.root), true),
            None => {}
        }
    }

    pub fn right_click(&mut self, x: f32, y: f32) {
        let h = self.hit(x, y);
        self.kill_slow_click();
        self.commit_rename();
        let mut sp = POINT { x: x as i32, y: y as i32 };
        unsafe {
            let _ = windows::Win32::Graphics::Gdi::ClientToScreen(self.hwnd, &mut sp);
        }
        let items = match h {
            Hot::Row(v) => {
                if !self.view.get(v).map(|&i| self.sel[i]).unwrap_or(false) {
                    self.select_only(v);
                }
                self.set_focus(Focus::Content);
                self.item_menu()
            }
            Hot::Empty | Hot::Head(_) => {
                self.clear_sel();
                self.set_focus(Focus::Content);
                self.background_menu()
            }
            Hot::Pc(i) => {
                self.pc_sel = Some(i);
                vec![MItem::new(tr(T::Open), 60), MItem::new(tr(T::OpenNewWindow), 61), MItem::sep(), MItem::new(tr(T::GetInfo), 62)]
            }
            Hot::Side(i) => {
                if let Some(SideKind::Tag(_)) = self.side.get(i).map(|x| &x.kind) {
                    self.pc_sel = None;
                    vec![MItem::new(tr(T::Open), 70), MItem::new(tr(T::OpenNewWindow), 71), MItem::sep(), MItem::new(tr(T::RenameTag), 73)]
                } else if self.side_target(i).is_some() {
                    self.pc_sel = None;
                    vec![MItem::new(tr(T::Open), 70), MItem::new(tr(T::OpenNewWindow), 71), MItem::new(tr(T::GetInfo), 72)]
                } else {
                    Vec::new()
                }
            }
            _ => Vec::new(),
        };
        if let Hot::Side(i) = h {
            self.side_menu_target = Some(i);
        }
        self.inv();
        if !items.is_empty() {
            menu::show(self.hwnd, &self.theme, self.gfx.scale, items, sp.x, sp.y);
        }
    }

    fn item_menu(&mut self) -> Vec<MItem> {
        let paths = self.selected_paths();
        let single = paths.len() == 1;
        let one: Option<Item> = if single { self.view.iter().map(|&i| &self.items[i]).find(|it| it.path == paths[0]).cloned() } else { None };
        let mut m = vec![MItem::new(tr(T::Open), 1)];
        if let Some(it) = &one {
            if !it.dir {
                self.openwith = ops::handlers(&it.ext);
                let mut sub: Vec<MItem> = self.openwith.iter().enumerate().map(|(k, (ui, _))| MItem::new(ui, 100 + k as u32)).collect();
                if !sub.is_empty() {
                    sub.push(MItem::sep());
                }
                sub.push(MItem::new(tr(T::Other), 2));
                m.push(MItem::submenu(tr(T::OpenWith), sub));
            } else {
                m.push(MItem::new(tr(T::OpenNewWindow), 25));
            }
        }
        if single {
            m.push(MItem::new(tr(T::QuickLook), 24).key(&i18n::key("Space")));
            // pictures open in QuasarOS's Markup when QuasarOS runs
            if paths.first().map(|p| ops::markup_possible(p)).unwrap_or(false) {
                m.push(MItem::new(tr(T::Markup), 40));
            }
        }
        m.push(MItem::sep());
        m.push(MItem::new(tr(T::MoveToTrash), 3).key(&i18n::key("Del")));
        m.push(MItem::sep());
        m.push(MItem::new(tr(T::GetInfo), 4).key("Alt+Enter"));
        m.push(MItem::new(tr(T::Rename), 5).key("F2").off(!single));
        m.push(MItem::new(tr(T::Duplicate), 6).key(&i18n::key("Ctrl+D")));
        if matches!(self.loc, Loc::Dir(_)) && !paths.is_empty() {
            m.push(MItem::new(&f1(T::NewFolderWithItems, &i18n::int(paths.len() as u64)), 41).key(&i18n::key("Ctrl+Alt+N")));
        }
        m.push(MItem::new(tr(T::MakeAlias), 7));
        m.push(MItem::sep());
        m.push(MItem::new(tr(T::Cut), 8).key(&i18n::key("Ctrl+X")));
        let copy = if let Some(it) = &one { f1(T::CopyNamed, &self.display_name(it)) } else { f1(T::CopyItems, &i18n::int(paths.len() as u64)) };
        m.push(MItem::new(&copy, 9).key(&i18n::key("Ctrl+C")));
        m.push(MItem::new(tr(T::CopyPath), 11));
        m.push(MItem::sep());
        // colour tags: checked when every selected item has the colour
        let mut sub = Vec::new();
        for k in 0..TAG_NAMES.len() {
            let all = !paths.is_empty() && paths.iter().all(|p| tags::get(p) & (1 << k) != 0);
            let mut it = MItem::new(&tag_name(k), 300 + k as u32);
            it.checked = all;
            it.dot = Some(tags::COLORS[k]);
            sub.push(it);
        }
        m.push(MItem::submenu(tr(T::Tags), sub));
        m.push(MItem::sep());
        m.push(MItem::new(tr(T::MoreOptions), 12));
        m
    }

    fn background_menu(&mut self) -> Vec<MItem> {
        let dir = matches!(self.loc, Loc::Dir(_));
        let sort = |label: &str, id: u32, k: Sort| MItem::new(label, id).check(self.sort == k);
        vec![
            MItem::new(tr(T::NewFolder), 13).key(&i18n::key("Ctrl+Shift+N")).off(!dir),
            MItem::new(tr(T::NewTextDoc), 14).off(!dir),
            MItem::sep(),
            MItem::new(tr(T::GetInfo), 27).off(!dir),
            MItem::new(tr(T::PasteItem), 10).key(&i18n::key("Ctrl+V")).off(!dir || !ops::has_files()),
            MItem::sep(),
            MItem::submenu(
                tr(T::ViewMenu),
                vec![MItem::new(tr(T::AsList), 16).check(self.mode == Mode::List), MItem::new(tr(T::AsIcons), 17).check(self.mode == Mode::Icons)],
            ),
            MItem::submenu(
                tr(T::SortBy),
                vec![
                    sort(tr(T::ColName), 18, Sort::Name),
                    sort(tr(T::ColDate), 19, Sort::Date),
                    sort(tr(T::ColKind), 20, Sort::Type),
                    sort(tr(T::ColSize), 21, Sort::Size),
                    sort(tr(T::ColAdded), 28, Sort::Added),
                    MItem::sep(),
                    MItem::new(tr(T::Ascending), 22).check(self.asc),
                    MItem::new(tr(T::Descending), 23).check(!self.asc),
                ],
            ),
            MItem::sep(),
            MItem::new(tr(T::OpenTerminal), 15).off(!dir),
            MItem::new(tr(T::Refresh), 26).key("F5"),
            MItem::sep(),
            MItem::new(tr(T::MoreOptions), 12).off(!dir),
        ]
    }

    fn view_menu(&self) -> Vec<MItem> {
        vec![
            MItem::new(tr(T::AsList), 16).check(self.mode == Mode::List).key(&i18n::key("Ctrl+2")),
            MItem::new(tr(T::AsIcons), 17).check(self.mode == Mode::Icons).key(&i18n::key("Ctrl+1")),
            MItem::sep(),
            MItem::new(tr(T::HiddenItems), 30).check(self.show_hidden),
            MItem::new(tr(T::Extensions), 31).check(!self.hide_ext),
        ]
    }

    fn command(&mut self, id: u8) {
        let r = self.cmd_buttons().into_iter().find(|b| b.0 == id).map(|b| b.1).unwrap_or_default();
        let mut sp = POINT { x: r.left as i32, y: (r.bottom + self.s(4.0)) as i32 };
        unsafe {
            let _ = windows::Win32::Graphics::Gdi::ClientToScreen(self.hwnd, &mut sp);
        }
        match id {
            0 => menu::show(self.hwnd, &self.theme, self.gfx.scale, vec![MItem::new(tr(T::Folder), 13), MItem::new(tr(T::TextDoc), 14)], sp.x, sp.y),
            1 => self.on_menu(8),
            2 => self.on_menu(9),
            3 => self.on_menu(10),
            4 => self.on_menu(5),
            5 => self.on_menu(3),
            6 => {
                let mut m = self.background_menu();
                let sub = m.iter_mut().find(|i| i.text == tr(T::SortBy)).map(|i| std::mem::take(&mut i.sub)).unwrap_or_default();
                menu::show(self.hwnd, &self.theme, self.gfx.scale, sub, sp.x, sp.y);
            }
            7 => menu::show(self.hwnd, &self.theme, self.gfx.scale, self.view_menu(), sp.x, sp.y),
            8 => {
                if self.selected_count() > 0 {
                    self.on_menu(4)
                } else {
                    self.on_menu(27)
                }
            }
            9 => self.set_mode(Mode::List),
            10 => self.set_mode(Mode::Icons),
            _ => {}
        }
    }

    fn set_mode(&mut self, m: Mode) {
        self.mode = m;
        self.set_scroll(0.0);
        if let Some(c) = self.cursor {
            self.ensure_visible(c);
        }
        self.inv();
    }

    fn current_dir(&self) -> Option<String> {
        self.loc.dir().map(|s| s.to_string())
    }

    pub fn on_menu(&mut self, id: u32) {
        let paths = self.selected_paths();
        let dir = self.current_dir();
        let hwnd = self.hwnd;
        match id {
            300..=306 => {
                let k = (id - 300) as usize;
                let all = !paths.is_empty() && paths.iter().all(|p| tags::get(p) & (1 << k) != 0);
                tags::set(&paths, k, !all);
                if matches!(self.loc, Loc::Tag(_)) {
                    self.reload();
                }
                self.inv();
            }
            1 => self.open_selection(),
            2 => {
                if let Some(p) = paths.first().cloned() {
                    crate::defer(move || ops::open_with_dialog(hwnd, &p));
                }
            }
            100..=199 => {
                let k = (id - 100) as usize;
                if let (Some((_, name)), Some(p)) = (self.openwith.get(k).cloned(), paths.first()) {
                    let ext = p.rsplit('.').next().unwrap_or("").to_string();
                    let paths = paths.clone();
                    crate::defer(move || ops::open_with(&paths, &ext, &name));
                }
            }
            3 => {
                if !paths.is_empty() {
                    if down(VK_SHIFT) {
                        ops::run(self.hwnd, ops::Op::Delete(paths));
                    } else {
                        ops::run(self.hwnd, ops::Op::Recycle(paths));
                    }
                }
            }
            4 => {
                let paths = paths.clone();
                crate::defer(move || ops::properties(hwnd, &paths));
            }
            5 => self.start_rename(),
            6 => ops::run(self.hwnd, ops::Op::Duplicate(paths)),
            7 => ops::make_alias(&paths),
            8 => ops::set_files(&paths, true),
            9 => ops::set_files(&paths, false),
            10 => {
                if let (Some(d), Some((files, cut))) = (dir.clone(), ops::get_files(self.hwnd)) {
                    if cut {
                        ops::run(self.hwnd, ops::Op::Move(files, d));
                    } else {
                        ops::run(self.hwnd, ops::Op::Copy(files, d));
                    }
                }
            }
            11 => ops::set_text(self.hwnd, &paths.join("\r\n")),
            12 => {
                let mut p = POINT::default();
                unsafe {
                    let _ = GetCursorPos(&mut p);
                }
                let folder = dir.clone().unwrap_or_default();
                let paths = paths.clone();
                let ext = down(VK_SHIFT);
                crate::defer(move || ops::native_menu(hwnd, &folder, &paths, p.x, p.y, ext));
            }
            13 => {
                if let Some(d) = dir {
                    if let Some(p) = ops::new_folder(&d) {
                        self.pending_select = Some(p);
                        self.pending_rename = true;
                        self.reload();
                    }
                }
            }
            14 => {
                if let Some(d) = dir {
                    if let Some(p) = ops::new_text(&d) {
                        self.pending_select = Some(p);
                        self.pending_rename = true;
                        self.reload();
                    }
                }
            }
            15 => {
                if let Some(d) = dir {
                    ops::terminal(&d);
                }
            }
            41 => {
                // the folder is selected (not renamed at once: the items are still being moved in)
                if let (Some(d), true) = (dir, matches!(self.loc, Loc::Dir(_)) && !paths.is_empty()) {
                    let inside = paths.clone();   // a folder view lists only that folder's items
                    if !inside.is_empty() {
                        if let Some(f) = ops::new_folder_named(&d, tr(T::NewFolderItemsName)) {
                            ops::run(self.hwnd, ops::Op::Move(inside, f.clone()));
                            self.pending_select = Some(f);
                            self.reload();
                        }
                    }
                }
            }
            16 => self.set_mode(Mode::List),
            17 => self.set_mode(Mode::Icons),
            18..=21 | 28 => {
                self.sort = if id == 28 { Sort::Added } else { [Sort::Name, Sort::Date, Sort::Type, Sort::Size][(id - 18) as usize] };
                self.asc = matches!(self.sort, Sort::Name | Sort::Type);
                self.sort_changed();
            }
            22 => {
                self.asc = true;
                self.sort_changed();
            }
            23 => {
                self.asc = false;
                self.sort_changed();
            }
            25 => {
                for it in self.selected_items().iter().filter(|it| it.dir) {
                    ops::new_window(&it.path);
                }
            }
            24 => self.ql_open(),
            40 => {
                if let Some(p) = paths.first() {
                    ops::open_markup(self.hwnd, p);
                }
            }
            26 => self.refresh(),
            27 => {
                if let Some(d) = dir {
                    crate::defer(move || ops::properties(hwnd, &[d]));
                }
            }
            30 => {
                self.show_hidden = !self.show_hidden;
                self.reload();
            }
            31 => {
                self.hide_ext = !self.hide_ext;
                self.inv();
            }
            60 => {
                if let Some(i) = self.pc_sel {
                    self.open_pc(i);
                }
            }
            61 | 62 => {
                let target = match self.pc_sel.and_then(|i| self.pc.get(i).cloned()) {
                    Some(PcTile::Folder(_, p, _)) => Some(p),
                    Some(PcTile::Drive(d)) => Some(d.root),
                    None => None,
                };
                if let Some(p) = target {
                    if id == 61 {
                        ops::new_window(&p);
                    } else {
                        crate::defer(move || ops::properties(hwnd, &[p]));
                    }
                }
            }
            73 => {
                if let Some(i) = self.side_menu_target {
                    self.start_tag_rename(i);
                }
            }
            70..=72 => {
                let target = self.side_menu_target.and_then(|i| self.side_target(i));
                match (id, target) {
                    (70, Some(l)) => self.go(l, true),
                    (71, Some(Loc::Dir(p))) => ops::new_window(&p),
                    (72, Some(Loc::Dir(p))) => crate::defer(move || ops::properties(hwnd, &[p])),
                    _ => {}
                }
            }
            _ => {}
        }
        self.inv();
    }

    /// Opens the selection. Uses the listed folder flags (no disk access on the UI thread).
    fn open_selection(&mut self) {
        self.kill_slow_click();
        self.ql_close();
        let items = self.selected_items();
        if items.len() == 1 && items[0].dir {
            self.go(Loc::Dir(items[0].path.clone()), true);
            return;
        }
        let files: Vec<String> = items.iter().filter(|it| !it.dir).map(|it| it.path.clone()).collect();
        for it in items.iter().filter(|it| it.dir) {
            ops::new_window(&it.path);
        }
        if !files.is_empty() {
            let hwnd = self.hwnd;
            crate::defer(move || {
                for p in files {
                    ops::open(hwnd, &p);
                }
            });
        }
    }

    // ---- Rename ----------------------------------------------------------------------------
    fn start_rename(&mut self) {
        self.kill_slow_click();
        let items = self.selected_items();
        if items.len() != 1 || !matches!(self.loc, Loc::Dir(_) | Loc::Search { .. }) {
            return;
        }
        let paths = vec![items[0].path.clone()];
        let name = fsys::leaf(&paths[0]);
        self.rename_tag = None;
        self.rename = TextEdit::new(&name);
        if items[0].dir {
            self.rename.select_all();
        } else {
            self.rename.select_stem();
        }
        self.rename_path = paths[0].clone();
        if let Some(v) = self.view.iter().position(|&i| self.items[i].path == paths[0]) {
            self.ensure_visible(v);
        }
        self.set_focus(Focus::Rename);
    }

    /// Renaming a colour tag in the sidebar (Finder: right-click a tag, Rename).
    fn start_tag_rename(&mut self, side_index: usize) {
        let Some(SideKind::Tag(k)) = self.side.get(side_index).map(|x| x.kind.clone()) else { return };
        self.kill_slow_click();
        self.rename = TextEdit::new(&tag_name(k));
        self.rename.select_all();
        self.rename_path.clear();
        self.rename_tag = Some(k);
        self.set_focus(Focus::Rename);
    }

    fn commit_rename(&mut self) {
        if self.focus != Focus::Rename {
            return;
        }
        self.set_focus(Focus::Content);
        if let Some(k) = self.rename_tag.take() {
            let new = self.rename.string().trim().to_string();
            // the colour's own name (in any UI language) means "no own name"
            let own = TAG_NAMES.get(k).map(|t| tr(*t).to_string()).unwrap_or_default();
            tags::set_name(k, if new == own { "" } else { &new });
            self.build_side();
            if matches!(self.loc, Loc::Tag(t) if t as usize == k) {
                self.go(Loc::Tag(k as u8), false);
            }
            self.inv();
            return;
        }
        let new = self.rename.string().trim().to_string();
        let old = fsys::leaf(&self.rename_path);
        if new.is_empty() || new == old || new.contains(['\\', '/', ':', '*', '?', '"', '<', '>', '|']) {
            return;
        }
        if let Some(dir) = fsys::parent(&self.rename_path) {
            let target = if dir.ends_with('\\') { format!("{dir}{new}") } else { format!("{dir}\\{new}") };
            self.pending_select = Some(target);
        }
        ops::run(self.hwnd, ops::Op::Rename(self.rename_path.clone(), new));
    }

    fn set_focus(&mut self, f: Focus) {
        self.focus = f;
        self.caret_on = true;
        unsafe {
            if f == Focus::Content {
                let _ = KillTimer(self.hwnd, T_CARET);
            } else {
                SetTimer(self.hwnd, T_CARET, 530, None);
            }
        }
        self.inv();
    }

    pub fn caret_tick(&mut self) {
        self.caret_on = !self.caret_on;
        self.inv();
    }

    // ---- Keyboard --------------------------------------------------------------------------
    fn edit_mut(&mut self) -> Option<&mut TextEdit> {
        match self.focus {
            Focus::Path => Some(&mut self.path_edit),
            Focus::Search => Some(&mut self.search),
            Focus::Rename => Some(&mut self.rename),
            Focus::Content => None,
        }
    }

    pub fn key(&mut self, vk: VIRTUAL_KEY, alt: bool) -> bool {
        if menu::key(vk) {
            return true;
        }
        if !matches!(vk, VK_SHIFT | VK_CONTROL | VK_MENU) {
            self.kill_slow_click();
        }
        // Quick Look: Space opens and closes, Esc closes, arrows move the selection (below)
        if self.focus == Focus::Content && !alt {
            if self.ql.is_some() || self.ql_pending {
                if vk == VK_SPACE || vk == VK_ESCAPE {
                    self.eat_space = vk == VK_SPACE;
                    self.ql_close();
                    return true;
                }
            } else if vk == VK_SPACE && !down(VK_CONTROL) && self.typed.is_empty() && self.selected_count() > 0 {
                self.eat_space = true;
                self.ql_open();
                return true;
            }
        }
        // AltGr is Ctrl+Alt too: it types characters (Polish "ą", Czech "@"), it is no shortcut
        let ctrl = down(VK_CONTROL) && !down(VK_RMENU);
        let shift = down(VK_SHIFT);
        // global shortcuts
        if alt {
            match vk {
                VK_LEFT => self.go_back(),
                VK_RIGHT => self.go_fwd(),
                VK_UP => self.go_up(),
                VK_RETURN => self.on_menu(4),
                VK_D => self.mouse_down(self.path_rect().left + self.s(20.0), self.path_rect().top + self.s(10.0)),
                _ => return false,
            }
            return true;
        }
        if ctrl {
            match vk {
                VK_N if down(VK_MENU) => {
                    // Ctrl+Alt+N arrives as WM_KEYDOWN (not SYSKEYDOWN): new folder with the selection
                    if self.focus == Focus::Content {
                        self.on_menu(41);
                    }
                    return true;
                }
                VK_L => {
                    let p = self.path_rect();
                    self.press = None;
                    self.mouse_down(p.left + self.s(20.0), p.top + self.s(10.0));
                    return true;
                }
                VK_F | VK_E => {
                    self.search.select_all();
                    self.set_focus(Focus::Search);
                    return true;
                }
                VK_N if shift => {
                    self.on_menu(13);
                    return true;
                }
                VK_N => {
                    ops::new_window(self.current_dir().as_deref().unwrap_or("::pc"));
                    return true;
                }
                VK_W => {
                    unsafe {
                        let _ = PostMessageW(self.hwnd, WM_CLOSE, WPARAM(0), LPARAM(0));
                    }
                    return true;
                }
                VK_1 => {
                    self.set_mode(Mode::Icons);
                    return true;
                }
                VK_2 => {
                    self.set_mode(Mode::List);
                    return true;
                }
                _ => {}
            }
        }
        if vk == VK_F5 {
            self.refresh();
            return true;
        }
        if let Some(focus_edit) = self.edit_mut().is_some().then_some(()) {
            let _ = focus_edit;
            match vk {
                VK_ESCAPE => {
                    if self.focus == Focus::Search {
                        self.search.set("");
                        self.rebuild_view();
                    }
                    self.set_focus(Focus::Content);
                }
                VK_RETURN => match self.focus {
                    Focus::Path => {
                        let p = self.path_edit.string().trim().trim_matches('"').to_string();
                        let p = std::env::var("USERPROFILE").map(|h| if p.starts_with('~') { p.replacen('~', &h, 1) } else { p.clone() }).unwrap_or(p);
                        self.set_focus(Focus::Content);
                        if p.is_empty() || p.eq_ignore_ascii_case("dieser pc") || p.eq_ignore_ascii_case("this pc") || p == tr(T::ThisPc) {
                            self.go(Loc::Pc, true);
                        } else {
                            // The check can hang on network paths: do it on a worker thread.
                            self.path_token += 1;
                            let token = self.path_token;
                            let tx = self.tx.clone();
                            let hw = self.hwnd.0 as isize;
                            std::thread::spawn(move || {
                                let probe = if p.len() == 2 && p.ends_with(':') { format!("{p}\\") } else { p.clone() };
                                let dir = fsys::is_dir(&probe);
                                let exists = dir || fsys::exists(&probe);
                                let _ = tx.send(Data::PathChecked { token, path: p, dir, exists });
                                post(hw, WM_DATA);
                            });
                        }
                    }
                    Focus::Search => {
                        let q = self.search.string();
                        if let (false, Some(root)) = (q.trim().is_empty(), self.current_dir().or_else(|| match &self.loc {
                            Loc::Search { root, .. } => Some(root.clone()),
                            _ => None,
                        })) {
                            self.go(Loc::Search { root, query: q.trim().to_string() }, true);
                            self.search.set(&q);
                        }
                    }
                    Focus::Rename => self.commit_rename(),
                    Focus::Content => {}
                },
                _ => {
                    if ctrl && (vk == VK_C || vk == VK_X || vk == VK_V) {
                        let hwnd = self.hwnd;
                        let e = self.edit_mut().unwrap();
                        if vk == VK_V {
                            if let Some(t) = ops::get_text(hwnd) {
                                e.insert(&t);
                            }
                        } else {
                            let s = if vk == VK_X { e.cut() } else { e.selected_text() };
                            if !s.is_empty() {
                                ops::set_text(hwnd, &s);
                            }
                        }
                    } else {
                        let e = self.edit_mut().unwrap();
                        if !e.key(vk, ctrl, shift) {
                            return false;
                        }
                    }
                    if self.focus == Focus::Search {
                        self.rebuild_view();
                    }
                }
            }
            self.caret_on = true;
            self.inv();
            return true;
        }
        // content keys
        if matches!(self.loc, Loc::Pc) {
            let n = self.pc.len();
            match vk {
                VK_RIGHT | VK_DOWN => self.pc_sel = Some(self.pc_sel.map(|i| (i + 1).min(n.saturating_sub(1))).unwrap_or(0)),
                VK_LEFT | VK_UP => self.pc_sel = Some(self.pc_sel.map(|i| i.saturating_sub(1)).unwrap_or(0)),
                VK_RETURN => {
                    if let Some(i) = self.pc_sel {
                        self.open_pc(i);
                    }
                }
                VK_BACK => self.go_back(),
                _ => return false,
            }
            self.inv();
            return true;
        }
        let n = self.view.len();
        let cols = if self.list_mode() { 1 } else { self.cols() };
        let page = (((self.content().bottom - self.rows_top()) / self.s(if self.list_mode() { ROW_H } else { TILE_H })) as usize).max(1) * cols;
        let cur = self.cursor;
        let mv = |app: &mut App, to: usize| {
            if n == 0 {
                return;
            }
            let to = to.min(n - 1);
            if shift {
                app.select_range(to, ctrl);
            } else if ctrl {
                app.cursor = Some(to);
            } else {
                app.select_only(to);
            }
            app.ensure_visible(to);
        };
        match vk {
            VK_DOWN => mv(self, cur.map(|c| c + cols).unwrap_or(0)),
            VK_UP => mv(self, cur.map(|c| c.saturating_sub(cols)).unwrap_or(0)),
            VK_RIGHT if cols > 1 => mv(self, cur.map(|c| c + 1).unwrap_or(0)),
            VK_LEFT if cols > 1 => mv(self, cur.map(|c| c.saturating_sub(1)).unwrap_or(0)),
            VK_HOME => mv(self, 0),
            VK_END => mv(self, n.saturating_sub(1)),
            VK_NEXT => mv(self, cur.map(|c| c + page).unwrap_or(0)),
            VK_PRIOR => mv(self, cur.map(|c| c.saturating_sub(page)).unwrap_or(0)),
            VK_RETURN => self.open_selection(),
            VK_BACK => self.go_back(),
            VK_DELETE => self.on_menu(3),
            VK_F2 => self.start_rename(),
            VK_ESCAPE => {
                if !self.search.text.is_empty() {
                    self.search.set("");
                    self.rebuild_view();
                } else {
                    self.clear_sel();
                }
            }
            VK_A if ctrl => self.select_all(),
            VK_C if ctrl => self.on_menu(9),
            VK_X if ctrl => self.on_menu(8),
            VK_V if ctrl => self.on_menu(10),
            VK_D if ctrl => self.on_menu(6),
            VK_APPS => {
                let r = self.cursor.map(|c| self.item_rect(c)).unwrap_or(self.content());
                self.right_click(r.left + self.s(40.0), (r.top + r.bottom) / 2.0);
            }
            _ => return false,
        }
        self.ql_follow();
        self.inv();
        true
    }

    pub fn char(&mut self, c: u16) {
        if c == 32 && std::mem::take(&mut self.eat_space) {
            return;
        }
        if c < 32 {
            return;
        }
        if let Some(e) = self.edit_mut() {
            e.char(c);
            self.caret_on = true;
            if self.focus == Focus::Search {
                self.rebuild_view();
            }
            self.inv();
            return;
        }
        if down(VK_CONTROL) {
            return;
        }
        // type-ahead: jump to the first name starting with the typed text
        self.typed.push(char::from_u32(c as u32).unwrap_or(' '));
        unsafe {
            SetTimer(self.hwnd, T_TYPE, 900, None);
        }
        let q = self.typed.to_lowercase();
        if let Some(v) = (0..self.view.len()).find(|&v| self.display_name(&self.items[self.view[v]]).to_lowercase().starts_with(&q)) {
            self.select_only(v);
            self.ensure_visible(v);
        }
        self.inv();
    }

    pub fn typed_timeout(&mut self) {
        unsafe {
            let _ = KillTimer(self.hwnd, T_TYPE);
        }
        self.typed.clear();
    }

    pub fn timer(&mut self, id: usize) {
        match id {
            T_ANIM => self.anim_tick(),
            T_CARET => self.caret_tick(),
            T_RELOAD => self.reload(),
            T_SETTINGS => self.settings_tick(),
            T_TYPE => self.typed_timeout(),
            T_SLOW => self.slow_click_timer(),
            T_TIP => self.tip_timer(),
            T_RENDER => self.render_tick(),
            _ => {}
        }
    }

    /// A message was skipped because the App was busy further up the stack: catch up.
    pub fn sync_after_reentry(&mut self) {
        let mut rc = RECT::default();
        unsafe {
            let _ = GetClientRect(self.hwnd, &mut rc);
        }
        let (w, h) = ((rc.right - rc.left) as u32, (rc.bottom - rc.top) as u32);
        if w as f32 != self.w || h as f32 != self.h {
            self.resize(w, h);
        }
        self.inv();
    }

    // ---- Scrolling ------------------------------------------------------------------------
    /// Wheel over the sidebar scrolls the sidebar, anywhere else the content. Notched wheels
    /// glide, touchpads track with inertia, both rubber-band at the ends.
    pub fn wheel(&mut self, delta: i32, x: f32, y: f32) {
        self.kill_slow_click();
        self.hide_tip();
        // "scroll inactive windows" off: the wheel comes here although the pointer is over the
        // Quick Look panel
        if let Some(q) = self.ql.as_mut() {
            if q.is_window() {
                let mut p = POINT { x: x as i32, y: y as i32 };
                let mut r = RECT::default();
                unsafe {
                    let _ = windows::Win32::Graphics::Gdi::ClientToScreen(self.hwnd, &mut p);
                    let _ = GetWindowRect(q.frame, &mut r);
                }
                if p.x >= r.left && p.x < r.right && p.y >= r.top && p.y < r.bottom {
                    q.wheel(delta);
                    return;
                }
            }
        }
        let step = self.s(ROW_H) * 3.0;
        if x < self.s(SIDE_W) && y >= self.s(TOP_H) {
            let (m, v) = (self.side_max(), self.side_view());
            self.side_sc.wheel(delta, step, m, v);
            self.side_scroll = self.side_sc.pos;
        } else {
            let c = self.content();
            let (m, v) = (self.max_scroll(), c.bottom - c.top);
            self.sc.wheel(delta, step, m, v);
            self.scroll = self.sc.pos;
            if self.marquee.is_some() {
                self.update_marquee();
            }
        }
        self.start_anim();
        self.inv();
    }

    fn start_anim(&self) {
        unsafe {
            SetTimer(self.hwnd, T_ANIM, 8, None);
        }
    }

    fn set_scroll(&mut self, v: f32) {
        self.sc.set(v);
        self.scroll = v;
    }

    pub fn anim_tick(&mut self) {
        let c = self.content();
        let a = self.sc.tick(self.max_scroll(), c.bottom - c.top);
        self.scroll = self.sc.pos;
        let b = self.side_sc.tick(self.side_max(), self.side_view());
        self.side_scroll = self.side_sc.pos;
        // the sidebar scroll bar shows for a moment after scrolling
        let linger = self.side_sc.last_move.elapsed().as_millis() < 900 || self.sc.last_move.elapsed().as_millis() < 900;
        if !a && !b && !linger {
            unsafe {
                let _ = KillTimer(self.hwnd, T_ANIM);
            }
        }
        self.inv();
    }

    fn side_view(&self) -> f32 {
        self.h - self.s(TOP_H + 4.0)
    }

    fn side_max(&self) -> f32 {
        let mut total = 0.0;
        for (i, sd) in self.side.iter().enumerate() {
            total += if matches!(sd.kind, SideKind::Header) { self.s(if i == 0 { 22.0 } else { 34.0 }) } else { self.s(28.0) };
        }
        (total + self.s(12.0) - self.side_view()).max(0.0)
    }

    // ---- Window events --------------------------------------------------------------------
    pub fn resize(&mut self, w: u32, h: u32) {
        self.w = w as f32;
        self.h = h as f32;
        self.gfx.resize(w, h);
        self.clamp_scroll();
        self.side_sc.limit(self.side_max());
        self.side_scroll = self.side_sc.pos;
        self.inv();
    }

    pub fn set_scale(&mut self, scale: f32) {
        self.gfx = Gfx::new(scale);
        self.icons.clear();
        self.update_label_widths();
        self.inv();
    }

    pub fn activate(&mut self, on: bool) {
        self.active = on;
        if !on {
            menu::close_all();
            self.hide_tip();
        } else {
            // a language change in the QuasarOS settings applies when the window comes back
            self.apply_language();
        }
        self.inv();
    }

    pub fn settings_tick(&mut self) {
        if self.render.is_some() {
            return;
        }
        let stamp = crate::theme::quasar_settings_path().and_then(|p| std::fs::metadata(p).ok()).and_then(|m| m.modified().ok());
        if stamp != self.settings_stamp {
            self.settings_stamp = stamp;
            self.reload_theme();
            self.apply_language();
        }
    }

    fn update_label_widths(&mut self) {
        let sc = self.gfx.scale.max(0.1);
        for (k, t) in [T::New, T::Sort, T::View].into_iter().enumerate() {
            self.label_w[k] = self.gfx.text_w(tr(t), self.s(13.0), Weight::Regular) / sc;
        }
    }

    /// Re-reads `language` from settings.ini and rebuilds every text if it changed.
    pub fn apply_language(&mut self) {
        let l = i18n::from_settings();
        self.set_language(l);
    }

    fn set_language(&mut self, l: i18n::Lang) {
        if l == i18n::lang() {
            return;
        }
        i18n::set_lang(l);
        self.types.clear();
        self.update_label_widths();
        self.build_side();
        self.build_crumbs();
        self.update_title();
        self.scan_drives();
        if matches!(self.loc, Loc::Pc) {
            self.start_load(false);
        }
        if self.sort == Sort::Type {
            self.rebuild_view();
        }
        self.inv();
    }

    // ---- Tooltips (icon-only toolbar buttons) ---------------------------------------------
    fn tip_text(h: Hot) -> Option<String> {
        let t = match h {
            Hot::Back => T::Back,
            Hot::Fwd => T::Forward,
            Hot::Up => T::Enclosing,
            Hot::Refresh => T::Refresh,
            Hot::Cmd(1) => T::Cut,
            Hot::Cmd(2) => T::Copy,
            Hot::Cmd(3) => T::Paste,
            Hot::Cmd(4) => T::Rename,
            Hot::Cmd(5) => T::MoveToTrash,
            Hot::Cmd(8) => T::GetInfo,
            Hot::Cmd(9) => T::AsList,
            Hot::Cmd(10) => T::AsIcons,
            _ => return None,
        };
        Some(tr(t).to_string())
    }

    fn update_tip(&mut self) {
        let h = self.hot;
        if self.tip.map(|t| t.0) == Some(h) {
            return;
        }
        let was_shown = self.tip.map(|t| t.1).unwrap_or(false);
        self.tip = None;
        unsafe {
            let _ = KillTimer(self.hwnd, T_TIP);
        }
        if Self::tip_text(h).is_some() && self.press.is_none() {
            // moving between buttons while a tip shows switches at once, like macOS
            self.tip = Some((h, was_shown));
            if !was_shown {
                unsafe {
                    SetTimer(self.hwnd, T_TIP, 700, None);
                }
            }
        }
        if was_shown {
            self.inv();
        }
    }

    fn hide_tip(&mut self) {
        if self.tip.take().map(|t| t.1).unwrap_or(false) {
            self.inv();
        }
        unsafe {
            let _ = KillTimer(self.hwnd, T_TIP);
        }
    }

    fn tip_timer(&mut self) {
        unsafe {
            let _ = KillTimer(self.hwnd, T_TIP);
        }
        if let Some(t) = self.tip.as_mut() {
            t.1 = true;
            self.inv();
        }
    }

    fn hot_rect(&self, h: Hot) -> Option<Rect> {
        match h {
            Hot::Back => Some(self.nav_rect(0)),
            Hot::Fwd => Some(self.nav_rect(1)),
            Hot::Up => Some(self.nav_rect(2)),
            Hot::Refresh => Some(self.refresh_rect()),
            Hot::Cmd(id) => self.cmd_buttons().into_iter().find(|b| b.0 == id).map(|b| b.1),
            _ => None,
        }
    }

    fn paint_tip(&self, t: &Theme) {
        let Some((h, true)) = self.tip else { return };
        let (Some(text), Some(r)) = (Self::tip_text(h), self.hot_rect(h)) else { return };
        let g = &self.gfx;
        let s = |v: f32| v * g.scale;
        let tw = g.text_w(&text, s(12.0), Weight::Regular) + s(16.0);
        let th = s(22.0);
        let cx = (r.left + r.right) / 2.0;
        let x = (cx - tw / 2.0).clamp(s(4.0), (self.w - tw - s(4.0)).max(s(4.0)));
        let y = r.bottom + s(6.0);
        let tr_ = rect(x, y, tw, th);
        g.fill_rr(rect(x, y + s(1.0), tw, th), s(5.0), rgba(0.0, 0.0, 0.0, 0.18));
        g.fill_rr(tr_, s(5.0), t.menu_bg);
        g.stroke_rr(tr_, s(5.0), t.menu_border, 1.0);
        g.text(&text, tr_, s(12.0), Weight::Regular, t.text, Align::Center);
    }

    pub fn reload_theme(&mut self) {
        let t = Theme::load();
        if t.dark != self.theme.dark || t.accent_index != self.theme.accent_index {
            self.theme = t;
            self.inv();
        }
    }

    pub fn devices_changed(&mut self) {
        self.scan_drives();
        if matches!(self.loc, Loc::Pc) {
            self.start_load(false);
        }
        self.inv();
    }

    /// Drop target support: folder under a client point.
    pub fn drop_target_at(&mut self, x: f32, y: f32) -> Option<String> {
        if x < self.s(SIDE_W) {
            if y < self.s(TOP_H) {
                return None;
            }
            for (r, i) in self.side_rows() {
                if inside(&r, x, y) {
                    return match self.side_target(i) {
                        Some(Loc::Dir(p)) => Some(p),
                        _ => None,
                    };
                }
            }
            return None;
        }
        if matches!(self.loc, Loc::Pc) {
            // the tile rects are from the last paint: the tiles can have changed since
            for (i, r) in self.pc_rects.iter().enumerate() {
                if inside(r, x, y) {
                    return match self.pc.get(i) {
                        Some(PcTile::Folder(_, p, _)) => Some(p.clone()),
                        Some(PcTile::Drive(d)) => Some(d.root.clone()),
                        None => None,
                    };
                }
            }
            return None;
        }
        if let Some(v) = self.item_at(x, y) {
            let it = &self.items[self.view[v]];
            if it.dir {
                return Some(it.path.clone());
            }
        }
        if inside(&self.content(), x, y) {
            return self.current_dir();
        }
        None
    }

    pub fn drop_hover(&mut self, on: bool, x: f32, y: f32) {
        self.drop_active = on;
        if on {
            self.hot = self.hit(x, y);
            self.drop_row = match self.item_at(x, y) {
                Some(v) if self.items[self.view[v]].dir => Some(v),
                _ => None,
            };
        } else {
            self.drop_row = None;
            self.hot = Hot::None;
        }
        self.inv();
    }

    /// Selects this path once its folder has loaded (start with a file argument).
    pub fn select_after_load(&mut self, path: &str) {
        self.pending_select = Some(path.to_string());
    }

    pub fn save_prefs(&self) {
        // remember the view mode for the next window (skipped if settings.ini cannot be read)
        crate::theme::write_setting("filesMode", if self.mode == Mode::Icons { "1" } else { "0" });
    }
}

// ---- Free drawing helpers ------------------------------------------------------------------
fn edit_draw(g: &Gfx, e: &TextEdit, r: Rect, size: f32, t: &Theme, caret_on: bool) -> f32 {
    let s = e.string();
    let (a, b) = e.sel();
    if a != b {
        let x0 = g.caret_x(&s, size, Weight::Regular, a);
        let x1 = g.caret_x(&s, size, Weight::Regular, b);
        g.fill(ltrb(r.left + x0, r.top + 4.0 * g.scale, (r.left + x1).min(r.right), r.bottom - 4.0 * g.scale), with_alpha(t.accent, 0.35));
    }
    g.text(&s, r, size, Weight::Regular, t.text, Align::Left);
    let cx = r.left + g.caret_x(&s, size, Weight::Regular, e.caret);
    if caret_on && a == b {
        g.fill(ltrb(cx, r.top + 5.0 * g.scale, cx + 1.5 * g.scale, r.bottom - 5.0 * g.scale), t.accent);
    }
    cx
}

fn has_assoc(ext: &str) -> bool {
    let mut buf = [0u16; 260];
    let mut n = buf.len() as u32;
    unsafe {
        AssocQueryStringW(
            ASSOCF_NOTRUNCATE,
            ASSOCSTR_FRIENDLYAPPNAME,
            &HSTRING::from(format!(".{ext}")),
            None,
            PWSTR(buf.as_mut_ptr()),
            &mut n,
        )
        .is_ok()
    }
}

fn draw_icon(g: &Gfx, icons: &mut IconCache, assoc: &mut HashMap<String, bool>, glyphs: &HashMap<String, Glyph>, it: &Item, r: Rect, dark: bool) {
    let px = (r.right - r.left).round() as u32;
    if it.dir {
        let gl = glyphs.get(&it.path.to_lowercase()).copied().unwrap_or(Glyph::None);
        icons::folder(g, r, gl);
        return;
    }
    let cat = icons::category(&it.ext);
    let bucket = if px <= 24 { 32 } else if px <= 48 { 64 } else { 128 };
    if cat.image {
        let key = format!("t:{}:{}:{bucket}", it.path, it.mtime);
        if let Some(b) = icons.get(&key, &it.path, bucket.max(64), true) {
            icons::thumbnail(g, r, &b);
            return;
        }
        icons::document(g, r, &cat, None);
        return;
    }
    if cat.app {
        let key = format!("a:{}:{}:{bucket}", it.path, it.mtime);
        let b = icons.get(&key, &it.path, bucket, false);
        icons::app_plate(g, r, b.as_ref(), dark);
        return;
    }
    // Documents of apps show the app's icon on the page (like macOS document icons).
    let plain = matches!(cat.color, 0x5856D6) || matches!(it.ext.as_str(), "txt" | "log" | "md" | "ini" | "cfg" | "") || px < 28;
    let inner = if plain {
        None
    } else {
        let known = *assoc.entry(it.ext.clone()).or_insert_with(|| has_assoc(&it.ext));
        if known {
            let key = format!("e:{}:64", it.ext);
            icons.get(&key, &it.path, 64, false)
        } else {
            None
        }
    };
    icons::document(g, r, &cat, inner.as_ref());
}

fn cmd_glyph(g: &Gfx, id: u8, cx: f32, cy: f32, c: Color) {
    let s = |v: f32| v * g.scale;
    let w = s(1.5);
    match id {
        0 => {
            g.line(cx - s(6.0), cy, cx + s(6.0), cy, c, s(1.7));
            g.line(cx, cy - s(6.0), cx, cy + s(6.0), c, s(1.7));
        }
        1 => {
            g.stroke_circle(cx - s(3.5), cy + s(4.5), s(2.5), c, w);
            g.stroke_circle(cx + s(3.5), cy + s(4.5), s(2.5), c, w);
            g.line(cx - s(2.0), cy + s(2.5), cx + s(4.0), cy - s(7.0), c, w);
            g.line(cx + s(2.0), cy + s(2.5), cx - s(4.0), cy - s(7.0), c, w);
        }
        2 => {
            g.stroke_rr(ltrb(cx - s(6.0), cy - s(3.5), cx + s(2.5), cy + s(7.0)), s(2.0), c, w);
            g.stroke_rr(ltrb(cx - s(2.5), cy - s(7.0), cx + s(6.0), cy + s(3.5)), s(2.0), c, w);
        }
        3 => {
            g.stroke_rr(ltrb(cx - s(6.0), cy - s(5.5), cx + s(6.0), cy + s(7.5)), s(2.0), c, w);
            g.fill_rr(ltrb(cx - s(3.0), cy - s(7.5), cx + s(3.0), cy - s(3.5)), s(1.2), c);
        }
        4 => {
            g.line(cx - s(6.0), cy + s(6.0), cx + s(5.0), cy - s(5.0), c, s(2.4));
            g.line(cx - s(6.5), cy + s(6.5), cx - s(4.5), cy + s(6.0), c, w);
            g.line(cx - s(6.0), cy + s(7.5), cx + s(6.5), cy + s(7.5), c, s(1.2));
        }
        5 => {
            g.line(cx - s(6.5), cy - s(5.0), cx + s(6.5), cy - s(5.0), c, w);
            g.line(cx - s(2.5), cy - s(7.0), cx + s(2.5), cy - s(7.0), c, w);
            g.stroke_rr(ltrb(cx - s(5.0), cy - s(5.0), cx + s(5.0), cy + s(7.5)), s(1.8), c, w);
            g.line(cx - s(1.7), cy - s(2.0), cx - s(1.7), cy + s(4.5), c, s(1.2));
            g.line(cx + s(1.7), cy - s(2.0), cx + s(1.7), cy + s(4.5), c, s(1.2));
        }
        6 => {
            g.line(cx - s(3.0), cy - s(6.0), cx - s(3.0), cy + s(6.0), c, w);
            g.line(cx - s(6.0), cy - s(3.0), cx - s(3.0), cy - s(6.0), c, w);
            g.line(cx, cy - s(3.0), cx - s(3.0), cy - s(6.0), c, w);
            g.line(cx + s(3.0), cy - s(6.0), cx + s(3.0), cy + s(6.0), c, w);
            g.line(cx + s(6.0), cy + s(3.0), cx + s(3.0), cy + s(6.0), c, w);
            g.line(cx, cy + s(3.0), cx + s(3.0), cy + s(6.0), c, w);
        }
        7 | 9 => {
            for k in 0..3 {
                let y = cy - s(4.5) + k as f32 * s(4.5);
                g.fill_circle(cx - s(5.5), y, s(1.1), c);
                g.line(cx - s(2.5), y, cx + s(6.5), y, c, w);
            }
        }
        8 => {
            g.stroke_circle(cx, cy, s(7.0), c, w);
            g.line(cx, cy - s(0.5), cx, cy + s(4.0), c, s(1.7));
            g.fill_circle(cx, cy - s(3.5), s(1.1), c);
        }
        10 => {
            for i in 0..2 {
                for j in 0..2 {
                    g.stroke_rr(rect(cx - s(6.5) + i as f32 * s(7.0), cy - s(6.5) + j as f32 * s(7.0), s(6.0), s(6.0)), s(1.5), c, w);
                }
            }
        }
        _ => {}
    }
}

// ---- Quick Look -------------------------------------------------------------------------------
impl App {
    /// Item Quick Look shows: the cursor row if it is selected, else the first selected one.
    fn ql_target(&self) -> Option<usize> {
        if let Some(c) = self.cursor {
            if self.view.get(c).map(|&i| self.sel[i]).unwrap_or(false) {
                return Some(c);
            }
        }
        self.view.iter().position(|&i| self.sel[i])
    }

    fn icon_rect(&self, v: usize) -> Rect {
        let r = self.item_rect(v);
        if self.list_mode() {
            let isz = self.s(18.0);
            rect(r.left + self.s(8.0), r.top + (self.s(ROW_H) - isz) / 2.0, isz, isz)
        } else {
            let isz = self.s(64.0);
            rect(r.left + (r.right - r.left - isz) / 2.0, r.top + self.s(6.0), isz, isz)
        }
    }

    /// Screen rect of a row's icon, if it is visible (Quick Look zooms out of it).
    fn icon_screen_rect(&self, v: usize) -> Option<RECT> {
        let r = self.icon_rect(v);
        let c = self.content();
        if r.bottom < self.rows_top() || r.top > c.bottom {
            return None;
        }
        let mut p = POINT { x: r.left as i32, y: r.top as i32 };
        unsafe {
            let _ = windows::Win32::Graphics::Gdi::ClientToScreen(self.hwnd, &mut p);
        }
        Some(RECT { left: p.x, top: p.y, right: p.x + (r.right - r.left).round() as i32, bottom: p.y + (r.bottom - r.top).round() as i32 })
    }

    pub fn ql_open(&mut self) {
        if matches!(self.loc, Loc::Pc) || self.ql.is_some() || self.ql_pending {
            return;
        }
        let Some(v) = self.ql_target() else { return };
        let item = self.items[self.view[v]].clone();
        if self.render.is_some() {
            let (w, h) = QuickLook::preferred_size(&item, 1.0, None, 1920.0, 1040.0);
            self.ql = Some(Box::new(QuickLook::offscreen(item, self.hwnd, w as u32, h as u32)));
            return;
        }
        let from = self.icon_screen_rect(v);
        let main = self.hwnd;
        let scale = self.gfx.scale;
        self.ql_pending = true;
        // creating the windows sends messages: no App borrow while that happens
        crate::defer(move || {
            let q = QuickLook::open(item, main, scale, from);
            crate::with_app(|a| {
                a.ql_pending = false;
                if let Some(q) = q {
                    a.ql = Some(Box::new(q));
                    a.ql_follow();
                }
            });
        });
    }

    /// Zooms the panel back into the item's icon (or shrinks it when the icon is not visible).
    pub fn ql_close(&mut self) {
        let to = self.ql.as_ref().and_then(|q| self.view_pos(&q.item.path)).and_then(|v| self.icon_screen_rect(v));
        if let Some(q) = self.ql.as_mut() {
            if q.is_window() {
                if !q.closing() {
                    q.begin_close(to);
                }
            } else {
                q.destroy();
                self.ql = None;
            }
        }
    }

    pub fn ql_destroy(&mut self) {
        if let Some(mut q) = self.ql.take() {
            q.destroy();
        }
    }

    pub fn ql_tick(&mut self) {
        if let Some(q) = self.ql.as_mut() {
            if !q.tick() {
                q.destroy();
                self.ql = None;
            }
        }
    }

    /// The panel follows the selection (arrow keys, clicks).
    pub fn ql_follow(&mut self) {
        let Some(q) = self.ql.as_ref() else { return };
        if q.closing() {
            return;
        }
        let Some(v) = self.ql_target() else { return };
        let item = self.items[self.view[v]].clone();
        if !item.path.eq_ignore_ascii_case(&q.item.path) {
            if let Some(q) = self.ql.as_mut() {
                q.show_item(item);
            }
        }
    }

    pub fn on_ql_data(&mut self) {
        if let Some(q) = self.ql.as_mut() {
            q.pump();
        }
    }

    pub fn ql_handler_ready(&mut self, gen: u64, res: std::result::Result<(IPreviewHandler, HWND), String>) {
        match self.ql.as_mut() {
            Some(q) => q.handler_ready(gen, res),
            None => {
                if let Ok((ph, host)) = res {
                    unsafe {
                        let _ = ph.Unload();
                        let _ = DestroyWindow(host);
                    }
                }
            }
        }
    }

    pub fn ql_paint(&mut self) {
        let t = self.theme.clone();
        if let Some(q) = self.ql.as_mut() {
            q.paint(&t);
        }
    }

    pub fn ql_layout(&mut self) {
        if let Some(q) = self.ql.as_mut() {
            q.layout_children();
            q.invalidate();
        }
    }

    pub fn ql_canvas_resized(&mut self, w: u32, h: u32) {
        if let Some(q) = self.ql.as_mut() {
            q.gfx.resize(w, h);
            q.invalidate();
        }
    }

    pub fn ql_caption_at(&self, x: f32, y: f32) -> bool {
        self.ql.as_ref().map(|q| q.is_caption(x, y)).unwrap_or(false)
    }

    pub fn ql_hover(&mut self, x: f32, y: f32) {
        if let Some(q) = self.ql.as_mut() {
            let h = if x < 0.0 { QlHot::None } else { q.hit(x, y) };
            if h != q.hot {
                q.hot = h;
                q.invalidate();
            }
        }
    }

    pub fn ql_click(&mut self, x: f32, y: f32) {
        let Some(q) = self.ql.as_mut() else { return };
        match q.hit(x, y) {
            QlHot::Close => self.ql_close(),
            QlHot::Summarize => q.summarize(),
            QlHot::SummaryClose => q.close_summary(),
            QlHot::Markup => {
                let p = q.item.path.clone();
                self.ql_close();
                ops::open_markup(self.hwnd, &p);
            }
            QlHot::CopyText => {
                // the preview stays open; QuasarOS answers in the Dynamic Island
                let p = q.item.path.clone();
                ops::live_text(self.hwnd, &p);
            }
            QlHot::OpenWith => {
                let it = q.item.clone();
                self.ql_close();
                if it.dir {
                    self.go(Loc::Dir(it.path), true);
                } else {
                    let hwnd = self.hwnd;
                    crate::defer(move || ops::open(hwnd, &it.path));
                }
            }
            _ => {}
        }
    }

    pub fn ql_wheel(&mut self, d: i32) {
        if let Some(q) = self.ql.as_mut() {
            q.wheel(d);
        }
    }

    // ---- Headless render (--render) -------------------------------------------------------
    pub fn start_render(&mut self, out: String, w: u32, h: u32, acts: Vec<String>) {
        self.gfx = Gfx::offscreen(w, h, 1.0);
        self.resize(w, h);
        self.update_label_widths();
        self.render = Some(Render { out, acts, step: 0, started: std::time::Instant::now(), wait_until: None, phase: 0 });
        unsafe {
            SetTimer(self.hwnd, T_RENDER, 150, None);
        }
    }

    fn render_action(&mut self, a: &str) {
        let (cmd, arg) = a.split_once(':').unwrap_or((a, ""));
        match cmd {
            "icons" => self.set_mode(Mode::Icons),
            "list" => self.set_mode(Mode::List),
            "select" => {
                if let Some(v) = (0..self.view.len()).find(|&v| self.items[self.view[v]].name.eq_ignore_ascii_case(arg)) {
                    self.select_only(v);
                    self.ensure_visible(v);
                }
            }
            "ql" => self.ql_open(),
            "selectadd" => {
                if let Some(v) = (0..self.view.len()).find(|&v| self.items[self.view[v]].name.eq_ignore_ascii_case(arg)) {
                    let i = self.view[v];
                    self.sel[i] = true;
                }
            }
            "menu" => {
                if let Ok(id) = arg.parse::<u32>() {
                    self.on_menu(id);
                }
            }
            "tagrename" => {
                let k: usize = arg.parse().unwrap_or(0);
                if let Some(i) = self.side.iter().position(|x| matches!(x.kind, SideKind::Tag(t) if t == k)) {
                    self.start_tag_rename(i);
                }
            }
            "settext" => {
                if self.focus == Focus::Rename {
                    self.rename = TextEdit::new(arg);
                }
            }
            "summarize" => {
                if let Some(q) = self.ql.as_mut() {
                    q.summarize();
                }
            }
            "key" => {
                if let Ok(vk) = u16::from_str_radix(arg.trim_start_matches("0x"), 16) {
                    self.key(VIRTUAL_KEY(vk), false);
                }
            }
            "wheel" => {
                let c = self.content();
                let (x, y) = if arg.starts_with("side") { (self.s(60.0), self.s(300.0)) } else { ((c.left + c.right) / 2.0, (c.top + c.bottom) / 2.0) };
                let d: i32 = arg.trim_start_matches("side").trim_start_matches(',').parse().unwrap_or(-120);
                self.wheel(d, x, y);
            }
            "wait" => {
                let ms: u64 = arg.parse().unwrap_or(500);
                if let Some(r) = self.render.as_mut() {
                    r.wait_until = Some(std::time::Instant::now() + std::time::Duration::from_millis(ms));
                }
            }
            "lang" => {
                let l = match arg {
                    "de" => i18n::Lang::De,
                    "ru" => i18n::Lang::Ru,
                    "zh" => i18n::Lang::Zh,
                    "hi" => i18n::Lang::Hi,
                    "ar" => i18n::Lang::Ar,
                    _ => i18n::Lang::En,
                };
                self.set_language(l);
            }
            "pc" => self.go(Loc::Pc, true),
            "tag" => {
                if let Ok(n) = arg.parse::<u32>() {
                    self.on_menu(300 + n.min(6));
                }
            }
            "recent" => self.go(Loc::Recent, true),
            "tagview" => {
                if let Ok(n) = arg.parse::<u8>() {
                    self.go(Loc::Tag(n.min(6)), true);
                }
            }
            "search" => {
                self.search.set(arg);
                self.rebuild_view();
            }
            "tip" => {
                if let Ok(n) = arg.parse::<u8>() {
                    self.hot = Hot::Cmd(n);
                    self.tip = Some((Hot::Cmd(n), true));
                }
            }
            _ => {}
        }
    }

    fn render_tick(&mut self) {
        let now = std::time::Instant::now();
        let Some(r) = self.render.as_ref() else { return };
        let elapsed = r.started.elapsed().as_secs_f32();
        if self.loading && elapsed < 8.0 {
            return;
        }
        if let Some(u) = r.wait_until {
            if now < u {
                return;
            }
            self.render.as_mut().unwrap().wait_until = None;
        }
        let r = self.render.as_ref().unwrap();
        if r.step < r.acts.len() {
            let a = r.acts[r.step].clone();
            self.render.as_mut().unwrap().step += 1;
            self.render_action(&a);
            return;
        }
        // let Quick Look finish loading (and a requested summary stream)
        if let Some(q) = &self.ql {
            let ai_wait = q.kind == crate::quicklook::Kind::Text && !q.ai_checked;
            if (q.loading() || ai_wait || !q.summary_done()) && elapsed < 240.0 {
                return;
            }
        }
        let phase = self.render.as_ref().unwrap().phase;
        if phase == 0 {
            // first paint requests icons and thumbnails; the real picture comes a bit later
            self.paint();
            if let Some(q) = self.ql.as_mut() {
                let t = self.theme.clone();
                q.paint(&t);
            }
            let r = self.render.as_mut().unwrap();
            r.phase = 1;
            r.wait_until = Some(now + std::time::Duration::from_millis(1500));
            return;
        }
        let out = self.render.as_ref().unwrap().out.clone();
        self.paint();
        let ok = self.gfx.save_png(&out);
        let mut log = format!("main={} {}\n", ok, out);
        if let Some(q) = self.ql.as_mut() {
            let t = self.theme.clone();
            q.paint(&t);
            let qo = out.replace(".png", ".ql.png");
            let ok = q.gfx.save_png(&qo);
            log.push_str(&format!("quicklook={} {} kind={:?} ai_ready={} handler={} handler_error={:?}\n", ok, qo, q.kind, q.ai_ready, q.handler_active(), q.handler_error));
            let sum = q.summary_text();
            if !sum.is_empty() {
                log.push_str(&format!("summary:\n{sum}\n"));
            }
        }
        let _ = std::fs::write(out.replace(".png", ".txt"), log);
        unsafe {
            let _ = KillTimer(self.hwnd, T_RENDER);
            PostQuitMessage(0);
        }
    }
}

// ---- colour tags (tags.rs) ------------------------------------------------------------
const TAG_NAMES: [T; tags::COUNT] = [T::TagRed, T::TagOrange, T::TagYellow, T::TagGreen, T::TagBlue, T::TagPurple, T::TagGrey];

fn tag_name(i: usize) -> String {
    tags::name(i).unwrap_or_else(|| TAG_NAMES.get(i).map(|t| tr(*t).to_string()).unwrap_or_default())
}

/// Small overlapping dots, one per colour, starting at x (centre of the first dot).
fn draw_tag_dots(g: &Gfx, bits: u8, x: f32, cy: f32, s: f32, on_accent: bool) {
    let mut cx = x;
    for k in 0..tags::COUNT {
        if bits & (1 << k) == 0 {
            continue;
        }
        g.fill_circle(cx, cy, 4.6 * s, if on_accent { hex(0xFFFFFF, 1.0) } else { hex(0xFFFFFF, 0.9) });
        g.fill_circle(cx, cy, 3.6 * s, hex(tags::COLORS[k], 1.0));
        cx += 7.0 * s;
    }
}
