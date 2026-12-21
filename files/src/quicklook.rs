// Quick Look: Space shows a preview of the selected item in a panel that zooms out of the item's
// icon (and back into it on close), like macOS. Pictures through WIC, text and code as text
// (first 200 KB), other types through the registered shell preview handler (PDF, Office), else a
// big icon with name, kind, size and date. All loading runs on worker threads.
// "Summarize" (Quasar Intelligence) streams a summary of text files from the local Ollama.
use crate::ai;
use crate::fsys::{self, Item};
use crate::gfx::*;
use crate::i18n::{self, f1, tr, T};
use crate::icons;
use crate::theme::*;
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::mpsc::{channel, Receiver, Sender};
use std::sync::Arc;
use std::time::Instant;
use windows::core::*;
use windows::Win32::Foundation::*;
use windows::Win32::Graphics::Direct2D::ID2D1Bitmap;
use windows::Win32::System::Com::*;
use windows::Win32::UI::Shell::*;
use windows::Win32::UI::WindowsAndMessaging::*;

/// Posted to the main window when a Quick Look worker has data.
pub const WM_QL: u32 = WM_APP + 60;
/// Animation timer of the Quick Look frame window.
pub const T_QL: usize = 31;
const TEXT_MAX: usize = 200 * 1024;
const TITLE_H: f32 = 44.0;
const ANIM_MS: f32 = 260.0;

/// While the zoom runs the frame may be smaller than its minimum size (WM_GETMINMAXINFO).
pub static ANIMATING: AtomicBool = AtomicBool::new(false);

pub enum Loaded {
    Image(u32, u32, Vec<u8>),
    Text { text: String, code: bool, truncated: bool },
    Icon(Option<(u32, u32, Vec<u8>)>),
    FolderCount(u64),
    OpenWith(Option<String>),
    Handler(GUID),
    AiReady(bool),
    Summary(ai::Event),
}

#[derive(Clone, Copy, PartialEq, Debug)]
pub enum Kind {
    Loading,
    Image,
    Text,
    Info,
    Handler,
}

#[derive(Clone, Copy, PartialEq, Debug)]
pub enum QlHot {
    None,
    Close,
    OpenWith,
    Summarize,
    SummaryClose,
    Markup,
    CopyText,
    Body,
}

/// Lazily measured, wrapped text (only visible lines get a DirectWrite layout).
struct TextView {
    lines: Vec<String>,
    heights: Vec<f32>,
    width: f32,
    scroll: f32,
    code: bool,
    truncated: bool,
}

impl TextView {
    fn new(text: &str, code: bool, truncated: bool) -> TextView {
        let mut lines = Vec::new();
        for l in text.split('\n') {
            let l = l.trim_end_matches('\r').replace('\t', "    ");
            // very long lines (minified files) in pieces, so a layout never gets huge
            let mut rest = l.as_str();
            loop {
                match rest.char_indices().nth(2000) {
                    Some((i, _)) => {
                        lines.push(rest[..i].to_string());
                        rest = &rest[i..];
                    }
                    None => {
                        lines.push(rest.to_string());
                        break;
                    }
                }
            }
        }
        while lines.len() > 1 && lines.last().map(|l| l.is_empty()).unwrap_or(false) {
            lines.pop();
        }
        let n = lines.len();
        TextView { lines, heights: vec![0.0; n], width: 0.0, scroll: 0.0, code, truncated }
    }

    fn estimate(&self, i: usize, line_h: f32, char_w: f32) -> f32 {
        if self.heights[i] > 0.0 {
            return self.heights[i];
        }
        let chars = self.lines[i].chars().count() as f32;
        let per_line = (self.width / char_w).max(1.0);
        ((chars / per_line).ceil().max(1.0)) * line_h
    }

    fn total(&self, line_h: f32, char_w: f32) -> f32 {
        (0..self.lines.len()).map(|i| self.estimate(i, line_h, char_w)).sum()
    }
}

struct Summary {
    text: String,
    done: bool,
    error: Option<String>,
    stop: Arc<AtomicBool>,
}

struct Anim {
    start: Instant,
    from: RECT,
    to: RECT,
    closing: bool,
}

struct Handler {
    ph: IPreviewHandler,
    host: HWND,
}

pub struct QuickLook {
    pub frame: HWND,
    pub canvas: HWND,
    pub gfx: Gfx,
    pub item: Item,
    pub kind: Kind,
    gen: u64,
    tx: Sender<(u64, Loaded)>,
    rx: Receiver<(u64, Loaded)>,
    main: isize,
    text: Option<TextView>,
    image: Option<(u32, u32, Vec<u8>)>,
    image_bmp: Option<ID2D1Bitmap>,
    icon: Option<(u32, u32, Vec<u8>)>,
    icon_bmp: Option<ID2D1Bitmap>,
    folder_count: Option<u64>,
    open_with: Option<String>,
    pub ai_ready: bool,
    /// the Ollama check for this item has answered
    pub ai_checked: bool,
    summary: Option<Summary>,
    clsid: Option<GUID>,
    handler: Option<Handler>,
    pub handler_error: Option<String>,
    pub hot: QlHot,
    anim: Option<Anim>,
    /// size the content is laid out for (the final window size while the zoom runs)
    pub lw: f32,
    pub lh: f32,
}

// ---- Classification ---------------------------------------------------------------------

fn is_image(ext: &str) -> bool {
    matches!(ext, "png" | "jpg" | "jpeg" | "jpe" | "gif" | "bmp" | "dib" | "tif" | "tiff" | "ico" | "webp" | "heic" | "heif" | "avif" | "jxr" | "wdp" | "dds")
}

fn is_video(ext: &str) -> bool {
    matches!(ext, "mp4" | "mov" | "mkv" | "avi" | "webm" | "wmv" | "m4v" | "mpg" | "mpeg")
}

fn is_code(ext: &str) -> bool {
    matches!(
        ext,
        "rs" | "py" | "js" | "mjs" | "cjs" | "ts" | "tsx" | "jsx" | "c" | "cc" | "cpp" | "cxx" | "h" | "hpp" | "cs" | "java" | "go" | "html" | "htm" | "css" | "scss" | "json" | "xml"
            | "yml" | "yaml" | "toml" | "ini" | "cfg" | "conf" | "ps1" | "psm1" | "bat" | "cmd" | "sh" | "bash" | "lua" | "kt" | "swift" | "sql" | "rb" | "php" | "pl" | "r"
            | "vue" | "svelte" | "gradle" | "properties" | "cmake" | "mk" | "makefile" | "dockerfile" | "gitignore" | "editorconfig" | "manifest" | "rc" | "def" | "svg"
    )
}

fn is_document(ext: &str) -> bool {
    matches!(
        ext,
        "pdf" | "doc" | "docx" | "xls" | "xlsx" | "ppt" | "pptx" | "odt" | "ods" | "odp" | "rtf" | "pages" | "numbers" | "key" | "epub" | "ps" | "eps" | "ai" | "psd" | "zip" | "7z" | "rar"
    )
}

