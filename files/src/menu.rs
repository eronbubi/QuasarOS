// macOS-style popup menus (own windows so they can leave the main window). The root menu keeps
// the mouse capture and routes input to whichever menu is under the pointer.
use crate::gfx::*;
use crate::theme::*;
use std::cell::{Cell, RefCell};
use windows::core::*;
use windows::Win32::Foundation::*;
use windows::Win32::Graphics::Dwm::*;
use windows::Win32::Graphics::Gdi::*;
use windows::Win32::System::LibraryLoader::GetModuleHandleW;
use windows::Win32::UI::Input::KeyboardAndMouse::*;
use windows::Win32::UI::WindowsAndMessaging::*;

pub const WM_MENU_CMD: u32 = WM_APP + 30;

#[derive(Clone, Default)]
pub struct MItem {
    pub text: String,
    pub id: u32,
    pub sep: bool,
    pub disabled: bool,
    pub checked: bool,
    pub shortcut: String,
    pub sub: Vec<MItem>,
    /// a coloured dot before the text (colour tags), 0xRRGGBB
    pub dot: Option<u32>,
}

impl MItem {
    pub fn new(text: &str, id: u32) -> MItem {
        MItem { text: text.into(), id, ..Default::default() }
    }
    pub fn sep() -> MItem {
        MItem { sep: true, ..Default::default() }
    }
    pub fn off(mut self, disabled: bool) -> MItem {
        self.disabled = disabled;
        self
    }
    pub fn check(mut self, on: bool) -> MItem {
        self.checked = on;
        self
    }
    pub fn key(mut self, k: &str) -> MItem {
        self.shortcut = k.into();
        self
    }
    pub fn submenu(text: &str, sub: Vec<MItem>) -> MItem {
        MItem { text: text.into(), sub, ..Default::default() }
    }
}

struct MenuWin {
    hwnd: HWND,
    items: Vec<MItem>,
    gfx: Gfx,
    rc: RECT,
    rows: Vec<(f32, f32)>,
    hover: Option<usize>,
    open_sub: Option<usize>,
}

thread_local! {
    static STACK: RefCell<Vec<MenuWin>> = const { RefCell::new(Vec::new()) };
    static OWNER: Cell<isize> = const { Cell::new(0) };
    static THEME: RefCell<Option<Theme>> = const { RefCell::new(None) };
    static SCALE: Cell<f32> = const { Cell::new(1.0) };
    static CLOSING: Cell<bool> = const { Cell::new(false) };
}

const CLASS: PCWSTR = w!("QuasarFilesMenu");

fn register() {
    thread_local!(static DONE: Cell<bool> = const { Cell::new(false) });
    if DONE.with(|d| d.get()) {
        return;
    }
    unsafe {
        let wc = WNDCLASSEXW {
            cbSize: std::mem::size_of::<WNDCLASSEXW>() as u32,
            style: CS_DROPSHADOW,
            lpfnWndProc: Some(proc_),
            hInstance: GetModuleHandleW(None).unwrap().into(),
            hCursor: LoadCursorW(None, IDC_ARROW).unwrap_or_default(),
            lpszClassName: CLASS,
            ..Default::default()
        };
        RegisterClassExW(&wc);
    }
    DONE.with(|d| d.set(true));
}

fn s(v: f32) -> f32 {
    v * SCALE.with(|c| c.get())
}

fn layout(items: &[MItem], g: &Gfx) -> (Vec<(f32, f32)>, f32, f32) {
    let mut rows = Vec::new();
    let mut y = s(5.0);
    let mut maxw: f32 = 0.0;
    let mut maxk: f32 = 0.0;
    let mut anysub = false;
    for it in items {
        let h = if it.sep { s(11.0) } else { s(22.0) };
        rows.push((y, h));
        y += h;
        if !it.sep {
            maxw = maxw.max(g.text_w(&it.text, s(13.0), Weight::Regular) + if it.dot.is_some() { s(19.0) } else { 0.0 });
            if !it.shortcut.is_empty() {
                maxk = maxk.max(g.text_w(&it.shortcut, s(13.0), Weight::Regular));
            }
            anysub |= !it.sub.is_empty();
        }
    }
    let w = (s(26.0) + maxw + if maxk > 0.0 { maxk + s(30.0) } else { s(18.0) } + if anysub { s(16.0) } else { 0.0 }).max(s(190.0));
    (rows, w.ceil(), (y + s(5.0)).ceil())
}

