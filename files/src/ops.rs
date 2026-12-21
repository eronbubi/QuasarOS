// Shell operations. File changes go through IFileOperation (undo, recycle bin, progress and
// conflict dialogs exactly like Explorer) on their own STA threads.
use crate::fsys;
use crate::i18n::{tr, T};
use std::cell::{Cell, RefCell};
use std::mem::ManuallyDrop;
use std::time::Instant;
use std::sync::atomic::{AtomicUsize, Ordering};
use windows::core::*;
use windows::Win32::Foundation::*;
use windows::Win32::System::Com::*;
use windows::Win32::System::DataExchange::*;
use windows::Win32::System::Memory::*;
use windows::Win32::System::Ole::*;
use windows::Win32::UI::Shell::Common::ITEMIDLIST;
use windows::Win32::UI::Shell::*;
use windows::Win32::UI::WindowsAndMessaging::*;

#[derive(Clone, Copy)]
pub struct SendHwnd(pub isize);
unsafe impl Send for SendHwnd {}
impl SendHwnd {
    pub fn get(self) -> HWND {
        HWND(self.0 as *mut _)
    }
}

pub fn hs(s: &str) -> HSTRING {
    HSTRING::from(s)
}

// ---- Shell items ------------------------------------------------------------------
pub fn item_array(paths: &[String]) -> Option<IShellItemArray> {
    let mut ids: Vec<*mut ITEMIDLIST> = Vec::new();
    for p in paths {
        let mut id: *mut ITEMIDLIST = std::ptr::null_mut();
        if unsafe { SHParseDisplayName(&hs(p), None, &mut id, 0, None) }.is_ok() && !id.is_null() {
            ids.push(id);
        }
    }
    if ids.is_empty() {
        return None;
    }
    let c: Vec<*const ITEMIDLIST> = ids.iter().map(|&p| p as *const _).collect();
    let arr = unsafe { SHCreateShellItemArrayFromIDLists(&c) }.ok();
    for id in ids {
        unsafe { ILFree(Some(id)) };
    }
    arr
}

pub fn data_object(paths: &[String]) -> Option<IDataObject> {
    let arr = item_array(paths)?;
    unsafe { arr.BindToHandler(None, &BHID_DataObject).ok() }
}

// ---- Opening ------------------------------------------------------------------------
pub fn open(hwnd: HWND, path: &str) {
    let file = hs(path);
    let dir = fsys::parent(path).map(|d| hs(&d)).unwrap_or_default();
    let mut si = SHELLEXECUTEINFOW {
        cbSize: std::mem::size_of::<SHELLEXECUTEINFOW>() as u32,
        hwnd,
        lpFile: PCWSTR(file.as_ptr()),
        lpDirectory: PCWSTR(dir.as_ptr()),
        nShow: SW_SHOWNORMAL.0,
        ..Default::default()
    };
    unsafe {
        let _ = ShellExecuteExW(&mut si);
    }
}

pub fn properties(hwnd: HWND, paths: &[String]) {
    if paths.len() == 1 {
        let file = hs(&paths[0]);
        let mut si = SHELLEXECUTEINFOW {
            cbSize: std::mem::size_of::<SHELLEXECUTEINFOW>() as u32,
            fMask: SEE_MASK_INVOKEIDLIST,
            hwnd,
            lpVerb: w!("properties"),
            lpFile: PCWSTR(file.as_ptr()),
            nShow: SW_SHOW.0,
            ..Default::default()
        };
        unsafe {
            let _ = ShellExecuteExW(&mut si);
        }
    } else if let Some(d) = data_object(paths) {
        unsafe {
            let _ = SHMultiFileProperties(&d, 0);
        }
    }
}

pub fn open_with_dialog(hwnd: HWND, path: &str) {
    let file = hs(path);
    let info = OPENASINFO { pcszFile: PCWSTR(file.as_ptr()), pcszClass: PCWSTR::null(), oaifInFlags: OAIF_ALLOW_REGISTRATION | OAIF_EXEC };
    unsafe {
        let _ = SHOpenWithDialog(hwnd, &info);
    }
}

fn take_pwstr(p: PWSTR) -> String {
    let s = unsafe { p.to_string().unwrap_or_default() };
    unsafe { CoTaskMemFree(Some(p.0 as *const _)) };
    s
}

/// Recommended apps for a file type: (display name, handler name).
pub fn handlers(ext: &str) -> Vec<(String, String)> {
    let mut out = Vec::new();
    if ext.is_empty() {
        return out;
    }
    let Ok(en) = (unsafe { SHAssocEnumHandlers(&hs(&format!(".{ext}")), ASSOC_FILTER_RECOMMENDED) }) else { return out };
    loop {
        let mut arr: [Option<IAssocHandler>; 1] = [None];
        let mut n = 0u32;
        if unsafe { en.Next(&mut arr, Some(&mut n)) }.is_err() || n == 0 {
            break;
        }
        let Some(h) = arr[0].take() else { break };
        let ui = unsafe { h.GetUIName() }.map(take_pwstr).unwrap_or_default();
        let name = unsafe { h.GetName() }.map(take_pwstr).unwrap_or_default();
        if !ui.is_empty() && !name.is_empty() && !out.iter().any(|(u, _): &(String, String)| *u == ui) {
            out.push((ui, name));
        }
        if out.len() >= 10 {
            break;
        }
    }
    out
}