fn is_text(ext: &str) -> bool {
    matches!(ext, "txt" | "md" | "markdown" | "log" | "csv" | "tsv" | "rtf_" | "srt" | "vtt" | "nfo" | "readme" | "lst" | "text") || is_code(ext)
}

/// Decodes the start of a file: BOMs, UTF-8 (a cut multi-byte tail is dropped), else the
/// Windows ANSI code page. None for binary data.
pub fn decode_text(b: &[u8]) -> Option<String> {
    if b.starts_with(&[0xEF, 0xBB, 0xBF]) {
        return Some(String::from_utf8_lossy(&b[3..]).into_owned());
    }
    if b.starts_with(&[0xFF, 0xFE]) || b.starts_with(&[0xFE, 0xFF]) {
        let le = b[0] == 0xFF;
        let u: Vec<u16> = b[2..].chunks_exact(2).map(|c| if le { u16::from_le_bytes([c[0], c[1]]) } else { u16::from_be_bytes([c[0], c[1]]) }).collect();
        return Some(String::from_utf16_lossy(&u));
    }
    if b.iter().take(8192).any(|&c| c == 0) {
        return None;
    }
    match std::str::from_utf8(b) {
        Ok(s) => Some(s.to_string()),
        Err(e) if e.error_len().is_none() => Some(String::from_utf8_lossy(&b[..e.valid_up_to()]).into_owned()),
        Err(_) => unsafe {
            use windows::Win32::Globalization::*;
            let n = MultiByteToWideChar(CP_ACP, MULTI_BYTE_TO_WIDE_CHAR_FLAGS(0), b, None);
            if n <= 0 {
                return Some(String::from_utf8_lossy(b).into_owned());
            }
            let mut w = vec![0u16; n as usize];
            MultiByteToWideChar(CP_ACP, MULTI_BYTE_TO_WIDE_CHAR_FLAGS(0), b, Some(&mut w));
            Some(String::from_utf16_lossy(&w))
        },
    }
}

fn read_head(path: &str, max: usize) -> Option<(Vec<u8>, bool)> {
    use std::io::Read;
    let f = std::fs::File::open(path).ok()?;
    let len = f.metadata().map(|m| m.len()).unwrap_or(0);
    let mut b = Vec::with_capacity(max.min(len as usize));
    f.take(max as u64).read_to_end(&mut b).ok()?;
    Some((b, len > max as u64))
}

/// CLSID of the shell preview handler registered for an extension.
pub fn preview_handler(ext: &str) -> Option<GUID> {
    if ext.is_empty() {
        return None;
    }
    let mut buf = [0u16; 64];
    let mut n = buf.len() as u32;
    unsafe {
        AssocQueryStringW(
            ASSOCF_INIT_DEFAULTTOSTAR,
            ASSOCSTR_SHELLEXTENSION,
            &HSTRING::from(format!(".{ext}")),
            w!("{8895b1c6-b41f-4c1c-a562-0d564250836f}"),
            PWSTR(buf.as_mut_ptr()),
            &mut n,
        )
        .ok()
        .ok()?;
        CLSIDFromString(PCWSTR(buf.as_ptr())).ok()
    }
}

fn default_app(ext: &str) -> Option<String> {
    if ext.is_empty() {
        return None;
    }
    let assoc = HSTRING::from(format!(".{ext}"));
    let mut buf = [0u16; 260];
    let mut n = buf.len() as u32;
    unsafe {
        // no real association: Windows answers with its "choose an app" dialog (OpenWith.exe)
        AssocQueryStringW(ASSOCF_NOTRUNCATE, ASSOCSTR_EXECUTABLE, &assoc, None, PWSTR(buf.as_mut_ptr()), &mut n).ok().ok()?;
        if fsys::from_wide(&buf).to_ascii_lowercase().ends_with("openwith.exe") {
            return None;
        }
        let mut n = buf.len() as u32;
        buf = [0u16; 260];
        AssocQueryStringW(ASSOCF_NOTRUNCATE, ASSOCSTR_FRIENDLYAPPNAME, &assoc, None, PWSTR(buf.as_mut_ptr()), &mut n).ok().ok()?;
    }
    let s = fsys::from_wide(&buf);
    if s.is_empty() {
        None
    } else {
        Some(s)
    }
}

/// Loads everything for one item on a worker thread.
fn load(item: Item, gen: u64, tx: Sender<(u64, Loaded)>, main: isize) {
    std::thread::spawn(move || unsafe {
        let _ = CoInitializeEx(None, COINIT_APARTMENTTHREADED);
        let send = |l: Loaded| {
            let _ = tx.send((gen, l));
            let _ = PostMessageW(HWND(main as *mut _), WM_QL, WPARAM(0), LPARAM(0));
        };
        if item.dir {
            send(Loaded::Icon(None));
            let n = fsys::list_dir(&item.path, false).map(|v| v.len() as u64).unwrap_or(0);
            send(Loaded::FolderCount(n));
            CoUninitialize();
            return;
        }
        send(Loaded::OpenWith(default_app(&item.ext)));
        let ext = item.ext.as_str();
        if is_image(ext) {
            if let Some((w, h, px)) = icons::decode_image(&item.path, 2048).or_else(|| icons::shell_image(&item.path, 1024, true)) {
                send(Loaded::Image(w, h, px));
                CoUninitialize();
                return;
            }
        }
        if is_video(ext) {
            if let Some((w, h, px)) = icons::shell_image(&item.path, 1024, true) {
                send(Loaded::Image(w, h, px));
                CoUninitialize();
                return;
            }
        }
        let mut handler = if is_text(ext) { None } else { preview_handler(ext) };
        if handler.is_none() || is_text(ext) {
            if let Some((b, truncated)) = read_head(&item.path, TEXT_MAX) {
                // known text types, and unknown files that look like text (never documents
                // like PDF, even when their start is plain ASCII)
                let sniff = is_text(ext) || (handler.is_none() && !is_document(ext) && !b.is_empty() && std::str::from_utf8(&b[..b.len().min(4096)]).is_ok() && !b.iter().take(4096).any(|&c| c == 0));
                if sniff {
                    if let Some(text) = decode_text(&b) {
                        send(Loaded::Text { text, code: is_code(ext), truncated });
                        send(Loaded::AiReady(ai::enabled() && ai::available()));
                        CoUninitialize();
                        return;
                    }
                }
            }
        }
        // icon for the info view (also shown while a preview handler starts)
        send(Loaded::Icon(icons::shell_image(&item.path, 256, false)));
        if let Some(c) = handler.take() {
            send(Loaded::Handler(c));
        }
        CoUninitialize();
    });
}

fn ease_out(t: f32) -> f32 {
    1.0 - (1.0 - t).powi(3)
}

fn lerp_rect(a: RECT, b: RECT, t: f32) -> RECT {
    let l = |x: i32, y: i32| (x as f32 + (y - x) as f32 * t).round() as i32;
    RECT { left: l(a.left, b.left), top: l(a.top, b.top), right: l(a.right, b.right), bottom: l(a.bottom, b.bottom) }
}