fn create(items: Vec<MItem>, x: i32, y: i32, owner: HWND, flip_left_of: Option<i32>) -> Option<MenuWin> {
    register();
    let mut g = Gfx::new(SCALE.with(|c| c.get()));
    let (rows, w, h) = layout(&items, &g);
    let (w, h) = (w as i32, h as i32);
    // keep on the monitor
    let mon = unsafe { MonitorFromPoint(POINT { x, y }, MONITOR_DEFAULTTONEAREST) };
    let mut mi = MONITORINFO { cbSize: std::mem::size_of::<MONITORINFO>() as u32, ..Default::default() };
    unsafe {
        let _ = GetMonitorInfoW(mon, &mut mi);
    }
    let wa = mi.rcWork;
    let mut x = x;
    let mut y = y;
    if x + w > wa.right {
        x = match flip_left_of {
            Some(l) => l - w,
            None => wa.right - w,
        };
    }
    if y + h > wa.bottom {
        y = (wa.bottom - h).max(wa.top);
    }
    x = x.max(wa.left);
    let hwnd = unsafe {
        CreateWindowExW(
            WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
            CLASS,
            w!(""),
            WS_POPUP,
            x,
            y,
            w,
            h,
            owner,
            None,
            GetModuleHandleW(None).unwrap(),
            None,
        )
        .ok()?
    };
    unsafe {
        let pref = DWMWCP_ROUND;
        let _ = DwmSetWindowAttribute(hwnd, DWMWA_WINDOW_CORNER_PREFERENCE, &pref as *const _ as *const _, 4);
    }
    g.ensure(hwnd);
    let _ = &mut g;
    Some(MenuWin { hwnd, items, gfx: g, rc: RECT { left: x, top: y, right: x + w, bottom: y + h }, rows, hover: None, open_sub: None })
}

pub fn show(owner: HWND, theme: &Theme, scale: f32, items: Vec<MItem>, x: i32, y: i32) {
    close_all();
    OWNER.with(|o| o.set(owner.0 as isize));
    THEME.with(|t| *t.borrow_mut() = Some(theme.clone()));
    SCALE.with(|c| c.set(scale));
    let Some(m) = create(items, x, y, owner, None) else { return };
    let h = m.hwnd;
    STACK.with(|st| st.borrow_mut().push(m));
    unsafe {
        let _ = ShowWindow(h, SW_SHOWNOACTIVATE);
        SetCapture(h);
    }
}

pub fn is_open() -> bool {
    STACK.with(|st| !st.borrow().is_empty())
}

pub fn close_all() {
    CLOSING.with(|c| c.set(true));
    let wins: Vec<HWND> = STACK.with(|st| st.borrow_mut().drain(..).map(|m| m.hwnd).collect());
    unsafe {
        let _ = ReleaseCapture();
        for h in wins.into_iter().rev() {
            let _ = DestroyWindow(h);
        }
    }
    CLOSING.with(|c| c.set(false));
}

fn close_from(level: usize) {
    let wins: Vec<HWND> = STACK.with(|st| {
        let mut st = st.borrow_mut();
        if level >= st.len() {
            return Vec::new();
        }
        let v: Vec<HWND> = st.drain(level..).map(|m| m.hwnd).collect();
        if let Some(p) = st.get_mut(level.wrapping_sub(1)) {
            p.open_sub = None;
        }
        v
    });
    for h in wins {
        unsafe {
            let _ = DestroyWindow(h);
        }
    }
}

fn activate(id: u32) {
    let owner = HWND(OWNER.with(|o| o.get()) as *mut _);
    close_all();
    unsafe {
        let _ = PostMessageW(owner, WM_MENU_CMD, WPARAM(id as usize), LPARAM(0));
    }
}

fn open_sub(level: usize, idx: usize) {
    let (items, x, y, left) = STACK.with(|st| {
        let st = st.borrow();
        let m = &st[level];
        let (ry, _) = m.rows[idx];
        (m.items[idx].sub.clone(), m.rc.right - s(4.0) as i32, m.rc.top + ry as i32 - s(5.0) as i32, m.rc.left + s(4.0) as i32)
    });
    close_from(level + 1);
    let owner = HWND(OWNER.with(|o| o.get()) as *mut _);
    let Some(c) = create(items, x, y, owner, Some(left)) else { return };
    let h = c.hwnd;
    STACK.with(|st| {
        let mut st = st.borrow_mut();
        st[level].open_sub = Some(idx);
        st.push(c);
    });
    unsafe {
        let _ = ShowWindow(h, SW_SHOWNOACTIVATE);
    }
}