pub fn open_with(paths: &[String], ext: &str, handler: &str) {
    let Ok(en) = (unsafe { SHAssocEnumHandlers(&hs(&format!(".{ext}")), ASSOC_FILTER_NONE) }) else { return };
    loop {
        let mut arr: [Option<IAssocHandler>; 1] = [None];
        let mut n = 0u32;
        if unsafe { en.Next(&mut arr, Some(&mut n)) }.is_err() || n == 0 {
            return;
        }
        let Some(h) = arr[0].take() else { return };
        let name = unsafe { h.GetName() }.map(take_pwstr).unwrap_or_default();
        if name == handler {
            if let Some(d) = data_object(paths) {
                unsafe {
                    let _ = h.Invoke(&d);
                }
            }
            return;
        }
    }
}

pub fn terminal(dir: &str) {
    // Windows Terminal treats ";" as a command separator, even inside a path.
    let ok = std::process::Command::new("wt.exe").args(["-d", &dir.replace(';', "\\;")]).spawn().is_ok();
    if !ok {
        let _ = std::process::Command::new("powershell.exe").args(["-NoExit", "-Command", &format!("Set-Location -LiteralPath '{}'", dir.replace('\'', "''"))]).spawn();
    }
}

pub fn new_window(path: &str) {
    if let Ok(exe) = std::env::current_exe() {
        let _ = std::process::Command::new(exe).arg(path).spawn();
    }
}

// ---- File operations (background STA threads) ---------------------------------------
pub enum Op {
    Recycle(Vec<String>),
    Delete(Vec<String>),
    Copy(Vec<String>, String),
    Move(Vec<String>, String),
    Rename(String, String),
    Duplicate(Vec<String>),
}

const FOF_NOCONFIRMATION_: u32 = 0x10;

/// Posted to the window when an operation thread ends.
pub const WM_OP_DONE: u32 = WM_APP + 50;
static RUNNING: AtomicUsize = AtomicUsize::new(0);

/// Number of copy/move/delete operations still running.
pub fn running() -> usize {
    RUNNING.load(Ordering::SeqCst)
}

pub fn run(hwnd: HWND, op: Op) {
    let h = SendHwnd(hwnd.0 as isize);
    RUNNING.fetch_add(1, Ordering::SeqCst);
    std::thread::spawn(move || unsafe {
        let _ = CoInitializeEx(None, COINIT_APARTMENTTHREADED);
        let _ = execute(h, op, false);
        CoUninitialize();
        RUNNING.fetch_sub(1, Ordering::SeqCst);
        let _ = PostMessageW(h.get(), WM_OP_DONE, WPARAM(0), LPARAM(0));
    });
}

/// Runs an operation on the calling (COM) thread and reports its progress to the Dynamic
/// Island. Returns the final state ("done", "cancel", "fail"). `silent` = no Windows dialogs
/// (tests).
unsafe fn execute(h: SendHwnd, op: Op, silent: bool) -> &'static str {
    // copy, move and delete report their progress to the QuasarOS Dynamic Island
    let label = match &op {
        Op::Recycle(p) | Op::Delete(p) | Op::Copy(p, _) | Op::Move(p, _) | Op::Duplicate(p) => Some(if p.len() == 1 { fsys::leaf(&p[0]) } else { crate::i18n::items(p.len() as u64) }),
        Op::Rename(..) => None,
    };
    let sink: Option<IFileOperationProgressSink> = label.map(|l| Progress::new(h, l));
    // colour tags follow a rename or a move (only for what really arrived at the new place).
    // When the new name was taken before (a conflict: replace or keep both), the item may
    // have ended up under another name: then its tags stay behind rather than land on the
    // wrong file.
    let join = |dir: &str, name: &str| if dir.ends_with('\\') { format!("{dir}{name}") } else { format!("{dir}\\{name}") };
    let tag_moves: Vec<(String, String)> = match &op {
        Op::Rename(p, name) => fsys::parent(p).map(|d| vec![(p.clone(), join(&d, name))]).unwrap_or_default(),
        Op::Move(ps, dest) => ps.iter().map(|p| (p.clone(), join(dest, &fsys::leaf(p)))).collect(),
        _ => Vec::new(),
    };
    let tag_moves: Vec<(String, String)> = tag_moves.into_iter().filter(|(_, to)| !fsys::exists(to)).collect();
    // a copy keeps the tags too (only for copies that did not exist before; renamed copies get none)
    let tag_copies: Vec<(String, String)> = match &op {
        Op::Copy(ps, dest) => ps.iter().filter(|p| crate::tags::get(p) != 0).map(|p| (p.clone(), join(dest, &fsys::leaf(p)))).filter(|(_, to)| !fsys::exists(to)).collect(),
        _ => Vec::new(),
    };
    let res = perform(h.get(), op, sink.as_ref(), silent);
    for (from, to) in &tag_moves {
        if !fsys::exists(from) && fsys::exists(to) {
            crate::tags::moved(from, to);
        }
    }
    for (from, to) in &tag_copies {
        if fsys::exists(to) {
            crate::tags::copied(from, to);
        }
    }
    let state = match &res {
        Ok(false) => "done",
        Ok(true) => "cancel",
        Err(e) if e.code().0 as u32 == 0x800704C7 || e.code().0 as u32 == 0x80270000 => "cancel",
        Err(_) => "fail",
    };
    if let Some(s) = &sink {
        progress_finish(s, state);
    }
    state
}

