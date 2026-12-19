// Dateien - the QuasarOS file manager.
// Usage: QuasarFiles.exe [folder or file]   (no argument: "Dieser PC")
#![windows_subsystem = "windows"]

mod app;
mod droptarget;
mod edit;
mod fsys;
mod gfx;
mod icons;
mod menu;
mod ops;
mod theme;

use app::App;
use std::cell::Cell;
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
}

fn app() -> Option<&'static mut App> {
    let p = APP.with(|a| a.get());
    if p.is_null() {
        None
    } else {
        Some(unsafe { &mut *p })
    }
}

fn xy(lp: LPARAM) -> (f32, f32) {
    ((lp.0 & 0xFFFF) as u16 as i16 as f32, ((lp.0 >> 16) & 0xFFFF) as u16 as i16 as f32)
}

fn drop_target_at(_hwnd: HWND, x: i32, y: i32) -> Option<String> {
    app().and_then(|a| a.drop_target_at(x as f32, y as f32))
}

fn frame_size(hwnd: HWND) -> i32 {
    unsafe {
        let dpi = GetDpiForWindow(hwnd);
        GetSystemMetricsForDpi(SM_CXFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi)
    }
}

extern "system" fn wndproc(hwnd: HWND, msg: u32, wp: WPARAM, lp: LPARAM) -> LRESULT {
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
                    let b = (6.0 * app().map(|a| a.gfx.scale).unwrap_or(1.0)) as i32;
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
                if let Some(a) = app() {
                    if a.caption_at(p.x as f32, p.y as f32) {
                        return LRESULT(HTCAPTION as isize);
                    }
                }
                return LRESULT(HTCLIENT as isize);
            }
            WM_NCACTIVATE => return DefWindowProcW(hwnd, msg, wp, LPARAM(-1)),
            WM_ACTIVATE => {
                if let Some(a) = app() {
                    a.activate((wp.0 & 0xFFFF) as u32 != WA_INACTIVE);
                }
            }
            WM_SIZE => {
                if let Some(a) = app() {
                    a.resize((lp.0 & 0xFFFF) as u32, ((lp.0 >> 16) & 0xFFFF) as u32);
                }
                return LRESULT(0);
            }
            WM_GETMINMAXINFO => {
                let mm = &mut *(lp.0 as *mut MINMAXINFO);
                let s = GetDpiForWindow(hwnd) as f32 / 96.0;
                mm.ptMinTrackSize = POINT { x: (720.0 * s) as i32, y: (420.0 * s) as i32 };
                return LRESULT(0);
            }
            WM_DPICHANGED => {
                if let Some(a) = app() {
                    a.set_scale((wp.0 & 0xFFFF) as f32 / 96.0);
                }
                let r = &*(lp.0 as *const RECT);
                let _ = SetWindowPos(hwnd, None, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
                return LRESULT(0);
            }
            WM_PAINT => {
                let mut ps = PAINTSTRUCT::default();
                BeginPaint(hwnd, &mut ps);
                if let Some(a) = app() {
                    theme::dlog("paint begin");
                    a.paint();
                    theme::dlog("paint end");
                }
                let _ = EndPaint(hwnd, &ps);
                return LRESULT(0);
            }
            WM_ERASEBKGND => return LRESULT(1),
            WM_MOUSEMOVE => {
                let mut tme = TRACKMOUSEEVENT { cbSize: std::mem::size_of::<TRACKMOUSEEVENT>() as u32, dwFlags: TME_LEAVE, hwndTrack: hwnd, dwHoverTime: 0 };
                let _ = TrackMouseEvent(&mut tme);
                if let Some(a) = app() {
                    let (x, y) = xy(lp);
                    a.mouse_move(x, y);
                }
                return LRESULT(0);
            }
            WM_MOUSELEAVE => {
                if let Some(a) = app() {
                    a.mouse_leave();
                }
                return LRESULT(0);
            }
            WM_LBUTTONDOWN => {
                let _ = SetFocus(hwnd);
                if let Some(a) = app() {
                    let (x, y) = xy(lp);
                    a.mouse_down(x, y);
                }
                return LRESULT(0);
            }
            WM_LBUTTONUP => {
                if let Some(a) = app() {
                    let (x, y) = xy(lp);
                    a.mouse_up(x, y);
                }
                return LRESULT(0);
            }
            WM_LBUTTONDBLCLK => {
                if let Some(a) = app() {
                    let (x, y) = xy(lp);
                    a.double_click(x, y);
                }
                return LRESULT(0);
            }
            WM_RBUTTONUP => {
                if let Some(a) = app() {
                    let (x, y) = xy(lp);
                    a.right_click(x, y);
                }
                return LRESULT(0);
            }
            WM_MOUSEWHEEL => {
                if let Some(a) = app() {
                    let d = ((wp.0 >> 16) & 0xFFFF) as u16 as i16 as f32 / 120.0;
                    a.wheel(d);
                }
                return LRESULT(0);
            }
            WM_KEYDOWN => {
                if let Some(a) = app() {
                    if a.key(VIRTUAL_KEY(wp.0 as u16), false) {
                        return LRESULT(0);
                    }
                }
            }
            WM_SYSKEYDOWN => {
                let alt = (lp.0 >> 29) & 1 == 1;
                if alt && wp.0 as u16 != VK_F4.0 {
                    if let Some(a) = app() {
                        if a.key(VIRTUAL_KEY(wp.0 as u16), true) {
                            return LRESULT(0);
                        }
                    }
                }
            }
            WM_CHAR => {
                if let Some(a) = app() {
                    a.char(wp.0 as u16);
                }
                return LRESULT(0);
            }
            WM_TIMER => {
                if let Some(a) = app() {
                    match wp.0 {
                        app::T_ANIM => a.anim_tick(),
                        app::T_CARET => a.caret_tick(),
                        app::T_RELOAD => a.reload(),
                        app::T_SETTINGS => a.settings_tick(),
                        app::T_TYPE => a.typed_timeout(),
                        7 => a.slow_click_timer(),
                        _ => {}
                    }
                }
                return LRESULT(0);
            }
            WM_SETCURSOR => {
                if (lp.0 & 0xFFFF) as u32 == HTCLIENT {
                    let mut p = POINT::default();
                    let _ = GetCursorPos(&mut p);
                    let _ = ScreenToClient(hwnd, &mut p);
                    let text = app().map(|a| matches!(a.hit(p.x as f32, p.y as f32), app::Hot::Path | app::Hot::Search)).unwrap_or(false);
                    let c = LoadCursorW(None, if text { IDC_IBEAM } else { IDC_ARROW }).unwrap_or_default();
                    SetCursor(c);
                    return LRESULT(1);
                }
            }
            WM_SETTINGCHANGE => {
                if let Some(a) = app() {
                    a.reload_theme();
                }
            }
            WM_DEVICECHANGE => {
                if wp.0 == 0x8000 || wp.0 == 0x8004 {
                    if let Some(a) = app() {
                        a.devices_changed();
                    }
                }
            }
            app::WM_DATA => {
                if let Some(a) = app() {
                    a.on_data();
                }
                return LRESULT(0);
            }
            app::WM_DIRCHANGED => {
                if let Some(a) = app() {
                    a.dir_changed(wp.0 as u64);
                }
                return LRESULT(0);
            }
            icons::WM_ICONS => {
                let _ = InvalidateRect(hwnd, None, false);
                return LRESULT(0);
            }
            menu::WM_MENU_CMD => {
                if let Some(a) = app() {
                    a.on_menu(wp.0 as u32);
                }
                return LRESULT(0);
            }
            droptarget::WM_DROP_HOVER => {
                if let Some(a) = app() {
                    let (x, y) = xy(lp);
                    a.drop_hover(wp.0 != 0, x, y);
                }
                return LRESULT(0);
            }
            droptarget::WM_DROP_DONE => return LRESULT(0),
            WM_CLOSE => {
                if let Some(a) = app() {
                    a.save_prefs();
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

fn start_location() -> (fsys::Loc, Option<String>) {
    let arg = std::env::args().nth(1).unwrap_or_default();
    let arg = arg.trim().trim_matches('"').to_string();
    if arg.is_empty() || arg == "::pc" {
        return (fsys::Loc::Pc, None);
    }
    let p = if arg.len() == 2 && arg.ends_with(':') { format!("{arg}\\") } else { arg.trim_end_matches('\\').to_string() };
    let p = if p.len() == 2 { format!("{p}\\") } else { p };
    if fsys::is_dir(&p) {
        return (fsys::Loc::Dir(p), None);
    }
    if fsys::exists(&p) {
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
        (*app).resize((rc.right - rc.left) as u32, (rc.bottom - rc.top) as u32);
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
        OleUninitialize();
    }
}