fn menu_at(p: POINT) -> Option<usize> {
    STACK.with(|st| {
        let st = st.borrow();
        (0..st.len()).rev().find(|&i| {
            let r = st[i].rc;
            p.x >= r.left && p.x < r.right && p.y >= r.top && p.y < r.bottom
        })
    })
}

fn row_at(level: usize, p: POINT) -> Option<usize> {
    STACK.with(|st| {
        let st = st.borrow();
        let m = &st[level];
        let ly = (p.y - m.rc.top) as f32;
        m.rows.iter().position(|&(y, h)| ly >= y && ly < y + h).filter(|&i| !m.items[i].sep)
    })
}

fn invalidate(level: usize) {
    STACK.with(|st| {
        if let Some(m) = st.borrow().get(level) {
            unsafe {
                let _ = InvalidateRect(m.hwnd, None, false);
            }
        }
    });
}

fn mouse_move(p: POINT) {
    let Some(level) = menu_at(p) else { return };
    let row = row_at(level, p);
    let (changed, has_sub, open) = STACK.with(|st| {
        let mut st = st.borrow_mut();
        let m = &mut st[level];
        let changed = m.hover != row;
        m.hover = row;
        let has_sub = row.map(|r| !m.items[r].sub.is_empty() && !m.items[r].disabled).unwrap_or(false);
        (changed, has_sub, m.open_sub)
    });
    if changed {
        invalidate(level);
        if let Some(r) = row {
            if has_sub {
                if open != Some(r) {
                    open_sub(level, r);
                }
            } else if open.is_some() {
                close_from(level + 1);
                invalidate(level);
            }
        }
    }
}

fn mouse_up(p: POINT) {
    let Some(level) = menu_at(p) else { return };
    let Some(row) = row_at(level, p) else { return };
    let (id, disabled, sub) = STACK.with(|st| {
        let st = st.borrow();
        let it = &st[level].items[row];
        (it.id, it.disabled, !it.sub.is_empty())
    });
    if disabled {
        return;
    }
    if sub {
        open_sub(level, row);
        return;
    }
    activate(id);
}

pub fn key(vk: VIRTUAL_KEY) -> bool {
    if !is_open() {
        return false;
    }
    let level = STACK.with(|st| st.borrow().len() - 1);
    let step = |dir: i32| {
        STACK.with(|st| {
            let mut st = st.borrow_mut();
            let m = &mut st[level];
            let n = m.items.len() as i32;
            let mut i = m.hover.map(|h| h as i32).unwrap_or(if dir > 0 { -1 } else { n });
            for _ in 0..n {
                i = (i + dir).rem_euclid(n);
                if !m.items[i as usize].sep && !m.items[i as usize].disabled {
                    m.hover = Some(i as usize);
                    break;
                }
            }
        });
        invalidate(level);
    };
    match vk {
        VK_DOWN => step(1),
        VK_UP => step(-1),
        VK_ESCAPE | VK_LEFT => {
            if level == 0 {
                if vk == VK_ESCAPE {
                    close_all();
                }
            } else {
                close_from(level);
                invalidate(level - 1);
            }
        }
        VK_RIGHT | VK_RETURN => {
            let (h, sub, id, dis) = STACK.with(|st| {
                let st = st.borrow();
                let m = &st[level];
                match m.hover {
                    Some(h) => (Some(h), !m.items[h].sub.is_empty(), m.items[h].id, m.items[h].disabled),
                    None => (None, false, 0, true),
                }
            });
            if let Some(h) = h {
                if sub {
                    open_sub(level, h);
                    STACK.with(|st| {
                        if let Some(c) = st.borrow_mut().last_mut() {
                            c.hover = c.items.iter().position(|i| !i.sep && !i.disabled);
                        }
                    });
                } else if vk == VK_RETURN && !dis {
                    activate(id);
                }
            }
        }
        _ => {}
    }
    true
}