// ---- Progress for the Dynamic Island ---------------------------------------------------
/// WM_COPYDATA id of progress messages ("QFOP").
pub const COPYDATA_PROGRESS: usize = 0x51464F50;
static OP_SEQ: AtomicUsize = AtomicUsize::new(0);

/// A picture QuasarOS's Markup can open, while QuasarOS runs.
pub fn markup_possible(path: &str) -> bool {
    const EXT: [&str; 10] = ["png", "jpg", "jpeg", "bmp", "gif", "tif", "tiff", "webp", "heic", "jfif"];
    let ext = path.rsplit('.').next().unwrap_or("").to_ascii_lowercase();
    if !path.contains('.') || !EXT.contains(&ext.as_str()) {
        return false;
    }
    unsafe { FindWindowW(w!("QuasarOSMain"), None).map(|h| !h.is_invalid()).unwrap_or(false) }
}

/// Asks QuasarOS to open the picture in Markup ("QFMK"); the copy keeps the original. `from` is
/// our window: QuasarOS checks that the request comes from QuasarFiles.exe.
pub fn open_markup(from: HWND, path: &str) {
    send_picture(from, path, 0x51464D4B, true);
}

/// Live Text: QuasarOS reads the text in the picture, copies it and says so in the Dynamic Island.
pub fn live_text(from: HWND, path: &str) {
    send_picture(from, path, 0x51464C54, false);
}

/// A picture path for QuasarOS (Markup "QFMK" or Live Text "QFLT"); front: it opens a window.
fn send_picture(from: HWND, path: &str, kind: usize, front: bool) {
    unsafe {
        let Ok(target) = FindWindowW(w!("QuasarOSMain"), None) else { return };
        if target.is_invalid() {
            return;
        }
        let mut pid = 0u32;
        GetWindowThreadProcessId(target, Some(&mut pid));
        if pid != 0 && front {
            let _ = AllowSetForegroundWindow(pid); // the Markup window may come to the front
        }
        let w: Vec<u16> = path.encode_utf16().collect();
        let cds = COPYDATASTRUCT { dwData: kind, cbData: (w.len() * 2) as u32, lpData: w.as_ptr() as *mut _ };
        let _ = SendMessageTimeoutW(target, WM_COPYDATA, WPARAM(from.0 as usize), LPARAM(&cds as *const _ as isize), SMTO_ABORTIFHUNG | SMTO_BLOCK, 1000, None);
    }
}

/// Sends `op=<id>;state=<s>;pct=<n>;name=<text>` (UTF-16, no terminating zero) to the window of
/// class QuasarOSMain, if QuasarOS runs. Never waits long for a hung shell.
fn send_progress(from: SendHwnd, text: &str) {
    unsafe {
        let Ok(target) = FindWindowW(w!("QuasarOSMain"), None) else { return };
        if target.is_invalid() {
            return;
        }
        let w: Vec<u16> = text.encode_utf16().collect();
        let cds = COPYDATASTRUCT { dwData: COPYDATA_PROGRESS, cbData: (w.len() * 2) as u32, lpData: w.as_ptr() as *mut _ };
        let _ = SendMessageTimeoutW(target, WM_COPYDATA, WPARAM(from.0 as usize), LPARAM(&cds as *const _ as isize), SMTO_ABORTIFHUNG | SMTO_BLOCK, 300, None);
    }
}

#[implement(IFileOperationProgressSink)]
struct Progress {
    from: SendHwnd,
    id: String,
    name: String,
    pct: Cell<u32>,
    last: Cell<Option<Instant>>,
}

impl Progress {
    fn new(from: SendHwnd, name: String) -> IFileOperationProgressSink {
        let id = format!("{}-{}", std::process::id(), OP_SEQ.fetch_add(1, Ordering::SeqCst) + 1);
        Progress { from, id, name, pct: Cell::new(0), last: Cell::new(None) }.into()
    }
}

impl Progress {
    fn report(&self, state: &str) {
        let text = format!("op={};state={state};pct={};name={}", self.id, self.pct.get(), self.name);
        send_progress(self.from, &text);
        self.last.set(Some(Instant::now()));
    }
}

/// Sends the final state of an operation once.
fn progress_finish(sink: &IFileOperationProgressSink, state: &str) {
    let p: &Progress = unsafe { windows_core::AsImpl::<Progress>::as_impl(sink) };
    if state == "done" {
        p.pct.set(100);
    }
    p.report(state);
}