impl QuickLook {
    fn base(item: Item, gfx: Gfx, main: HWND, w: f32, h: f32) -> QuickLook {
        let (tx, rx) = channel();
        QuickLook {
            frame: HWND::default(),
            canvas: HWND::default(),
            gfx,
            item,
            kind: Kind::Loading,
            gen: 0,
            tx,
            rx,
            main: main.0 as isize,
            text: None,
            image: None,
            image_bmp: None,
            icon: None,
            icon_bmp: None,
            folder_count: None,
            open_with: None,
            ai_ready: false,
            ai_checked: false,
            summary: None,
            clsid: None,
            handler: None,
            handler_error: None,
            hot: QlHot::None,
            anim: None,
            lw: w,
            lh: h,
        }
    }

    /// Headless Quick Look that renders into a bitmap (tests, `--render`).
    pub fn offscreen(item: Item, main: HWND, w: u32, h: u32) -> QuickLook {
        let mut q = QuickLook::base(item, Gfx::offscreen(w, h, 1.0), main, w as f32, h as f32);
        q.start_load();
        q
    }

    /// Opens the panel window, zooming out of `from` (screen rect of the item's icon).
    pub fn open(item: Item, main: HWND, scale: f32, from: Option<RECT>) -> Option<QuickLook> {
        register();
        let to = Self::target_rect(main, &item, scale, None);
        let start = from.unwrap_or_else(|| {
            let cx = (to.left + to.right) / 2;
            let cy = (to.top + to.bottom) / 2;
            RECT { left: cx - 40, top: cy - 30, right: cx + 40, bottom: cy + 30 }
        });
        ANIMATING.store(true, Ordering::Relaxed);
        unsafe {
            let inst = windows::Win32::System::LibraryLoader::GetModuleHandleW(None).ok()?;
            let frame = CreateWindowExW(
                WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                w!("QuasarFilesQuickLook"),
                &HSTRING::from(item.name.as_str()),
                WS_POPUP | WS_THICKFRAME | WS_CLIPCHILDREN,
                start.left,
                start.top,
                (start.right - start.left).max(8),
                (start.bottom - start.top).max(8),
                main,
                None,
                inst,
                None,
            )
            .ok()?;
            let m = windows::Win32::UI::Controls::MARGINS { cxLeftWidth: 0, cxRightWidth: 0, cyTopHeight: 0, cyBottomHeight: 1 };
            let _ = windows::Win32::Graphics::Dwm::DwmExtendFrameIntoClientArea(frame, &m);
            let pref = windows::Win32::Graphics::Dwm::DWMWCP_ROUND;
            let _ = windows::Win32::Graphics::Dwm::DwmSetWindowAttribute(frame, windows::Win32::Graphics::Dwm::DWMWA_WINDOW_CORNER_PREFERENCE, &pref as *const _ as *const _, 4);
            let canvas = CreateWindowExW(WINDOW_EX_STYLE(0), w!("QuasarFilesQuickLookCanvas"), w!(""), WS_CHILD | WS_VISIBLE | WS_CLIPSIBLINGS, 0, 0, 8, 8, frame, None, inst, None).ok()?;
            let mut q = QuickLook::base(item, Gfx::new(scale), main, (to.right - to.left) as f32, (to.bottom - to.top) as f32);
            q.frame = frame;
            q.canvas = canvas;
            q.anim = Some(Anim { start: Instant::now(), from: start, to, closing: false });
            let _ = SetWindowPos(frame, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_FRAMECHANGED | SWP_SHOWWINDOW);
            q.layout_children();
            SetTimer(frame, T_QL, 10, None);
            q.start_load();
            Some(q)
        }
    }

    pub fn is_window(&self) -> bool {
        !self.frame.is_invalid()
    }

    /// Final window rect: centred on the main window's monitor, sized for the content.
    fn target_rect(main: HWND, item: &Item, scale: f32, image: Option<(u32, u32)>) -> RECT {
        unsafe {
            let mon = windows::Win32::Graphics::Gdi::MonitorFromWindow(main, windows::Win32::Graphics::Gdi::MONITOR_DEFAULTTONEAREST);
            let mut mi = windows::Win32::Graphics::Gdi::MONITORINFO { cbSize: std::mem::size_of::<windows::Win32::Graphics::Gdi::MONITORINFO>() as u32, ..Default::default() };
            let _ = windows::Win32::Graphics::Gdi::GetMonitorInfoW(mon, &mut mi);
            let wa = mi.rcWork;
            let (aw, ah) = ((wa.right - wa.left) as f32, (wa.bottom - wa.top) as f32);
            let (w, h) = Self::preferred_size(item, scale, image, aw, ah);
            let x = wa.left as f32 + (aw - w) / 2.0;
            let y = wa.top as f32 + (ah - h) / 2.0;
            RECT { left: x as i32, top: y as i32, right: (x + w) as i32, bottom: (y + h) as i32 }
        }
    }

    pub fn preferred_size(item: &Item, scale: f32, image: Option<(u32, u32)>, aw: f32, ah: f32) -> (f32, f32) {
        let s = |v: f32| v * scale;
        let maxw = aw * 0.72;
        let maxh = ah * 0.8;
        let (w, h) = if let Some((iw, ih)) = image {
            let ch = maxh - s(TITLE_H);
            let k = (maxw / iw as f32).min(ch / ih as f32).min(scale.max(1.0));
            ((iw as f32 * k).max(s(360.0)), (ih as f32 * k).max(s(220.0)) + s(TITLE_H))
        } else if item.dir {
            (s(560.0), s(300.0))
        } else if is_image(&item.ext) {
            (s(800.0), s(600.0))
        } else if is_text(&item.ext) {
            (s(820.0), s(660.0))
        } else if preview_handler(&item.ext).is_some() {
            (s(940.0), s(720.0))
        } else {
            (s(560.0), s(300.0))
        };
        (w.min(maxw.max(s(360.0))), h.min(maxh.max(s(260.0))))
    }

    fn start_load(&mut self) {
        self.gen += 1;
        self.kind = Kind::Loading;
        self.text = None;
        self.image = None;
        self.image_bmp = None;
        self.icon = None;
        self.icon_bmp = None;
        self.folder_count = None;
        self.open_with = None;
        self.ai_ready = false;
        self.ai_checked = false;
        self.stop_summary();
        self.summary = None;
        self.clsid = None;
        self.unload_handler();
        self.handler_error = None;
        load(self.item.clone(), self.gen, self.tx.clone(), self.main);
    }

    /// Shows another item (arrow keys move the selection while the panel is open).
    pub fn show_item(&mut self, item: Item) {
        if item.path.eq_ignore_ascii_case(&self.item.path) {
            return;
        }
        self.item = item;
        if self.is_window() {
            unsafe {
                let _ = SetWindowTextW(self.frame, &HSTRING::from(self.item.name.as_str()));
            }
            // keep the centre, take the size for the new kind of content
            if self.anim.is_none() {
                let r = Self::target_rect(HWND(self.main as *mut _), &self.item, self.gfx.scale, None);
                self.move_centered(r);
            }
        }
        self.start_load();
        self.invalidate();
    }

