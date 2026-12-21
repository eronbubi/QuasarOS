// Dateien - the QuasarOS file manager.
// Usage: QuasarFiles.exe [folder or file]   (no argument: "This PC")
//        QuasarFiles.exe --render out.png [--size 1120x700] [--do action ...] [folder]
//        renders the window headless into a PNG (nothing is shown), see App::render_tick.
#![windows_subsystem = "windows"]

mod ai;
mod app;
mod droptarget;
mod edit;
mod fsys;
mod gfx;
mod i18n;
mod icons;
mod menu;
mod ops;
mod quicklook;
mod scroll;
mod tags;
mod theme;

use app::App;
use std::cell::{Cell, RefCell};
use std::collections::VecDeque;
use windows::core::*;
use windows::Win32::Foundation::*;
use windows::Win32::Graphics::Dwm::*;
use windows::Win32::Graphics::Gdi::*;
use windows::Win32::System::LibraryLoader::GetModuleHandleW;
use windows::Win32::System::Ole::*;
use windows::Win32::UI::Controls::{MARGINS, WM_MOUSELEAVE};
use windows::Win32::UI::HiDpi::*;
use windows::Win32::UI::Input::KeyboardAndMouse::*;
use windows::Win32::UI::Shell::*;
use windows::Win32::UI::WindowsAndMessaging::*;

thread_local! {
    static APP: Cell<*mut App> = const { Cell::new(std::ptr::null_mut()) };
    static BUSY: Cell<bool> = const { Cell::new(false) };
    static SKIPPED: Cell<bool> = const { Cell::new(false) };
    static DEFERRED: RefCell<VecDeque<Box<dyn FnOnce()>>> = RefCell::new(VecDeque::new());
}

/// Runs `f` with the App. While an App method is already running further up the stack (a
/// message sent synchronously from inside it), there is no second `&mut App`: the call is
/// skipped and the window is synchronised once the outer call returns.
pub fn with_app<R>(f: impl FnOnce(&mut App) -> R) -> Option<R> {
    let p = APP.with(|a| a.get());
    if p.is_null() {
        return None;
    }
    if BUSY.with(|b| b.get()) {
        SKIPPED.with(|s| s.set(true));
        return None;
    }
    struct Reset;
    impl Drop for Reset {
        fn drop(&mut self) {
            BUSY.with(|b| b.set(false));
        }
    }
    BUSY.with(|b| b.set(true));
    let _r = Reset;
    Some(f(unsafe { &mut *p }))
}

/// Queues work that runs a modal loop (drag and drop, shell menus, dialogs, shell execute).
/// It runs after the current message handler has returned, so no App borrow is alive while
/// the modal loop dispatches messages back into the window.
pub fn defer(f: impl FnOnce() + 'static) {
    DEFERRED.with(|d| d.borrow_mut().push_back(Box::new(f)));
}

pub fn run_deferred() {
    if BUSY.with(|b| b.get()) {
        return;
    }
    if SKIPPED.with(|s| s.replace(false)) {
        with_app(|a| a.sync_after_reentry());
    }
    loop {
        let f = DEFERRED.with(|d| d.borrow_mut().pop_front());
        match f {
            Some(f) => f(),
            None => break,
        }
    }
}

fn xy(lp: LPARAM) -> (f32, f32) {
    ((lp.0 & 0xFFFF) as u16 as i16 as f32, ((lp.0 >> 16) & 0xFFFF) as u16 as i16 as f32)
}

fn drop_target_at(_hwnd: HWND, x: i32, y: i32) -> Option<String> {
    with_app(|a| a.drop_target_at(x as f32, y as f32)).flatten()
}

fn frame_size(hwnd: HWND) -> i32 {
    unsafe {
        let dpi = GetDpiForWindow(hwnd);
        GetSystemMetricsForDpi(SM_CXFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi)
    }
}

extern "system" fn wndproc(hwnd: HWND, msg: u32, wp: WPARAM, lp: LPARAM) -> LRESULT {
    let r = handle(hwnd, msg, wp, lp);
    run_deferred();
    r
}