impl IFileOperationProgressSink_Impl for Progress_Impl {
    fn StartOperations(&self) -> Result<()> {
        self.report("run");
        Ok(())
    }
    fn FinishOperations(&self, _hr: HRESULT) -> Result<()> {
        Ok(())
    }
    fn PreRenameItem(&self, _f: u32, _i: Option<&IShellItem>, _n: &PCWSTR) -> Result<()> {
        Ok(())
    }
    fn PostRenameItem(&self, _f: u32, _i: Option<&IShellItem>, _n: &PCWSTR, _hr: HRESULT, _c: Option<&IShellItem>) -> Result<()> {
        Ok(())
    }
    fn PreMoveItem(&self, _f: u32, _i: Option<&IShellItem>, _d: Option<&IShellItem>, _n: &PCWSTR) -> Result<()> {
        Ok(())
    }
    fn PostMoveItem(&self, _f: u32, _i: Option<&IShellItem>, _d: Option<&IShellItem>, _n: &PCWSTR, _hr: HRESULT, _c: Option<&IShellItem>) -> Result<()> {
        Ok(())
    }
    fn PreCopyItem(&self, _f: u32, _i: Option<&IShellItem>, _d: Option<&IShellItem>, _n: &PCWSTR) -> Result<()> {
        Ok(())
    }
    fn PostCopyItem(&self, _f: u32, _i: Option<&IShellItem>, _d: Option<&IShellItem>, _n: &PCWSTR, _hr: HRESULT, _c: Option<&IShellItem>) -> Result<()> {
        Ok(())
    }
    fn PreDeleteItem(&self, _f: u32, _i: Option<&IShellItem>) -> Result<()> {
        Ok(())
    }
    fn PostDeleteItem(&self, _f: u32, _i: Option<&IShellItem>, _hr: HRESULT, _c: Option<&IShellItem>) -> Result<()> {
        Ok(())
    }
    fn PreNewItem(&self, _f: u32, _d: Option<&IShellItem>, _n: &PCWSTR) -> Result<()> {
        Ok(())
    }
    fn PostNewItem(&self, _f: u32, _d: Option<&IShellItem>, _n: &PCWSTR, _t: &PCWSTR, _a: u32, _hr: HRESULT, _i: Option<&IShellItem>) -> Result<()> {
        Ok(())
    }
    fn UpdateProgress(&self, total: u32, sofar: u32) -> Result<()> {
        let pct = if total == 0 { 0 } else { ((sofar as u64 * 100) / total as u64).min(100) as u32 };
        self.pct.set(pct);
        // about every 250 ms while running
        if self.last.get().map(|t| t.elapsed().as_millis() >= 250).unwrap_or(true) {
            self.report("run");
        }
        Ok(())
    }
    fn ResetTimer(&self) -> Result<()> {
        Ok(())
    }
    fn PauseTimer(&self) -> Result<()> {
        Ok(())
    }
    fn ResumeTimer(&self) -> Result<()> {
        Ok(())
    }
}

/// Name for a copy in the same folder: "Name copy.txt", "Name copy 2.txt" ... (macOS style).
fn copy_target(p: &str, dir: &str) -> String {
    let leaf = fsys::leaf(p);
    let (stem, ext) = if fsys::is_dir(p) {
        (leaf.clone(), String::new())
    } else {
        match leaf.rfind('.') {
            Some(i) if i > 0 => (leaf[..i].to_string(), leaf[i..].to_string()),
            _ => (leaf.clone(), String::new()),
        }
    };
    unique_name(dir, &format!("{stem} {}", tr(T::CopySuffix)), &ext)
}

fn same_dir(a: &str, b: &str) -> bool {
    a.trim_end_matches('\\').eq_ignore_ascii_case(b.trim_end_matches('\\'))
}

fn item(p: &str) -> Result<IShellItem> {
    unsafe { SHCreateItemFromParsingName(&hs(p), None) }
}