    fn move_centered(&mut self, target: RECT) {
        let mut cur = RECT::default();
        unsafe {
            let _ = GetWindowRect(self.frame, &mut cur);
        }
        let (w, h) = (target.right - target.left, target.bottom - target.top);
        let cx = (cur.left + cur.right) / 2;
        let cy = (cur.top + cur.bottom) / 2;
        unsafe {
            let _ = SetWindowPos(self.frame, None, cx - w / 2, cy - h / 2, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
        }
        self.lw = w as f32;
        self.lh = h as f32;
        self.layout_children();
    }

    /// Takes data from the workers. Returns true if something changed.
    pub fn pump(&mut self) -> bool {
        let mut any = false;
        while let Ok((gen, l)) = self.rx.try_recv() {
            if gen != self.gen {
                continue;
            }
            any = true;
            match l {
                Loaded::Image(w, h, px) => {
                    if !self.is_window() {
                        // headless: the bitmap takes the picture's proportions
                        let (pw, ph) = Self::preferred_size(&self.item, 1.0, Some((w, h)), 1920.0, 1040.0);
                        self.gfx.resize(pw as u32, ph as u32);
                        self.lw = pw;
                        self.lh = ph;
                    }
                    self.image = Some((w, h, px));
                    self.image_bmp = None;
                    self.kind = Kind::Image;
                    if self.is_window() {
                        let r = Self::target_rect(HWND(self.main as *mut _), &self.item, self.gfx.scale, Some((w, h)));
                        if let Some(a) = self.anim.as_mut() {
                            if !a.closing {
                                a.to = r;
                                self.lw = (r.right - r.left) as f32;
                                self.lh = (r.bottom - r.top) as f32;
                            }
                        } else {
                            self.move_centered(r);
                        }
                    }
                }
                Loaded::Text { text, code, truncated } => {
                    self.text = Some(TextView::new(&text, code, truncated));
                    self.kind = Kind::Text;
                }
                Loaded::Icon(px) => {
                    self.icon = px;
                    self.icon_bmp = None;
                    if self.kind == Kind::Loading {
                        self.kind = Kind::Info;
                    }
                }
                Loaded::FolderCount(n) => self.folder_count = Some(n),
                Loaded::OpenWith(a) => self.open_with = a,
                Loaded::Handler(c) => {
                    self.clsid = Some(c);
                    self.start_handler();
                }
                Loaded::AiReady(ok) => {
                    self.ai_ready = ok;
                    self.ai_checked = true;
                }
                Loaded::Summary(e) => {
                    if let Some(s) = self.summary.as_mut() {
                        match e {
                            ai::Event::Text(t) => s.text = t,
                            ai::Event::Done => s.done = true,
                            ai::Event::Error(e) => {
                                s.error = Some(f1(T::AiFailed, &e));
                                s.done = true;
                            }
                            ai::Event::NoModel(m) => {
                                s.error = Some(f1(T::AiNoModel, &m));
                                s.done = true;
                            }
                            ai::Event::Offline => {
                                s.error = Some(tr(T::AiOffline).to_string());
                                s.done = true;
                            }
                        }
                    }
                }
            }
        }
        if any {
            self.invalidate();
        }
        any
    }

    pub fn summary_done(&self) -> bool {
        self.summary.as_ref().map(|s| s.done).unwrap_or(true)
    }

    pub fn summary_text(&self) -> String {
        self.summary.as_ref().map(|s| s.error.clone().unwrap_or_else(|| s.text.clone())).unwrap_or_default()
    }

    pub fn loading(&self) -> bool {
        self.kind == Kind::Loading
    }

    // ---- Preview handler --------------------------------------------------------------------

    fn handler_rect(&self) -> RECT {
        let s = self.gfx.scale;
        RECT { left: 0, top: (TITLE_H * s) as i32, right: self.lw as i32, bottom: self.lh as i32 }
    }

    /// Starts the shell preview handler in a child window. Its COM calls can pump messages,
    /// so this runs deferred (no App borrow alive).
    fn start_handler(&mut self) {
        let Some(clsid) = self.clsid else { return };
        // offscreen (headless) mode hosts the handler in the hidden main window
        let parent = if self.is_window() { self.frame } else { HWND(self.main as *mut _) };
        let path = self.item.path.clone();
        let gen = self.gen;
        let rc = self.handler_rect();
        let visible = self.is_window() && self.anim.is_none();
        crate::defer(move || {
            let res = unsafe { create_handler(clsid, &path, parent, rc, visible) };
            crate::with_app(|a| a.ql_handler_ready(gen, res));
        });
    }

    pub fn handler_ready(&mut self, gen: u64, res: std::result::Result<(IPreviewHandler, HWND), String>) {
        match res {
            Ok((ph, host)) => {
                if gen != self.gen {
                    unsafe {
                        let _ = ph.Unload();
                        let _ = DestroyWindow(host);
                    }
                    return;
                }
                self.handler = Some(Handler { ph, host });
                self.kind = Kind::Handler;
                self.layout_children();
            }
            Err(e) => {
                if gen == self.gen {
                    crate::theme::dlog(&format!("preview handler failed: {e}"));
                    self.handler_error = Some(e);
                }
            }
        }
        self.invalidate();
    }

    pub fn handler_active(&self) -> bool {
        self.handler.is_some()
    }

    fn unload_handler(&mut self) {
        if let Some(h) = self.handler.take() {
            unsafe {
                let _ = h.ph.Unload();
                let _ = DestroyWindow(h.host);
            }
        }
    }

    /// Places the canvas and the preview handler's host window.
    pub fn layout_children(&mut self) {
        if !self.is_window() {
            return;
        }
        let mut rc = RECT::default();
        unsafe {
            let _ = GetClientRect(self.frame, &mut rc);
        }
        let (w, h) = (rc.right - rc.left, rc.bottom - rc.top);
        let animating = self.anim.is_some();
        if !animating {
            // the user resized the panel: lay the content out for the new size
            self.lw = w as f32;
            self.lh = h as f32;
        }
        let title = (TITLE_H * self.gfx.scale) as i32;
        let ch = if self.handler.is_some() && !animating { title } else { h };
        // the canvas' WM_SIZE can arrive while the App is busy (skipped): size the target here
        self.gfx.resize(w.max(1) as u32, ch.max(1) as u32);
        unsafe {
            if let Some(hd) = &self.handler {
                // the handler draws below the title bar; the canvas only keeps the title bar
                let _ = MoveWindow(self.canvas, 0, 0, w, ch, true);
                let hr = RECT { left: 0, top: title, right: w, bottom: h };
                let _ = MoveWindow(hd.host, 0, title, w, h - title, true);
                let _ = ShowWindow(hd.host, if animating { SW_HIDE } else { SW_SHOWNA });
                let inner = RECT { left: 0, top: 0, right: hr.right - hr.left, bottom: hr.bottom - hr.top };
                let _ = hd.ph.SetRect(&inner);
            } else {
                let _ = MoveWindow(self.canvas, 0, 0, w, h, true);
            }
        }
    }

    // ---- Animation ---------------------------------------------------------------------------

    /// Starts the zoom back into `to` (the icon), or a shrink to the centre.
    pub fn begin_close(&mut self, to: Option<RECT>) {
        if !self.is_window() {
            return;
        }
        self.stop_summary();
        if let Some(h) = &self.handler {
            unsafe {
                let _ = ShowWindow(h.host, SW_HIDE);
            }
        }
        let mut cur = RECT::default();
        unsafe {
            let _ = GetWindowRect(self.frame, &mut cur);
        }
        self.lw = (cur.right - cur.left) as f32;
        self.lh = (cur.bottom - cur.top) as f32;
        let end = to.unwrap_or_else(|| {
            let cx = (cur.left + cur.right) / 2;
            let cy = (cur.top + cur.bottom) / 2;
            RECT { left: cx - 30, top: cy - 22, right: cx + 30, bottom: cy + 22 }
        });
        self.anim = Some(Anim { start: Instant::now(), from: cur, to: end, closing: true });
        ANIMATING.store(true, Ordering::Relaxed);
        self.layout_children();
        unsafe {
            SetTimer(self.frame, T_QL, 10, None);
        }
    }

    pub fn closing(&self) -> bool {
        self.anim.as_ref().map(|a| a.closing).unwrap_or(false)
    }

    /// One animation frame. Returns false when a closing animation has finished (destroy).
    pub fn tick(&mut self) -> bool {
        let Some(a) = &self.anim else {
            unsafe {
                let _ = KillTimer(self.frame, T_QL);
            }
            return true;
        };
        let t = (a.start.elapsed().as_secs_f32() * 1000.0 / ANIM_MS).min(1.0);
        let e = ease_out(t);
        let r = lerp_rect(a.from, a.to, e);
        let closing = a.closing;
        let done = t >= 1.0;
        unsafe {
            let _ = SetWindowPos(self.frame, None, r.left, r.top, (r.right - r.left).max(1), (r.bottom - r.top).max(1), SWP_NOZORDER | SWP_NOACTIVATE);
        }
        if done {
            self.anim = None;
            ANIMATING.store(false, Ordering::Relaxed);
            unsafe {
                let _ = KillTimer(self.frame, T_QL);
            }
            if closing {
                return false;
            }
        }
        self.layout_children();
        self.invalidate();
        true
    }

    pub fn invalidate(&self) {
        if self.is_window() {
            unsafe {
                let _ = windows::Win32::Graphics::Gdi::InvalidateRect(self.canvas, None, false);
            }
        }
    }

    pub fn destroy(&mut self) {
        if self.anim.take().is_some() {
            ANIMATING.store(false, Ordering::Relaxed);
        }
        self.stop_summary();
        self.unload_handler();
        if self.is_window() {
            unsafe {
                let _ = DestroyWindow(self.frame);
            }
            self.frame = HWND::default();
        }
    }

    // ---- Summary ---------------------------------------------------------------------------

    /// Pictures can be marked up in QuasarOS (when it runs).
    pub fn can_markup(&self) -> bool {
        self.kind == Kind::Image && crate::ops::markup_possible(&self.item.path)
    }

    fn markup_rect(&self) -> Option<Rect> {
        if !self.can_markup() {
            return None;
        }
        let o = self.summarize_rect().unwrap_or_else(|| self.open_rect());
        let w = self.gfx.text_w(tr(T::Markup), self.s(13.0), Weight::Regular) + self.s(24.0);
        Some(rect(o.left - self.s(8.0) - w, o.top, w, o.bottom - o.top))
    }

    /// Live Text, left of Markup (the same pictures, QuasarOS does the reading)
    fn copytext_rect(&self) -> Option<Rect> {
        let m = self.markup_rect()?;
        let w = self.gfx.text_w(tr(T::CopyText), self.s(13.0), Weight::Regular) + self.s(24.0);
        Some(rect(m.left - self.s(8.0) - w, m.top, w, m.bottom - m.top))
    }

    pub fn can_summarize(&self) -> bool {
        self.kind == Kind::Text && self.ai_ready
    }

    pub fn summarize(&mut self) {
        let Some(text) = self.text.as_ref().map(|tv| tv.lines.join("\n")) else { return };
        self.stop_summary();
        let stop = Arc::new(AtomicBool::new(false));
        self.summary = Some(Summary { text: String::new(), done: false, error: None, stop: stop.clone() });
        let name = self.item.name.clone();
        let tx = self.tx.clone();
        let gen = self.gen;
        let main = self.main;
        let model = ai::model();
        std::thread::spawn(move || {
            ai::summarize(&model, &name, &text, stop, |e| {
                let _ = tx.send((gen, Loaded::Summary(e)));
                unsafe {
                    let _ = PostMessageW(HWND(main as *mut _), WM_QL, WPARAM(0), LPARAM(0));
                }
            });
        });
        self.invalidate();
    }

    fn stop_summary(&mut self) {
        if let Some(s) = &self.summary {
            s.stop.store(true, Ordering::Relaxed);
        }
    }

    // ---- Layout and painting ------------------------------------------------------------------

    fn s(&self, v: f32) -> f32 {
        v * self.gfx.scale
    }

    fn close_rect(&self) -> Rect {
        let s = self.gfx.scale;
        rect(12.0 * s, (TITLE_H * s - 22.0 * s) / 2.0, 22.0 * s, 22.0 * s)
    }

    fn open_label(&self) -> String {
        if self.item.dir {
            tr(T::Open).to_string()
        } else {
            match &self.open_with {
                Some(a) => f1(T::OpenWithApp, a),
                None => tr(T::Open).to_string(),
            }
        }
    }

    fn open_rect(&self) -> Rect {
        let w = self.gfx.text_w(&self.open_label(), self.s(13.0), Weight::Regular) + self.s(24.0);
        let w = w.min(self.lw * 0.4);
        rect(self.lw - self.s(12.0) - w, (self.s(TITLE_H) - self.s(26.0)) / 2.0, w, self.s(26.0))
    }

    fn summarize_rect(&self) -> Option<Rect> {
        if !self.can_summarize() {
            return None;
        }
        let o = self.open_rect();
        let w = self.gfx.text_w(tr(T::Summarize), self.s(13.0), Weight::Regular) + self.s(40.0);
        Some(rect(o.left - self.s(8.0) - w, o.top, w, o.bottom - o.top))
    }

    fn body_rect(&self) -> Rect {
        ltrb(0.0, self.s(TITLE_H), self.lw, self.lh)
    }

    fn summary_rect(&self) -> Option<Rect> {
        self.summary.as_ref()?;
        let b = self.body_rect();
        let h = ((b.bottom - b.top) * 0.38).max(self.s(140.0));
        Some(ltrb(b.left, b.bottom - h, b.right, b.bottom))
    }

    fn summary_close_rect(&self) -> Option<Rect> {
        let r = self.summary_rect()?;
        Some(rect(r.right - self.s(34.0), r.top + self.s(10.0), self.s(22.0), self.s(22.0)))
    }

    pub fn hit(&self, x: f32, y: f32) -> QlHot {
        if inside(&self.close_rect(), x, y) {
            return QlHot::Close;
        }
        if inside(&self.open_rect(), x, y) {
            return QlHot::OpenWith;
        }
        if self.summarize_rect().map(|r| inside(&r, x, y)).unwrap_or(false) {
            return QlHot::Summarize;
        }
        if self.markup_rect().map(|r| inside(&r, x, y)).unwrap_or(false) {
            return QlHot::Markup;
        }
        if self.copytext_rect().map(|r| inside(&r, x, y)).unwrap_or(false) {
            return QlHot::CopyText;
        }
        if self.summary_close_rect().map(|r| inside(&r, x, y)).unwrap_or(false) {
            return QlHot::SummaryClose;
        }
        if y >= self.s(TITLE_H) {
            return QlHot::Body;
        }
        QlHot::None
    }

    /// Title bar areas without buttons move the window.
    pub fn is_caption(&self, x: f32, y: f32) -> bool {
        y < self.s(TITLE_H) && self.hit(x, y) == QlHot::None
    }

    pub fn close_summary(&mut self) {
        self.stop_summary();
        self.summary = None;
        self.invalidate();
    }

    pub fn wheel(&mut self, delta: i32) {
        let step = self.s(16.0) * 3.0 * delta as f32 / 120.0;
        if let Some(tv) = self.text.as_mut() {
            tv.scroll = (tv.scroll - step).max(0.0);
        }
        self.invalidate();
    }

    pub fn paint(&mut self, t: &Theme) {
        if self.is_window() {
            if !self.gfx.ensure(self.canvas) {
                return;
            }
        } else if self.gfx.rt.is_none() {
            return;
        }
        // during the zoom the finished layout is drawn scaled into the current window size
        let (mut sx, mut sy) = (1.0, 1.0);
        if self.is_window() && self.anim.is_some() {
            let mut rc = RECT::default();
            unsafe {
                let _ = GetClientRect(self.canvas, &mut rc);
            }
            sx = (rc.right - rc.left) as f32 / self.lw.max(1.0);
            sy = (rc.bottom - rc.top) as f32 / self.lh.max(1.0);
        }
        unsafe {
            self.gfx.rt().BeginDraw();
            self.gfx.rt().Clear(Some(&t.bg));
        }
        self.gfx.set_scale_transform(sx, sy);
        self.paint_body(t);
        self.paint_title(t);
        self.gfx.reset_transform();
        let r = unsafe { self.gfx.rt().EndDraw(None, None) };
        if r.is_err() {
            self.gfx.drop_target();
            self.image_bmp = None;
            self.icon_bmp = None;
            self.invalidate();
        }
    }

    fn paint_title(&mut self, t: &Theme) {
        let s = self.gfx.scale;
        let g = &self.gfx;
        let bar = ltrb(0.0, 0.0, self.lw, TITLE_H * s);
        g.fill(bar, t.toolbar);
        g.fill(ltrb(0.0, bar.bottom - 1.0, self.lw, bar.bottom), t.sep);
        // close button (circled x)
        let c = self.close_rect();
        let (cx, cy) = ((c.left + c.right) / 2.0, (c.top + c.bottom) / 2.0);
        g.fill_circle(cx, cy, 10.0 * s, if self.hot == QlHot::Close { t.hover } else { t.field });
        let k = 3.6 * s;
        g.line(cx - k, cy - k, cx + k, cy + k, t.text2, 1.6 * s);
        g.line(cx - k, cy + k, cx + k, cy - k, t.text2, 1.6 * s);
        // buttons at the right
        let o = self.open_rect();
        let label = self.open_label();
        g.fill_rr(o, 6.0 * s, if self.hot == QlHot::OpenWith { with_alpha(t.accent, 0.85) } else { t.field });
        g.text(&label, inflate(&o, -8.0 * s), 13.0 * s, Weight::Regular, if self.hot == QlHot::OpenWith { hex(0xFFFFFF, 1.0) } else { t.text }, Align::Center);
        let mut right = o.left - 8.0 * s;
        if let Some(sr) = self.summarize_rect() {
            let busy = self.summary.as_ref().map(|x| !x.done).unwrap_or(false);
            g.fill_rr(sr, 6.0 * s, if self.hot == QlHot::Summarize { with_alpha(t.accent, 0.85) } else { with_alpha(t.accent, 0.16) });
            let fg = if self.hot == QlHot::Summarize { hex(0xFFFFFF, 1.0) } else { t.accent };
            sparkle(g, sr.left + 16.0 * s, (sr.top + sr.bottom) / 2.0, 6.0 * s, fg, busy);
            g.text(tr(T::Summarize), ltrb(sr.left + 28.0 * s, sr.top, sr.right - 8.0 * s, sr.bottom), 13.0 * s, Weight::Medium, fg, Align::Left);
            right = sr.left - 8.0 * s;
        }
        if let Some(mr) = self.markup_rect() {
            let on = self.hot == QlHot::Markup;
            g.fill_rr(mr, 6.0 * s, if on { with_alpha(t.accent, 0.85) } else { t.field });
            g.text(tr(T::Markup), inflate(&mr, -8.0 * s), 13.0 * s, Weight::Regular, if on { hex(0xFFFFFF, 1.0) } else { t.text }, Align::Center);
            right = mr.left - 8.0 * s;
        }
        if let Some(cr) = self.copytext_rect() {
            let on = self.hot == QlHot::CopyText;
            g.fill_rr(cr, 6.0 * s, if on { with_alpha(t.accent, 0.85) } else { t.field });
            g.text(tr(T::CopyText), inflate(&cr, -8.0 * s), 13.0 * s, Weight::Regular, if on { hex(0xFFFFFF, 1.0) } else { t.text }, Align::Center);
            right = cr.left - 8.0 * s;
        }
        // title: name centred (as long as it does not hit the buttons)
        let left = c.right + 12.0 * s;
        let room = ltrb(left, 0.0, right, bar.bottom);
        let name = self.item.name.clone();
        let tw = g.text_w(&name, 13.0 * s, Weight::Semibold);
        let cxw = self.lw / 2.0;
        let tr_ = if cxw - tw / 2.0 >= room.left && cxw + tw / 2.0 <= room.right { ltrb(cxw - tw / 2.0 - 2.0, 0.0, cxw + tw / 2.0 + 2.0, bar.bottom) } else { room };
        g.text(&name, tr_, 13.0 * s, Weight::Semibold, t.text, Align::Center);
    }

    fn paint_body(&mut self, t: &Theme) {
        let s = self.gfx.scale;
        let body = self.body_rect();
        let sum = self.summary_rect();
        let area = match sum {
            Some(r) => ltrb(body.left, body.top, body.right, r.top),
            None => body,
        };
        match self.kind {
            Kind::Loading => {
                self.gfx.text(tr(T::Loading), area, 13.0 * s, Weight::Regular, t.text2, Align::Center);
            }
            Kind::Image => self.paint_image(area, t),
            Kind::Text => self.paint_text(area, t),
            Kind::Info => self.paint_info(area, t),
            Kind::Handler => {
                // the handler's own window covers this area; offscreen renders show the info
                if !self.is_window() {
                    self.paint_info(area, t);
                }
            }
        }
        if let Some(r) = sum {
            self.paint_summary(r, t);
        }
    }

    fn paint_image(&mut self, area: Rect, t: &Theme) {
        let Some((w, h, px)) = &self.image else { return };
        if self.image_bmp.is_none() {
            self.image_bmp = self.gfx.bitmap(*w, *h, px);
        }
        let Some(b) = &self.image_bmp else { return };
        let (aw, ah) = (area.right - area.left, area.bottom - area.top);
        let k = (aw / *w as f32).min(ah / *h as f32).min(self.gfx.scale.max(1.0) * 2.0);
        let (dw, dh) = (*w as f32 * k, *h as f32 * k);
        let r = rect(area.left + (aw - dw) / 2.0, area.top + (ah - dh) / 2.0, dw, dh);
        let _ = t;
        self.gfx.draw_bitmap(b, r, 1.0);
    }

    fn paint_text(&mut self, area: Rect, t: &Theme) {
        let s = self.gfx.scale;
        let Some(tv) = self.text.as_mut() else { return };
        let page = if t.dark { hex(0x1A1A1C, 1.0) } else { hex(0xFFFFFF, 1.0) };
        self.gfx.fill(area, page);
        let size = if tv.code { 12.5 * s } else { 14.0 * s };
        let fmt = self.gfx.fmt_para(size, Weight::Regular, tv.code);
        let pad = 18.0 * s;
        let width = (area.right - area.left - 2.0 * pad - 10.0 * s).max(40.0);
        if (tv.width - width).abs() > 0.5 {
            tv.width = width;
            for h in tv.heights.iter_mut() {
                *h = 0.0;
            }
        }
        let line_h = size * 1.45;
        let char_w = size * if tv.code { 0.6 } else { 0.5 };
        let view = area.bottom - area.top;
        let note_h = if tv.truncated { 28.0 * s } else { 0.0 };
        let total = tv.total(line_h, char_w) + 2.0 * pad + note_h;
        tv.scroll = tv.scroll.clamp(0.0, (total - view).max(0.0));
        self.gfx.clip(area);
        let mut y = area.top + pad - tv.scroll;
        for i in 0..tv.lines.len() {
            let est = tv.estimate(i, line_h, char_w);
            if y + est < area.top {
                y += est;
                continue;
            }
            if y > area.bottom {
                break;
            }
            let line = if tv.lines[i].is_empty() { " " } else { tv.lines[i].as_str() };
            if let Some(l) = self.gfx.make_layout(line, &fmt, width) {
                let h = Gfx::layout_height(&l).max(line_h * 0.9);
                tv.heights[i] = h;
                self.gfx.draw_layout(&l, area.left + pad, y, t.text);
                y += h;
            } else {
                y += est;
            }
        }
        if tv.truncated && y < area.bottom {
            let note = f1(T::PreviewCut, &i18n::size(TEXT_MAX as u64));
            self.gfx.text(&note, ltrb(area.left + pad, y + 6.0 * s, area.right - pad, y + note_h), 11.5 * s, Weight::Regular, t.text2, Align::Left);
        }
        // scroll bar
        if total > view {
            let th = (view / total * view).max(30.0 * s);
            let ty = area.top + tv.scroll / (total - view) * (view - th);
            self.gfx.fill_rr(rect(area.right - 8.0 * s, ty + 2.0 * s, 5.0 * s, th - 4.0 * s), 2.5 * s, if t.dark { rgba(1.0, 1.0, 1.0, 0.3) } else { rgba(0.0, 0.0, 0.0, 0.28) });
        }
        self.gfx.unclip();
    }

    fn paint_info(&mut self, area: Rect, t: &Theme) {
        let s = self.gfx.scale;
        let isz = 128.0 * s;
        let (aw, ah) = (area.right - area.left, area.bottom - area.top);
        let block_w = (isz + 24.0 * s + 300.0 * s).min(aw - 32.0 * s);
        let x0 = area.left + (aw - block_w) / 2.0;
        let ir = rect(x0, area.top + (ah - isz) / 2.0, isz, isz);
        if self.item.dir {
            icons::folder(&self.gfx, ir, icons::Glyph::None);
        } else {
            if self.icon_bmp.is_none() {
                if let Some((w, h, px)) = &self.icon {
                    self.icon_bmp = self.gfx.bitmap(*w, *h, px);
                }
            }
            match &self.icon_bmp {
                Some(b) => self.gfx.draw_bitmap(b, ir, 1.0),
                None => icons::document(&self.gfx, ir, &icons::category(&self.item.ext), None),
            }
        }
        let tx = ir.right + 24.0 * s;
        let tr_ = area.right - 16.0 * s;
        let mut y = ir.top + 14.0 * s;
        let g = &self.gfx;
        g.text(&self.item.name, ltrb(tx, y, tr_, y + 28.0 * s), 20.0 * s, Weight::Semibold, t.text, Align::Left);
        y += 34.0 * s;
        let kind = fsys::type_name(&self.item.ext, self.item.dir);
        let detail = if self.item.dir {
            match self.folder_count {
                Some(n) => format!("{kind}{}{}", i18n::comma(), i18n::items(n)),
                None => kind,
            }
        } else {
            format!("{kind}{}{}", i18n::comma(), i18n::size(self.item.size))
        };
        g.text(&detail, ltrb(tx, y, tr_, y + 20.0 * s), 13.0 * s, Weight::Regular, t.text2, Align::Left);
        y += 22.0 * s;
        let date = f1(T::Modified, &fsys::fmt_date(self.item.mtime));
        g.text(&date, ltrb(tx, y, tr_, y + 20.0 * s), 13.0 * s, Weight::Regular, t.text2, Align::Left);
    }

    fn paint_summary(&mut self, r: Rect, t: &Theme) {
        let s = self.gfx.scale;
        let g = &self.gfx;
        g.fill(r, t.sidebar);
        g.fill(ltrb(r.left, r.top, r.right, r.top + 1.0), t.sep);
        let busy = self.summary.as_ref().map(|x| !x.done).unwrap_or(false);
        sparkle(g, r.left + 24.0 * s, r.top + 21.0 * s, 6.5 * s, t.accent, busy);
        g.text(tr(T::Summary), ltrb(r.left + 38.0 * s, r.top + 8.0 * s, r.right - 60.0 * s, r.top + 34.0 * s), 13.0 * s, Weight::Semibold, t.text, Align::Left);
        g.text("Quasar Intelligence", ltrb(r.left + 38.0 * s, r.top + 8.0 * s, r.right - 48.0 * s, r.top + 34.0 * s), 11.0 * s, Weight::Regular, t.text2, Align::Right);
        if let Some(c) = self.summary_close_rect() {
            let (cx, cy) = ((c.left + c.right) / 2.0, (c.top + c.bottom) / 2.0);
            if self.hot == QlHot::SummaryClose {
                g.fill_circle(cx, cy, 10.0 * s, t.hover);
            }
            let k = 3.4 * s;
            g.line(cx - k, cy - k, cx + k, cy + k, t.text2, 1.5 * s);
            g.line(cx - k, cy + k, cx + k, cy - k, t.text2, 1.5 * s);
        }
        let (text, err) = match &self.summary {
            Some(x) => match &x.error {
                Some(e) => (e.clone(), true),
                None if x.text.is_empty() => (tr(T::Summarizing).to_string(), true),
                None => (x.text.clone(), false),
            },
            None => return,
        };
        let fmt = g.fmt_para(13.5 * s, Weight::Regular, false);
        let area = ltrb(r.left + 24.0 * s, r.top + 42.0 * s, r.right - 24.0 * s, r.bottom - 12.0 * s);
        if let Some(l) = g.make_layout(&text, &fmt, area.right - area.left) {
            g.clip(area);
            g.draw_layout(&l, area.left, area.top, if err { t.text2 } else { t.text });
            g.unclip();
        }
    }
}

/// Four-point sparkle (Quasar Intelligence); `busy` draws it outlined.
fn sparkle(g: &Gfx, cx: f32, cy: f32, r: f32, c: crate::theme::Color, busy: bool) {
    let k = r * 0.28;
    if let Some(geo) = g.path(|p| unsafe {
        p.BeginFigure(pt(cx, cy - r), windows::Win32::Graphics::Direct2D::Common::D2D1_FIGURE_BEGIN_FILLED);
        p.AddLine(pt(cx + k, cy - k));
        p.AddLine(pt(cx + r, cy));
        p.AddLine(pt(cx + k, cy + k));
        p.AddLine(pt(cx, cy + r));
        p.AddLine(pt(cx - k, cy + k));
        p.AddLine(pt(cx - r, cy));
        p.AddLine(pt(cx - k, cy - k));
        p.EndFigure(windows::Win32::Graphics::Direct2D::Common::D2D1_FIGURE_END_CLOSED);
    }) {
        if busy {
            g.stroke_geom(&geo, c, (r * 0.16).max(1.0));
        } else {
            g.fill_geom(&geo, c);
        }
    }
}

/// Creates the host window and runs the preview handler in it.
unsafe fn create_handler(clsid: GUID, path: &str, parent: HWND, rc: RECT, visible: bool) -> std::result::Result<(IPreviewHandler, HWND), String> {
    register();
    let inst = windows::Win32::System::LibraryLoader::GetModuleHandleW(None).map_err(|e| e.to_string())?;
    let host = CreateWindowExW(
        WINDOW_EX_STYLE(0),
        w!("QuasarFilesQuickLookHost"),
        w!(""),
        WS_CHILD | WS_CLIPSIBLINGS | WS_CLIPCHILDREN | if visible { WS_VISIBLE } else { WINDOW_STYLE(0) },
        rc.left,
        rc.top,
        (rc.right - rc.left).max(1),
        (rc.bottom - rc.top).max(1),
        parent,
        None,
        inst,
        None,
    )
    .map_err(|e| e.to_string())?;
    let fail = |e: windows::core::Error| {
        let _ = DestroyWindow(host);
        format!("{:08X} {}", e.code().0 as u32, e.message())
    };
    // Explorer runs handlers out of process (prevhost.exe); fall back to in-process ones
    let ph: IPreviewHandler = CoCreateInstance(&clsid, None, CLSCTX_LOCAL_SERVER).or_else(|_| CoCreateInstance(&clsid, None, CLSCTX_INPROC_SERVER)).map_err(fail)?;
    let hpath = HSTRING::from(path);
    let mut ok = false;
    if let Ok(i) = ph.cast::<IInitializeWithItem>() {
        if let Ok(it) = SHCreateItemFromParsingName::<_, _, IShellItem>(&hpath, None) {
            ok = i.Initialize(&it, STGM_READ.0).is_ok();
        }
    }
    if !ok {
        if let Ok(i) = ph.cast::<windows::Win32::UI::Shell::PropertiesSystem::IInitializeWithFile>() {
            ok = i.Initialize(&hpath, STGM_READ.0).is_ok();
        }
    }
    if !ok {
        if let Ok(i) = ph.cast::<windows::Win32::UI::Shell::PropertiesSystem::IInitializeWithStream>() {
            if let Ok(st) = SHCreateStreamOnFileEx(&hpath, (STGM_READ | STGM_SHARE_DENY_NONE).0, 0, false, None) {
                ok = i.Initialize(&st, STGM_READ.0).is_ok();
            }
        }
    }
    if !ok {
        let _ = DestroyWindow(host);
        return Err("handler could not be initialised".into());
    }
    let inner = RECT { left: 0, top: 0, right: rc.right - rc.left, bottom: rc.bottom - rc.top };
    ph.SetWindow(host, &inner).map_err(fail)?;
    ph.DoPreview().map_err(fail)?;
    Ok((ph, host))
}

fn register() {
    use std::sync::Once;
    static ONCE: Once = Once::new();
    ONCE.call_once(|| unsafe {
        let inst = windows::Win32::System::LibraryLoader::GetModuleHandleW(None).unwrap();
        let cursor = LoadCursorW(None, IDC_ARROW).unwrap_or_default();
        let classes: [(PCWSTR, WNDPROC, WNDCLASS_STYLES); 3] = [
            (w!("QuasarFilesQuickLook"), Some(crate::ql_frame_proc), WNDCLASS_STYLES(0)),
            (w!("QuasarFilesQuickLookCanvas"), Some(crate::ql_canvas_proc), CS_DBLCLKS),
            (w!("QuasarFilesQuickLookHost"), Some(host_proc), WNDCLASS_STYLES(0)),
        ];
        for (name, proc_, style) in classes {
            let wc = WNDCLASSEXW { cbSize: std::mem::size_of::<WNDCLASSEXW>() as u32, style, lpfnWndProc: proc_, hInstance: inst.into(), hCursor: cursor, lpszClassName: name, ..Default::default() };
            RegisterClassExW(&wc);
        }
    });
}

extern "system" fn host_proc(hwnd: HWND, msg: u32, wp: WPARAM, lp: LPARAM) -> LRESULT {
    unsafe {
        if msg == WM_MOUSEACTIVATE {
            return LRESULT(MA_NOACTIVATE as isize);
        }
        DefWindowProcW(hwnd, msg, wp, lp)
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn text_decoding() {
        assert_eq!(decode_text(b"\xEF\xBB\xBFhallo").unwrap(), "hallo");
        assert_eq!(decode_text(&[0xFF, 0xFE, b'h', 0, b'i', 0]).unwrap(), "hi");
        // a multi-byte character cut at the 200 KB limit is dropped, not a reason for ANSI
        assert_eq!(decode_text("aä".as_bytes()[..2].as_ref()).unwrap(), "a");
        assert!(decode_text(b"\x00\x01binary").is_none());
        // Windows-1252 text
        assert_eq!(decode_text(b"Gr\xfc\xdfe").unwrap(), "Grüße");
    }

    #[test]
    fn text_view_splits_long_lines() {
        let long = "x".repeat(4500);
        let tv = TextView::new(&format!("a\r\n\tb\n{long}\n\n"), true, false);
        assert_eq!(tv.lines[0], "a");
        assert_eq!(tv.lines[1], "    b");
        assert_eq!(tv.lines.len(), 5); // a, b, 2000, 2000, 500
        assert_eq!(tv.lines[4].len(), 500);
    }

    #[test]
    fn classification() {
        assert!(is_image("png") && is_text("md") && is_code("rs") && !is_text("pdf") && is_video("mp4"));
    }
}