fn handle(hwnd: HWND, msg: u32, wp: WPARAM, lp: LPARAM) -> LRESULT {
    unsafe {
        if let Some(r) = ops::ctx_menu_msg_filter(msg, wp, lp) {
            return r;
        }
        match msg {
            WM_NCCALCSIZE => {
                if wp.0 != 0 {
                    if IsZoomed(hwnd).as_bool() {
                        let p = &mut *(lp.0 as *mut NCCALCSIZE_PARAMS);
                        let f = frame_size(hwnd);
                        p.rgrc[0].left += f;
                        p.rgrc[0].top += f;
                        p.rgrc[0].right -= f;
                        p.rgrc[0].bottom -= f;
                    }
                    return LRESULT(0);
                }
            }
            WM_NCHITTEST => {
                let mut p = POINT { x: (lp.0 & 0xFFFF) as u16 as i16 as i32, y: ((lp.0 >> 16) & 0xFFFF) as u16 as i16 as i32 };
                let _ = ScreenToClient(hwnd, &mut p);
                let mut rc = RECT::default();
                let _ = GetClientRect(hwnd, &mut rc);
                if !IsZoomed(hwnd).as_bool() {
                    let scale = GetDpiForWindow(hwnd) as f32 / 96.0;
                    let b = (6.0 * scale) as i32;
                    let (l, t, r, bo) = (p.x < b, p.y < b, p.x >= rc.right - b, p.y >= rc.bottom - b);
                    let ht = match (l, t, r, bo) {
                        (true, true, _, _) => HTTOPLEFT,
                        (_, true, true, _) => HTTOPRIGHT,
                        (true, _, _, true) => HTBOTTOMLEFT,
                        (_, _, true, true) => HTBOTTOMRIGHT,
                        (true, _, _, _) => HTLEFT,
                        (_, _, true, _) => HTRIGHT,
                        (_, true, _, _) => HTTOP,
                        (_, _, _, true) => HTBOTTOM,
                        _ => HTNOWHERE,
                    };
                    if ht != HTNOWHERE {
                        return LRESULT(ht as isize);
                    }
                }
                if with_app(|a| a.caption_at(p.x as f32, p.y as f32)).unwrap_or(false) {
                    return LRESULT(HTCAPTION as isize);
                }
                return LRESULT(HTCLIENT as isize);
            }
            WM_NCACTIVATE => return DefWindowProcW(hwnd, msg, wp, LPARAM(-1)),
            WM_ACTIVATE => {
                with_app(|a| a.activate((wp.0 & 0xFFFF) as u32 != WA_INACTIVE));
            }
            WM_SIZE => {
                with_app(|a| a.resize((lp.0 & 0xFFFF) as u32, ((lp.0 >> 16) & 0xFFFF) as u32));
                return LRESULT(0);
            }
            WM_GETMINMAXINFO => {
                let mm = &mut *(lp.0 as *mut MINMAXINFO);
                let s = GetDpiForWindow(hwnd) as f32 / 96.0;
                mm.ptMinTrackSize = POINT { x: (720.0 * s) as i32, y: (420.0 * s) as i32 };
                return LRESULT(0);
            }
            WM_DPICHANGED => {
                with_app(|a| a.set_scale((wp.0 & 0xFFFF) as f32 / 96.0));
                let r = &*(lp.0 as *const RECT);
                let _ = SetWindowPos(hwnd, None, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
                return LRESULT(0);
            }
            WM_PAINT => {
                let mut ps = PAINTSTRUCT::default();
                BeginPaint(hwnd, &mut ps);
                with_app(|a| a.paint());
                let _ = EndPaint(hwnd, &ps);
                return LRESULT(0);
            }
            WM_ERASEBKGND => return LRESULT(1),
            WM_MOUSEMOVE => {
                let mut tme = TRACKMOUSEEVENT { cbSize: std::mem::size_of::<TRACKMOUSEEVENT>() as u32, dwFlags: TME_LEAVE, hwndTrack: hwnd, dwHoverTime: 0 };
                let _ = TrackMouseEvent(&mut tme);
                let (x, y) = xy(lp);
                with_app(|a| a.mouse_move(x, y));
                return LRESULT(0);
            }
            WM_MOUSELEAVE => {
                with_app(|a| a.mouse_leave());
                return LRESULT(0);
            }
            WM_LBUTTONDOWN => {
                let _ = SetFocus(hwnd);
                let (x, y) = xy(lp);
                with_app(|a| a.mouse_down(x, y));
                return LRESULT(0);
            }
            WM_LBUTTONUP => {
                let (x, y) = xy(lp);
                with_app(|a| a.mouse_up(x, y));
                return LRESULT(0);
            }
            WM_LBUTTONDBLCLK => {
                let (x, y) = xy(lp);
                with_app(|a| a.double_click(x, y));
                return LRESULT(0);
            }
            WM_RBUTTONUP => {
                let (x, y) = xy(lp);
                with_app(|a| a.right_click(x, y));
                return LRESULT(0);
            }
            WM_MOUSEWHEEL => {
                let d = ((wp.0 >> 16) & 0xFFFF) as u16 as i16 as i32;
                let mut p = POINT { x: (lp.0 & 0xFFFF) as u16 as i16 as i32, y: ((lp.0 >> 16) & 0xFFFF) as u16 as i16 as i32 };
                let _ = ScreenToClient(hwnd, &mut p);
                with_app(|a| a.wheel(d, p.x as f32, p.y as f32));
                return LRESULT(0);
            }
            WM_KEYDOWN => {
                if with_app(|a| a.key(VIRTUAL_KEY(wp.0 as u16), false)).unwrap_or(false) {
                    return LRESULT(0);
                }
            }
            WM_SYSKEYDOWN => {
                let alt = (lp.0 >> 29) & 1 == 1;
                if alt && wp.0 as u16 != VK_F4.0 && with_app(|a| a.key(VIRTUAL_KEY(wp.0 as u16), true)).unwrap_or(false) {
                    return LRESULT(0);
                }
            }
            WM_CHAR => {
                with_app(|a| a.char(wp.0 as u16));
                return LRESULT(0);
            }
            WM_TIMER => {
                with_app(|a| a.timer(wp.0));
                return LRESULT(0);
            }
            WM_SETCURSOR => {
                if (lp.0 & 0xFFFF) as u32 == HTCLIENT {
                    let mut p = POINT::default();
                    let _ = GetCursorPos(&mut p);
                    let _ = ScreenToClient(hwnd, &mut p);
                    let text = with_app(|a| matches!(a.hit(p.x as f32, p.y as f32), app::Hot::Path | app::Hot::Search)).unwrap_or(false);
                    let c = LoadCursorW(None, if text { IDC_IBEAM } else { IDC_ARROW }).unwrap_or_default();
                    SetCursor(c);
                    return LRESULT(1);
                }
            }
            WM_SETTINGCHANGE => {
                with_app(|a| a.reload_theme());
            }
            WM_DEVICECHANGE => {
                if wp.0 == 0x8000 || wp.0 == 0x8004 {
                    with_app(|a| a.devices_changed());
                }
            }
            app::WM_DATA => {
                with_app(|a| a.on_data());
                return LRESULT(0);
            }
            app::WM_DIRCHANGED => {
                with_app(|a| a.dir_changed(wp.0 as u64));
                return LRESULT(0);
            }
            quicklook::WM_QL => {
                with_app(|a| a.on_ql_data());
                return LRESULT(0);
            }
            icons::WM_ICONS => {
                let _ = InvalidateRect(hwnd, None, false);
                return LRESULT(0);
            }
            menu::WM_MENU_CMD => {
                with_app(|a| a.on_menu(wp.0 as u32));
                return LRESULT(0);
            }
            droptarget::WM_DROP_HOVER => {
                let (x, y) = xy(lp);
                with_app(|a| a.drop_hover(wp.0 != 0, x, y));
                return LRESULT(0);
            }
            droptarget::WM_DROP_DONE => return LRESULT(0),
            ops::WM_OP_DONE => {
                // The window was closed while operations were running: quit once the last one ends.
                if with_app(|a| a.closing).unwrap_or(false) && ops::running() == 0 {
                    let _ = RevokeDragDrop(hwnd);
                    let _ = DestroyWindow(hwnd);
                }
                return LRESULT(0);
            }
            WM_CLOSE => {
                with_app(|a| {
                    a.save_prefs();
                    a.closing = true;
                    a.ql_destroy();
                });
                menu::close_all();
                if ops::running() > 0 {
                    // Copy, move and delete threads keep running: hide the window and end the
                    // process when they are done (their progress dialogs stay visible).
                    let _ = ShowWindow(hwnd, SW_HIDE);
                    return LRESULT(0);
                }
                let _ = RevokeDragDrop(hwnd);
                let _ = DestroyWindow(hwnd);
                return LRESULT(0);
            }
            WM_DESTROY => {
                menu::close_all();
                PostQuitMessage(0);
                return LRESULT(0);
            }
            _ => {}
        }
        DefWindowProcW(hwnd, msg, wp, lp)
    }
}

/// Command line arguments that are not options (or values of options).
fn positional_args() -> Vec<String> {
    let mut out = Vec::new();
    let mut skip = false;
    for a in std::env::args().skip(1) {
        if skip {
            skip = false;
            continue;
        }
        if matches!(a.as_str(), "--render" | "--size" | "--do") {
            skip = true;
            continue;
        }
        if !a.starts_with("--") {
            out.push(a);
        }
    }
    out
}

/// `--render out.png [--size WxH] [--do action]...`
fn render_opts() -> Option<(String, u32, u32, Vec<String>)> {
    let args: Vec<String> = std::env::args().collect();
    let out = args.iter().position(|a| a == "--render").and_then(|i| args.get(i + 1)).cloned()?;
    let (mut w, mut h) = (1120u32, 700u32);
    if let Some(sz) = args.iter().position(|a| a == "--size").and_then(|i| args.get(i + 1)) {
        if let Some((a, b)) = sz.split_once('x') {
            w = a.parse().unwrap_or(w);
            h = b.parse().unwrap_or(h);
        }
    }
    let mut acts = Vec::new();
    for (i, a) in args.iter().enumerate() {
        if a == "--do" {
            if let Some(v) = args.get(i + 1) {
                acts.push(v.clone());
            }
        }
    }
    Some((out, w, h, acts))
}

/// Headless render: a hidden window (never shown) drives the App; the scene is drawn into a
/// WIC bitmap and saved as PNG.
unsafe fn render_main(out: String, w: u32, h: u32, acts: Vec<String>) {
    let inst = GetModuleHandleW(None).unwrap();
    let class = w!("QuasarFilesRender");
    let wc = WNDCLASSEXW { cbSize: std::mem::size_of::<WNDCLASSEXW>() as u32, lpfnWndProc: Some(wndproc), hInstance: inst.into(), lpszClassName: class, ..Default::default() };
    RegisterClassExW(&wc);
    let Ok(hwnd) = CreateWindowExW(WS_EX_TOOLWINDOW, class, w!("render"), WS_POPUP, -32000, -32000, w as i32, h as i32, None, None, inst, None) else { return };
    let (loc, select) = start_location();
    let app = Box::into_raw(Box::new(App::new(hwnd, 1.0, loc)));
    if let Some(sel) = select {
        (*app).select_after_load(&sel);
    }
    APP.with(|a| a.set(app));
    with_app(|a| a.start_render(out, w, h, acts));
    let mut msg = MSG::default();
    while GetMessageW(&mut msg, None, 0, 0).as_bool() {
        let _ = TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
    with_app(|a| a.ql_destroy());
    let _ = DestroyWindow(hwnd);
    APP.with(|a| a.set(std::ptr::null_mut()));
    drop(Box::from_raw(app));
}

// ---- Quick Look windows ----------------------------------------------------------------------

pub extern "system" fn ql_frame_proc(hwnd: HWND, msg: u32, wp: WPARAM, lp: LPARAM) -> LRESULT {
    let r = ql_frame(hwnd, msg, wp, lp);
    run_deferred();
    r
}

fn ql_frame(hwnd: HWND, msg: u32, wp: WPARAM, lp: LPARAM) -> LRESULT {
    unsafe {
        match msg {
            WM_NCCALCSIZE if wp.0 != 0 => return LRESULT(0),
            WM_NCACTIVATE => return DefWindowProcW(hwnd, msg, wp, LPARAM(-1)),
            WM_MOUSEACTIVATE => return LRESULT(MA_NOACTIVATE as isize),
            WM_NCHITTEST => {
                let mut p = POINT { x: (lp.0 & 0xFFFF) as u16 as i16 as i32, y: ((lp.0 >> 16) & 0xFFFF) as u16 as i16 as i32 };
                let _ = ScreenToClient(hwnd, &mut p);
                let mut rc = RECT::default();
                let _ = GetClientRect(hwnd, &mut rc);
                let b = (6.0 * GetDpiForWindow(hwnd) as f32 / 96.0) as i32;
                let (l, t, r, bo) = (p.x < b, p.y < b, p.x >= rc.right - b, p.y >= rc.bottom - b);
                let ht = match (l, t, r, bo) {
                    (true, true, _, _) => HTTOPLEFT,
                    (_, true, true, _) => HTTOPRIGHT,
                    (true, _, _, true) => HTBOTTOMLEFT,
                    (_, _, true, true) => HTBOTTOMRIGHT,
                    (true, _, _, _) => HTLEFT,
                    (_, _, true, _) => HTRIGHT,
                    (_, true, _, _) => HTTOP,
                    (_, _, _, true) => HTBOTTOM,
                    _ => HTNOWHERE,
                };
                if ht != HTNOWHERE {
                    return LRESULT(ht as isize);
                }
                if with_app(|a| a.ql_caption_at(p.x as f32, p.y as f32)).unwrap_or(false) {
                    return LRESULT(HTCAPTION as isize);
                }
                return LRESULT(HTCLIENT as isize);
            }
            WM_GETMINMAXINFO => {
                let mm = &mut *(lp.0 as *mut MINMAXINFO);
                let s = GetDpiForWindow(hwnd) as f32 / 96.0;
                // the zoom starts at the size of an icon
                let anim = quicklook::ANIMATING.load(std::sync::atomic::Ordering::Relaxed);
                mm.ptMinTrackSize = if anim { POINT { x: 1, y: 1 } } else { POINT { x: (320.0 * s) as i32, y: (200.0 * s) as i32 } };
                return LRESULT(0);
            }
            WM_SIZE => {
                with_app(|a| a.ql_layout());
                return LRESULT(0);
            }
            WM_TIMER => {
                if wp.0 == quicklook::T_QL {
                    with_app(|a| a.ql_tick());
                }
                return LRESULT(0);
            }
            WM_ERASEBKGND => return LRESULT(1),
            WM_CLOSE => {
                with_app(|a| a.ql_close());
                return LRESULT(0);
            }
            _ => {}
        }
        DefWindowProcW(hwnd, msg, wp, lp)
    }
}

pub extern "system" fn ql_canvas_proc(hwnd: HWND, msg: u32, wp: WPARAM, lp: LPARAM) -> LRESULT {
    let r = ql_canvas(hwnd, msg, wp, lp);
    run_deferred();
    r
}

fn ql_canvas(hwnd: HWND, msg: u32, wp: WPARAM, lp: LPARAM) -> LRESULT {
    unsafe {
        match msg {
            WM_MOUSEACTIVATE => return LRESULT(MA_NOACTIVATE as isize),
            WM_NCHITTEST => {
                // title bar and edges belong to the frame (move, resize)
                let mut p = POINT { x: (lp.0 & 0xFFFF) as u16 as i16 as i32, y: ((lp.0 >> 16) & 0xFFFF) as u16 as i16 as i32 };
                let _ = ScreenToClient(hwnd, &mut p);
                let mut rc = RECT::default();
                let _ = GetClientRect(hwnd, &mut rc);
                let b = (6.0 * GetDpiForWindow(hwnd) as f32 / 96.0) as i32;
                let edge = p.x < b || p.y < b || p.x >= rc.right - b || p.y >= rc.bottom - b;
                if edge || with_app(|a| a.ql_caption_at(p.x as f32, p.y as f32)).unwrap_or(false) {
                    return LRESULT(-1); // HTTRANSPARENT
                }
                return LRESULT(HTCLIENT as isize);
            }
            WM_PAINT => {
                let mut ps = PAINTSTRUCT::default();
                BeginPaint(hwnd, &mut ps);
                with_app(|a| a.ql_paint());
                let _ = EndPaint(hwnd, &ps);
                return LRESULT(0);
            }
            WM_ERASEBKGND => return LRESULT(1),
            WM_SIZE => {
                with_app(|a| a.ql_canvas_resized((lp.0 & 0xFFFF) as u32, ((lp.0 >> 16) & 0xFFFF) as u32));
                return LRESULT(0);
            }
            WM_MOUSEMOVE => {
                let mut tme = TRACKMOUSEEVENT { cbSize: std::mem::size_of::<TRACKMOUSEEVENT>() as u32, dwFlags: TME_LEAVE, hwndTrack: hwnd, dwHoverTime: 0 };
                let _ = TrackMouseEvent(&mut tme);
                let (x, y) = xy(lp);
                with_app(|a| a.ql_hover(x, y));
                return LRESULT(0);
            }
            WM_MOUSELEAVE => {
                with_app(|a| a.ql_hover(-1.0, -1.0));
                return LRESULT(0);
            }
            WM_LBUTTONUP => {
                let (x, y) = xy(lp);
                with_app(|a| a.ql_click(x, y));
                return LRESULT(0);
            }
            WM_MOUSEWHEEL => {
                let d = ((wp.0 >> 16) & 0xFFFF) as u16 as i16 as i32;
                with_app(|a| a.ql_wheel(d));
                return LRESULT(0);
            }
            _ => {}
        }
        DefWindowProcW(hwnd, msg, wp, lp)
    }
}

/// Checks the start argument without hanging on an offline network path.
fn start_location() -> (fsys::Loc, Option<String>) {
    let arg = positional_args().into_iter().next().unwrap_or_default();
    let arg = arg.trim().trim_matches('"').to_string();
    if arg.is_empty() || arg == "::pc" {
        return (fsys::Loc::Pc, None);
    }
    let p = if arg.len() == 2 && arg.ends_with(':') { format!("{arg}\\") } else { arg.trim_end_matches('\\').to_string() };
    let p = if p.len() == 2 { format!("{p}\\") } else { p };
    let (tx, rx) = std::sync::mpsc::channel();
    let probe = p.clone();
    std::thread::spawn(move || {
        let _ = tx.send((fsys::is_dir(&probe), fsys::exists(&probe)));
    });
    let (dir, exists) = rx.recv_timeout(std::time::Duration::from_millis(1500)).unwrap_or((true, true));
    if dir {
        return (fsys::Loc::Dir(p), None);
    }
    if exists {
        if let Some(d) = fsys::parent(&p) {
            return (fsys::Loc::Dir(d), Some(p));
        }
    }
    (fsys::Loc::Pc, None)
}

fn main() {
    unsafe {
        let _ = SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
        let _ = OleInitialize(None);
        if let Some((out, w, h, acts)) = render_opts() {
            render_main(out, w, h, acts);
            menu::close_all();
            gfx::release_factories();
            OleUninitialize();
            return;
        }
        let inst = GetModuleHandleW(None).unwrap();
        let mut sii = SHSTOCKICONINFO { cbSize: std::mem::size_of::<SHSTOCKICONINFO>() as u32, ..Default::default() };
        let icon = if SHGetStockIconInfo(SIID_FOLDER, SHGSI_ICON | SHGSI_LARGEICON, &mut sii).is_ok() { sii.hIcon } else { HICON::default() };
        let class = w!("QuasarFilesWindow");
        let wc = WNDCLASSEXW {
            cbSize: std::mem::size_of::<WNDCLASSEXW>() as u32,
            style: CS_DBLCLKS | CS_HREDRAW | CS_VREDRAW,
            lpfnWndProc: Some(wndproc),
            hInstance: inst.into(),
            hIcon: icon,
            hIconSm: icon,
            hCursor: LoadCursorW(None, IDC_ARROW).unwrap_or_default(),
            lpszClassName: class,
            ..Default::default()
        };
        RegisterClassExW(&wc);

        // Size and place on the monitor under the mouse, cascaded if other windows are open.
        let mut cur = POINT::default();
        let _ = GetCursorPos(&mut cur);
        let mon = MonitorFromPoint(cur, MONITOR_DEFAULTTOPRIMARY);
        let mut mi = MONITORINFO { cbSize: std::mem::size_of::<MONITORINFO>() as u32, ..Default::default() };
        let _ = GetMonitorInfoW(mon, &mut mi);
        let mut dx = 0u32;
        let mut dy = 0u32;
        let _ = GetDpiForMonitor(mon, MDT_EFFECTIVE_DPI, &mut dx, &mut dy);
        let scale = if dx > 0 { dx as f32 / 96.0 } else { 1.0 };
        let wa = mi.rcWork;
        let w = ((1120.0 * scale) as i32).min(wa.right - wa.left - 40);
        let h = ((700.0 * scale) as i32).min(wa.bottom - wa.top - 40);
        let others = {
            let mut n = 0i32;
            let mut hh = FindWindowExW(None, None, class, None).unwrap_or_default();
            while !hh.is_invalid() && n < 8 {
                n += 1;
                hh = FindWindowExW(None, hh, class, None).unwrap_or_default();
            }
            n
        };
        let off = (others * (28.0 * scale) as i32) % ((200.0 * scale) as i32);
        let x = wa.left + (wa.right - wa.left - w) / 2 + off;
        let y = wa.top + (wa.bottom - wa.top - h) / 2 + off;

        let hwnd = CreateWindowExW(
            WS_EX_APPWINDOW,
            class,
            w!("Dateien"),
            WS_OVERLAPPEDWINDOW | WS_CLIPCHILDREN,
            x,
            y,
            w,
            h,
            None,
            None,
            inst,
            None,
        )
        .expect("window");
        let m = MARGINS { cxLeftWidth: 0, cxRightWidth: 0, cyTopHeight: 0, cyBottomHeight: 1 };
        let _ = DwmExtendFrameIntoClientArea(hwnd, &m);
        theme::dlog("window created");
        let (loc, select) = start_location();
        let scale = GetDpiForWindow(hwnd) as f32 / 96.0;
        let app = Box::into_raw(Box::new(App::new(hwnd, scale, loc)));
        if let Some(sel) = select {
            (*app).select_after_load(&sel);
        }
        theme::dlog("app created");
        APP.with(|a| a.set(app));
        let _ = SetWindowPos(hwnd, None, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER);
        let mut rc = RECT::default();
        let _ = GetClientRect(hwnd, &mut rc);
        with_app(|a| a.resize((rc.right - rc.left) as u32, (rc.bottom - rc.top) as u32));
        let dt = droptarget::DropTarget::new(hwnd, drop_target_at);
        let _ = RegisterDragDrop(hwnd, &dt);
        theme::dlog("show");
        let _ = ShowWindow(hwnd, SW_SHOW);
        let _ = SetForegroundWindow(hwnd);

        let mut msg = MSG::default();
        while GetMessageW(&mut msg, None, 0, 0).as_bool() {
            let _ = TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        APP.with(|a| a.set(std::ptr::null_mut()));
        drop(Box::from_raw(app));
        menu::close_all();
        gfx::release_factories();
        OleUninitialize();
    }
}