/// Runs one IFileOperation. Ok(true) = finished, but the user cancelled or skipped something.
unsafe fn perform(hwnd: HWND, op: Op, sink: Option<&IFileOperationProgressSink>, silent: bool) -> Result<bool> {
    let fo: IFileOperation = CoCreateInstance(&FileOperation, None, CLSCTX_ALL)?;
    let _ = fo.SetOwnerWindow(hwnd);
    let cookie = match sink {
        Some(s) => fo.Advise(s).ok(),
        None => None,
    };
    let base = FOF_ALLOWUNDO.0 | FOFX_ADDUNDORECORD.0;
    // silent (tests): no progress dialog, no questions, no error dialogs
    let quiet = if silent { 0x4 | FOF_NOCONFIRMATION_ | 0x400 } else { 0 };
    match op {
        Op::Recycle(paths) => {
            // Like the macOS trash: no question, but a warning if something cannot be recycled.
            fo.SetOperationFlags(FILEOPERATION_FLAGS(quiet | base | FOF_NOCONFIRMATION_ | FOF_WANTNUKEWARNING.0 | FOFX_RECYCLEONDELETE.0))?;
            for p in &paths {
                if let Ok(i) = item(p) {
                    fo.DeleteItem(&i, None::<&IFileOperationProgressSink>)?;
                }
            }
        }
        Op::Delete(paths) => {
            // Permanent: Windows asks for confirmation.
            fo.SetOperationFlags(FILEOPERATION_FLAGS(quiet | 0))?;
            for p in &paths {
                if let Ok(i) = item(p) {
                    fo.DeleteItem(&i, None::<&IFileOperationProgressSink>)?;
                }
            }
        }
        Op::Copy(paths, dest) => {
            fo.SetOperationFlags(FILEOPERATION_FLAGS(quiet | base))?;
            let d = item(&dest)?;
            for p in &paths {
                if let Ok(i) = item(p) {
                    // Copying into the same folder makes a copy with its own new name; the other
                    // items of the batch keep the normal conflict dialog.
                    if fsys::parent(p).map(|x| same_dir(&x, &dest)).unwrap_or(false) {
                        let target = copy_target(p, &dest);
                        fo.CopyItem(&i, &d, &hs(&fsys::leaf(&target)), None::<&IFileOperationProgressSink>)?;
                    } else {
                        fo.CopyItem(&i, &d, PCWSTR::null(), None::<&IFileOperationProgressSink>)?;
                    }
                }
            }
        }
        Op::Move(paths, dest) => {
            fo.SetOperationFlags(FILEOPERATION_FLAGS(quiet | base))?;
            let d = item(&dest)?;
            for p in &paths {
                if fsys::parent(p).map(|x| same_dir(&x, &dest)).unwrap_or(false) {
                    continue;
                }
                if let Ok(i) = item(p) {
                    fo.MoveItem(&i, &d, PCWSTR::null(), None::<&IFileOperationProgressSink>)?;
                }
            }
        }
        Op::Rename(path, name) => {
            fo.SetOperationFlags(FILEOPERATION_FLAGS(quiet | base))?;
            let i = item(&path)?;
            fo.RenameItem(&i, &hs(&name), None::<&IFileOperationProgressSink>)?;
        }
        Op::Duplicate(paths) => {
            fo.SetOperationFlags(FILEOPERATION_FLAGS(quiet | base | FOF_RENAMEONCOLLISION.0))?;
            for p in &paths {
                let Some(dir) = fsys::parent(p) else { continue };
                let target = copy_target(p, &dir);
                if let (Ok(i), Ok(d)) = (item(p), item(&dir)) {
                    fo.CopyItem(&i, &d, &hs(&fsys::leaf(&target)), None::<&IFileOperationProgressSink>)?;
                }
            }
        }
    }
    let r = fo.PerformOperations();
    let aborted = fo.GetAnyOperationsAborted().map(|b| b.as_bool()).unwrap_or(false);
    if let Some(c) = cookie {
        let _ = fo.Unadvise(c);
    }
    r.map(|_| aborted)
}

/// "Name", "Name 2", "Name 3" ... (macOS numbering). Returns the full path.
pub fn unique_name(dir: &str, stem: &str, ext: &str) -> String {
    let join = |n: &str| if dir.ends_with('\\') { format!("{dir}{n}") } else { format!("{dir}\\{n}") };
    let mut p = join(&format!("{stem}{ext}"));
    let mut i = 2;
    while fsys::exists(&p) && i < 10000 {
        p = join(&format!("{stem} {i}{ext}"));
        i += 1;
    }
    p
}

pub fn new_folder(dir: &str) -> Option<String> {
    let p = unique_name(dir, tr(T::NewFolder), "");
    std::fs::create_dir(&p).ok()?;
    Some(p)
}

/// Finder's "New Folder with Selection": an empty folder for the items (they are moved in by Op::Move).
pub fn new_folder_named(dir: &str, name: &str) -> Option<String> {
    let p = unique_name(dir, name, "");
    std::fs::create_dir(&p).ok()?;
    Some(p)
}

pub fn new_text(dir: &str) -> Option<String> {
    let p = unique_name(dir, tr(T::NewTextDoc), ".txt");
    std::fs::write(&p, b"").ok()?;
    Some(p)
}

pub fn make_alias(paths: &[String]) {
    for p in paths {
        let Some(dir) = fsys::parent(p) else { continue };
        let target = unique_name(&dir, &format!("{} {}", fsys::leaf(p), tr(T::AliasSuffix)), ".lnk");
        unsafe {
            let Ok(link) = CoCreateInstance::<_, IShellLinkW>(&ShellLink, None, CLSCTX_INPROC_SERVER) else { continue };
            let _ = link.SetPath(&hs(p));
            if let Ok(pf) = link.cast::<IPersistFile>() {
                let _ = pf.Save(&hs(&target), true);
            }
        }
    }
}

// ---- Clipboard ----------------------------------------------------------------------
pub fn set_files(paths: &[String], cut: bool) {
    let Some(d) = data_object(paths) else { return };
    unsafe {
        let cf = RegisterClipboardFormatW(w!("Preferred DropEffect"));
        if let Ok(hg) = GlobalAlloc(GMEM_MOVEABLE, 4) {
            let p = GlobalLock(hg) as *mut u32;
            if !p.is_null() {
                *p = if cut { DROPEFFECT_MOVE.0 } else { DROPEFFECT_COPY.0 };
                let _ = GlobalUnlock(hg);
            }
            let fe = FORMATETC { cfFormat: cf as u16, ptd: std::ptr::null_mut(), dwAspect: DVASPECT_CONTENT.0, lindex: -1, tymed: TYMED_HGLOBAL.0 as u32 };
            let sm = STGMEDIUM { tymed: TYMED_HGLOBAL.0 as u32, u: STGMEDIUM_0 { hGlobal: hg }, pUnkForRelease: ManuallyDrop::new(None) };
            let _ = d.SetData(&fe, &sm, true);
        }
        if OleSetClipboard(&d).is_ok() {
            let _ = OleFlushClipboard();
        }
    }
}