fn paint(hwnd: HWND) {
    let theme = THEME.with(|t| t.borrow().clone());
    let Some(t) = theme else { return };
    STACK.with(|st| {
        let mut st = st.borrow_mut();
        let Some(m) = st.iter_mut().find(|m| m.hwnd == hwnd) else { return };
        if !m.gfx.ensure(hwnd) {
            return;
        }
        let g = &m.gfx;
        let w = (m.rc.right - m.rc.left) as f32;
        unsafe {
            g.rt().BeginDraw();
            g.rt().Clear(Some(&t.menu_bg));
        }
        for (i, it) in m.items.iter().enumerate() {
            let (y, h) = m.rows[i];
            if it.sep {
                g.fill(rect(s(10.0), y + h / 2.0 - 0.5, w - s(20.0), 1.0), t.sep);
                continue;
            }
            let hot = m.hover == Some(i) && !it.disabled || (m.open_sub == Some(i));
            if hot {
                g.fill_rr(ltrb(s(5.0), y, w - s(5.0), y + h), s(5.0), t.accent);
            }
            let c = if hot { hex(0xFFFFFF, 1.0) } else if it.disabled { t.text3 } else { t.text };
            if it.checked {
                g.text("\u{2713}", ltrb(s(9.0), y, s(24.0), y + h), s(12.0), Weight::Semibold, c, Align::Left);
            }
            let tx = if let Some(col) = it.dot {
                g.fill_circle(s(31.0), y + h / 2.0, s(5.5), hex(col, 1.0));
                if hot {
                    g.stroke_circle(s(31.0), y + h / 2.0, s(5.5), hex(0xFFFFFF, 0.9), s(1.2));
                }
                s(43.0)
            } else {
                s(24.0)
            };
            g.text(&it.text, ltrb(tx, y, w - s(16.0), y + h), s(13.0), Weight::Regular, c, Align::Left);
            if !it.shortcut.is_empty() {
                g.text(&it.shortcut, ltrb(s(24.0), y, w - s(12.0), y + h), s(13.0), Weight::Regular, if hot { c } else { t.text2 }, Align::Right);
            }
            if !it.sub.is_empty() {
                let cx = w - s(15.0);
                let cy = y + h / 2.0;
                g.line(cx - s(3.0), cy - s(4.0), cx + s(1.0), cy, c, s(1.6));
                g.line(cx + s(1.0), cy, cx - s(3.0), cy + s(4.0), c, s(1.6));
            }
        }
        unsafe {
            if g.rt().EndDraw(None, None).is_err() {
                m.gfx.drop_target();
            }
        }
    });
}

extern "system" fn proc_(hwnd: HWND, msg: u32, wp: WPARAM, lp: LPARAM) -> LRESULT {
    unsafe {
        match msg {
            WM_PAINT => {
                let mut ps = PAINTSTRUCT::default();
                BeginPaint(hwnd, &mut ps);
                paint(hwnd);
                let _ = EndPaint(hwnd, &ps);
                LRESULT(0)
            }
            WM_MOUSEACTIVATE => LRESULT(MA_NOACTIVATE as isize),
            WM_MOUSEMOVE => {
                let mut p = POINT::default();
                let _ = GetCursorPos(&mut p);
                mouse_move(p);
                LRESULT(0)
            }
            WM_LBUTTONDOWN | WM_RBUTTONDOWN => {
                let mut p = POINT::default();
                let _ = GetCursorPos(&mut p);
                if menu_at(p).is_none() {
                    close_all();
                }
                LRESULT(0)
            }
            WM_LBUTTONUP | WM_RBUTTONUP => {
                let mut p = POINT::default();
                let _ = GetCursorPos(&mut p);
                mouse_up(p);
                LRESULT(0)
            }
            WM_CAPTURECHANGED => {
                if !CLOSING.with(|c| c.get()) {
                    // Another window took the mouse (Alt+Tab, Start menu): close.
                    let root = STACK.with(|st| st.borrow().first().map(|m| m.hwnd));
                    if root == Some(hwnd) && HWND(lp.0 as *mut _) != hwnd {
                        close_all();
                    }
                }
                LRESULT(0)
            }
            WM_ERASEBKGND => LRESULT(1),
            _ => DefWindowProcW(hwnd, msg, wp, lp),
        }
    }
}
