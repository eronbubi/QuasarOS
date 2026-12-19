// Shell operations. File changes go through IFileOperation (undo, recycle bin, progress and
// conflict dialogs exactly like Explorer) on their own STA threads.
use crate::fsys;
use crate::i18n::{tr, T};
use std::cell::RefCell;
use std::mem::ManuallyDrop;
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
        if let Err(e) = perform(h.get(), op) {
            let _ = e;
        }
        CoUninitialize();
        RUNNING.fetch_sub(1, Ordering::SeqCst);
        let _ = PostMessageW(h.get(), WM_OP_DONE, WPARAM(0), LPARAM(0));
    });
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

unsafe fn perform(hwnd: HWND, op: Op) -> Result<()> {
    let fo: IFileOperation = CoCreateInstance(&FileOperation, None, CLSCTX_ALL)?;
    let _ = fo.SetOwnerWindow(hwnd);
    let base = FOF_ALLOWUNDO.0 | FOFX_ADDUNDORECORD.0;
    match op {
        Op::Recycle(paths) => {
            // Like the macOS trash: no question, but a warning if something cannot be recycled.
            fo.SetOperationFlags(FILEOPERATION_FLAGS(base | FOF_NOCONFIRMATION_ | FOF_WANTNUKEWARNING.0 | FOFX_RECYCLEONDELETE.0))?;
            for p in &paths {
                if let Ok(i) = item(p) {
                    fo.DeleteItem(&i, None::<&IFileOperationProgressSink>)?;
                }
            }
        }
        Op::Delete(paths) => {
            // Permanent: Windows asks for confirmation.
            fo.SetOperationFlags(FILEOPERATION_FLAGS(0))?;
            for p in &paths {
                if let Ok(i) = item(p) {
                    fo.DeleteItem(&i, None::<&IFileOperationProgressSink>)?;
                }
            }
        }
        Op::Copy(paths, dest) => {
            fo.SetOperationFlags(FILEOPERATION_FLAGS(base))?;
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
            fo.SetOperationFlags(FILEOPERATION_FLAGS(base))?;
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
            fo.SetOperationFlags(FILEOPERATION_FLAGS(base))?;
            let i = item(&path)?;
            fo.RenameItem(&i, &hs(&name), None::<&IFileOperationProgressSink>)?;
        }
        Op::Duplicate(paths) => {
            fo.SetOperationFlags(FILEOPERATION_FLAGS(base | FOF_RENAMEONCOLLISION.0))?;
            for p in &paths {
                let Some(dir) = fsys::parent(p) else { continue };
                let target = copy_target(p, &dir);
                if let (Ok(i), Ok(d)) = (item(p), item(&dir)) {
                    fo.CopyItem(&i, &d, &hs(&fsys::leaf(&target)), None::<&IFileOperationProgressSink>)?;
                }
            }
        }
    }
    fo.PerformOperations()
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