/// Files on the clipboard and whether they were cut.
pub fn get_files(hwnd: HWND) -> Option<(Vec<String>, bool)> {
    unsafe {
        if IsClipboardFormatAvailable(CF_HDROP.0 as u32).is_err() {
            return None;
        }
        OpenClipboard(hwnd).ok()?;
        let mut out = Vec::new();
        let mut cut = false;
        if let Ok(h) = GetClipboardData(CF_HDROP.0 as u32) {
            let drop = HDROP(h.0);
            let n = DragQueryFileW(drop, u32::MAX, None);
            for i in 0..n {
                let len = DragQueryFileW(drop, i, None) as usize;
                let mut buf = vec![0u16; len + 1];
                DragQueryFileW(drop, i, Some(&mut buf));
                out.push(fsys::from_wide(&buf));
            }
        }
        let cf = RegisterClipboardFormatW(w!("Preferred DropEffect"));
        if let Ok(h) = GetClipboardData(cf) {
            let p = GlobalLock(HGLOBAL(h.0)) as *const u32;
            if !p.is_null() {
                cut = *p & DROPEFFECT_MOVE.0 != 0;
                let _ = GlobalUnlock(HGLOBAL(h.0));
            }
        }
        let _ = CloseClipboard();
        if out.is_empty() {
            None
        } else {
            Some((out, cut))
        }
    }
}

pub fn has_files() -> bool {
    unsafe { IsClipboardFormatAvailable(CF_HDROP.0 as u32).is_ok() }
}

pub fn set_text(hwnd: HWND, s: &str) {
    unsafe {
        if OpenClipboard(hwnd).is_err() {
            return;
        }
        let _ = EmptyClipboard();
        let w: Vec<u16> = s.encode_utf16().chain(std::iter::once(0)).collect();
        if let Ok(hg) = GlobalAlloc(GMEM_MOVEABLE, w.len() * 2) {
            let p = GlobalLock(hg) as *mut u16;
            if !p.is_null() {
                std::ptr::copy_nonoverlapping(w.as_ptr(), p, w.len());
                let _ = GlobalUnlock(hg);
                let _ = SetClipboardData(CF_UNICODETEXT.0 as u32, HANDLE(hg.0));
            }
        }
        let _ = CloseClipboard();
    }
}

pub fn get_text(hwnd: HWND) -> Option<String> {
    unsafe {
        OpenClipboard(hwnd).ok()?;
        let mut out = None;
        if let Ok(h) = GetClipboardData(CF_UNICODETEXT.0 as u32) {
            let p = GlobalLock(HGLOBAL(h.0)) as *const u16;
            if !p.is_null() {
                let mut n = 0;
                while *p.add(n) != 0 {
                    n += 1;
                }
                out = Some(String::from_utf16_lossy(std::slice::from_raw_parts(p, n)));
                let _ = GlobalUnlock(HGLOBAL(h.0));
            }
        }
        let _ = CloseClipboard();
        out
    }
}

// ---- Drag source ----------------------------------------------------------------------
pub fn drag_out(hwnd: HWND, paths: &[String]) -> DROPEFFECT {
    let Some(d) = data_object(paths) else { return DROPEFFECT_NONE };
    unsafe { SHDoDragDrop(hwnd, &d, None::<&IDropSource>, DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK).unwrap_or(DROPEFFECT_NONE) }
}

// ---- Windows context menu ("More options") -------------------------------------------
thread_local! {
    static CTX: RefCell<Option<IContextMenu3>> = const { RefCell::new(None) };
}

/// Forwards owner-drawn menu messages while the Windows menu is open.
pub fn ctx_menu_msg(msg: u32, wp: WPARAM, lp: LPARAM) -> Option<LRESULT> {
    CTX.with(|c| {
        let c = c.borrow();
        let cm = c.as_ref()?;
        let mut r = LRESULT(0);
        unsafe { cm.HandleMenuMsg2(msg, wp, lp, Some(&mut r)).ok()? };
        Some(r)
    })
}

pub fn native_menu(hwnd: HWND, folder: &str, paths: &[String], x: i32, y: i32, extended: bool) {
    unsafe {
        let cm: Option<IContextMenu> = if paths.is_empty() {
            item(folder)
                .ok()
                .and_then(|i| i.BindToHandler::<_, IShellFolder>(None, &BHID_SFObject).ok())
                .and_then(|sf| sf.CreateViewObject::<_, IContextMenu>(hwnd).ok())
        } else {
            item_array(paths).and_then(|a| a.BindToHandler::<_, IContextMenu>(None, &BHID_SFUIObject).ok())
        };
        let Some(cm) = cm else { return };
        let Ok(menu) = CreatePopupMenu() else { return };
        let flags = CMF_NORMAL | CMF_EXPLORE | if extended { CMF_EXTENDEDVERBS } else { 0 };
        if cm.QueryContextMenu(menu, 0, 1, 0x7FFF, flags).is_err() {
            let _ = DestroyMenu(menu);
            return;
        }
        CTX.with(|c| *c.borrow_mut() = cm.cast::<IContextMenu3>().ok());
        let cmd = TrackPopupMenuEx(menu, (TPM_RETURNCMD | TPM_RIGHTBUTTON).0, x, y, hwnd, None);
        CTX.with(|c| *c.borrow_mut() = None);
        if cmd.0 > 0 {
            let dir = hs(folder);
            let id = (cmd.0 - 1) as usize;
            let info = CMINVOKECOMMANDINFOEX {
                cbSize: std::mem::size_of::<CMINVOKECOMMANDINFOEX>() as u32,
                fMask: 0x4000 | CMIC_MASK_PTINVOKE, // CMIC_MASK_UNICODE
                hwnd,
                lpVerb: PCSTR(id as *const u8),
                lpVerbW: PCWSTR(id as *const u16),
                lpDirectoryW: PCWSTR(dir.as_ptr()),
                nShow: SW_SHOWNORMAL.0,
                ptInvoke: POINT { x, y },
                ..Default::default()
            };
            let _ = cm.InvokeCommand(&info as *const _ as *const CMINVOKECOMMANDINFO);
        }
        let _ = DestroyMenu(menu);
    }
}

/// Routes owner-drawn menu messages to the open Windows context menu (submenus like "Send to").
pub fn ctx_menu_msg_filter(msg: u32, wp: WPARAM, lp: LPARAM) -> Option<LRESULT> {
    match msg {
        WM_INITMENUPOPUP | WM_DRAWITEM | WM_MEASUREITEM | WM_MENUCHAR => ctx_menu_msg(msg, wp, lp),
        _ => None,
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use std::sync::atomic::AtomicBool;
    use std::sync::Arc;
    use std::sync::Mutex;

    static GOT: Mutex<Vec<(usize, String)>> = Mutex::new(Vec::new());

    extern "system" fn island(h: HWND, m: u32, w: WPARAM, l: LPARAM) -> LRESULT {
        unsafe {
            if m == WM_COPYDATA {
                let cd = &*(l.0 as *const COPYDATASTRUCT);
                let s = std::slice::from_raw_parts(cd.lpData as *const u16, cd.cbData as usize / 2);
                GOT.lock().unwrap().push((cd.dwData, String::from_utf16_lossy(s)));
                return LRESULT(1);
            }
            DefWindowProcW(h, m, w, l)
        }
    }

    /// A hidden stand-in for the QuasarOS shell window receives the progress messages.
    #[test]
    fn copy_and_delete_report_progress_to_the_island() {
        unsafe {
            if FindWindowW(w!("QuasarOSMain"), None).map(|h| !h.is_invalid()).unwrap_or(false) {
                eprintln!("QuasarOS is running: skipped (messages would reach the real shell)");
                return;
            }
            let stop = Arc::new(AtomicBool::new(false));
            let ready = Arc::new(AtomicBool::new(false));
            let (s2, r2) = (stop.clone(), ready.clone());
            let th = std::thread::spawn(move || {
                let inst = windows::Win32::System::LibraryLoader::GetModuleHandleW(None).unwrap();
                let wc = WNDCLASSEXW { cbSize: std::mem::size_of::<WNDCLASSEXW>() as u32, lpfnWndProc: Some(island), hInstance: inst.into(), lpszClassName: w!("QuasarOSMain"), ..Default::default() };
                RegisterClassExW(&wc);
                // never shown
                let hw = CreateWindowExW(WS_EX_TOOLWINDOW, w!("QuasarOSMain"), w!("island-test"), WS_POPUP, 0, 0, 0, 0, None, None, inst, None).unwrap();
                r2.store(true, Ordering::SeqCst);
                let mut msg = MSG::default();
                while !s2.load(Ordering::SeqCst) {
                    while PeekMessageW(&mut msg, None, 0, 0, PM_REMOVE).as_bool() {
                        let _ = TranslateMessage(&msg);
                        DispatchMessageW(&msg);
                    }
                    std::thread::sleep(std::time::Duration::from_millis(2));
                }
                let _ = DestroyWindow(hw);
            });
            while !ready.load(Ordering::SeqCst) {
                std::thread::sleep(std::time::Duration::from_millis(5));
            }
            let dir = std::env::temp_dir().join(format!("dateien-test-ops-{}", std::process::id()));
            let dest = dir.join("dest");
            std::fs::create_dir_all(&dest).unwrap();
            let big = dir.join("big.bin");
            std::fs::write(&big, vec![7u8; 96 * 1024 * 1024]).unwrap();
            std::fs::write(dir.join("small.txt"), b"hi").unwrap();
            let _ = CoInitializeEx(None, COINIT_APARTMENTTHREADED);
            let st = execute(SendHwnd(0), Op::Copy(vec![big.to_string_lossy().into(), dir.join("small.txt").to_string_lossy().into()], dest.to_string_lossy().into()), true);
            assert_eq!(st, "done");
            assert!(dest.join("big.bin").exists() && dest.join("small.txt").exists());
            // same-folder copy gets its own name instead of a batch-wide rename flag
            let st = execute(SendHwnd(0), Op::Copy(vec![dir.join("small.txt").to_string_lossy().into()], dir.to_string_lossy().into()), true);
            assert_eq!(st, "done");
            assert_eq!(std::fs::read_dir(&dir).unwrap().filter(|e| e.as_ref().map(|e| e.file_name().to_string_lossy().starts_with("small ")).unwrap_or(false)).count(), 1);
            let st = execute(SendHwnd(0), Op::Delete(vec![dest.to_string_lossy().into()]), true);
            assert_eq!(st, "done");
            assert!(!dest.exists());
            CoUninitialize();
            stop.store(true, Ordering::SeqCst);
            th.join().unwrap();
            let got = GOT.lock().unwrap().clone();
            let _ = std::fs::remove_dir_all(&dir);
            for (d, s) in &got {
                eprintln!("{d:X} {s}");
                assert_eq!(*d, COPYDATA_PROGRESS);
                assert!(s.starts_with("op=") && s.contains(";state=") && s.contains(";pct=") && s.contains(";name="));
            }
            let ids: std::collections::BTreeSet<String> = got.iter().map(|(_, s)| s.split(';').next().unwrap().to_string()).collect();
            assert_eq!(ids.len(), 3, "three operations");
            for id in ids {
                let mine: Vec<&String> = got.iter().map(|(_, s)| s).filter(|s| s.starts_with(&format!("{id};"))).collect();
                assert!(mine.first().unwrap().contains("state=run"));
                assert!(mine.last().unwrap().contains("state=done;pct=100"));
                assert_eq!(mine.iter().filter(|s| s.contains("state=done")).count(), 1);
            }
        }
    }

    /// Colour tags follow a rename and a move, and a copy gets them too (file operations
    /// without dialogs; the tag store is a temp file under test).
    #[test]
    fn tags_follow_rename_move_and_copy() {
        let _one = crate::tags::TEST_LOCK.lock().unwrap_or_else(|e| e.into_inner());
        unsafe {
            let shell_runs = FindWindowW(w!("QuasarOSMain"), None).map(|h| !h.is_invalid()).unwrap_or(false);
            let dir = std::env::temp_dir().join(format!("dateien-test-tags-{}", std::process::id()));
            let sub = dir.join("Ziel");
            std::fs::create_dir_all(&sub).unwrap();
            let a = dir.join("Plan.txt");
            std::fs::write(&a, b"x").unwrap();
            let s = |p: &std::path::Path| p.to_string_lossy().to_string();
            crate::tags::set(&[s(&a)], 6, true);
            let _ = CoInitializeEx(None, COINIT_APARTMENTTHREADED);
            assert_eq!(execute(SendHwnd(0), Op::Rename(s(&a), "Plan 2.txt".into()), true), "done");
            let b = dir.join("Plan 2.txt");
            assert_eq!(crate::tags::get(&s(&a)), 0);
            assert_eq!(crate::tags::get(&s(&b)), 1 << 6);
            if shell_runs {
                // a rename reports nothing; copy and move would show progress in the real island
                eprintln!("QuasarOS is running: copy and move part skipped");
                CoUninitialize();
                let _ = std::fs::remove_dir_all(&dir);
                return;
            }
            assert_eq!(execute(SendHwnd(0), Op::Copy(vec![s(&b)], s(&sub)), true), "done");
            assert_eq!(crate::tags::get(&s(&sub.join("Plan 2.txt"))), 1 << 6, "the copy has the tag");
            assert_eq!(crate::tags::get(&s(&b)), 1 << 6, "the original keeps it");
            let other = dir.join("Andere");
            std::fs::create_dir_all(&other).unwrap();
            assert_eq!(execute(SendHwnd(0), Op::Move(vec![s(&b)], s(&other)), true), "done");
            assert_eq!(crate::tags::get(&s(&b)), 0);
            assert_eq!(crate::tags::get(&s(&other.join("Plan 2.txt"))), 1 << 6);
            CoUninitialize();
            let _ = std::fs::remove_dir_all(&dir);
        }
    }

    /// A move into a folder where the name is taken leaves the tags where they were.
    #[test]
    fn tags_stay_when_the_new_name_was_taken() {
        let _one = crate::tags::TEST_LOCK.lock().unwrap_or_else(|e| e.into_inner());
        unsafe {
            let dir = std::env::temp_dir().join(format!("dateien-test-tags2-{}", std::process::id()));
            std::fs::create_dir_all(&dir).unwrap();
            let a = dir.join("a.txt");
            let b = dir.join("b.txt");
            std::fs::write(&a, b"a").unwrap();
            std::fs::write(&b, b"b").unwrap();
            let s = |p: &std::path::Path| p.to_string_lossy().to_string();
            crate::tags::set(&[s(&a)], 5, true);
            let _ = CoInitializeEx(None, COINIT_APARTMENTTHREADED);
            // renaming a.txt to b.txt fails silently (the name is taken), nothing moves
            let _ = execute(SendHwnd(0), Op::Rename(s(&a), "b.txt".into()), true);
            assert_eq!(crate::tags::get(&s(&b)), 0, "b.txt never gets a.txt's tag");
            CoUninitialize();
            crate::tags::set(&[s(&a)], 5, false);
            let _ = std::fs::remove_dir_all(&dir);
        }
    }
}
