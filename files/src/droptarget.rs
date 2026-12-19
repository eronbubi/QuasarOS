// Drop target: files dragged onto the window are copied or moved into the folder under the
// pointer (or the open folder), with the usual Windows key rules and the effects the source allows.
use crate::fsys;
use std::cell::{Cell, RefCell};
use std::mem::ManuallyDrop;
use windows::core::*;
use windows::Win32::Foundation::*;
use windows::Win32::System::Com::*;
use windows::Win32::System::DataExchange::RegisterClipboardFormatW;
use windows::Win32::System::Memory::*;
use windows::Win32::System::Ole::*;
use windows::Win32::System::SystemServices::*;
use windows::Win32::UI::Shell::*;
use windows::Win32::UI::WindowsAndMessaging::*;

pub const WM_DROP_HOVER: u32 = WM_APP + 40; // lParam = packed client point, wParam = 1 enter/over, 0 leave
pub const WM_DROP_DONE: u32 = WM_APP + 41;

/// Asks the window which folder is under a client point (None = the open folder, or no drop).
pub type TargetFn = fn(HWND, i32, i32) -> Option<String>;

#[implement(IDropTarget)]
pub struct DropTarget {
    hwnd: HWND,
    files: RefCell<Vec<String>>,
    allowed: Cell<DROPEFFECT>,
    target: TargetFn,
}

impl DropTarget {
    pub fn new(hwnd: HWND, target: TargetFn) -> IDropTarget {
        DropTarget { hwnd, files: RefCell::new(Vec::new()), allowed: Cell::new(DROPEFFECT_NONE), target }.into()
    }
}

fn files_of(d: &IDataObject) -> Vec<String> {
    let mut out = Vec::new();
    let fe = FORMATETC { cfFormat: CF_HDROP.0, ptd: std::ptr::null_mut(), dwAspect: DVASPECT_CONTENT.0, lindex: -1, tymed: TYMED_HGLOBAL.0 as u32 };
    unsafe {
        if let Ok(mut sm) = d.GetData(&fe) {
            let drop = HDROP(sm.u.hGlobal.0);
            let n = DragQueryFileW(drop, u32::MAX, None);
            for i in 0..n {
                let len = DragQueryFileW(drop, i, None) as usize;
                let mut buf = vec![0u16; len + 1];
                DragQueryFileW(drop, i, Some(&mut buf));
                out.push(fsys::from_wide(&buf));
            }
            ReleaseStgMedium(&mut sm);
        }
    }
    out
}

/// Volume of a path: "c:" for drive paths, "\\server\share" for UNC paths.
fn volume(p: &str) -> String {
    let p = if let Some(r) = p.strip_prefix("\\\\?\\UNC\\") {
        format!("\\\\{r}")
    } else if let Some(r) = p.strip_prefix("\\\\?\\") {
        r.to_string()
    } else {
        p.to_string()
    };
    if let Some(rest) = p.strip_prefix("\\\\") {
        let mut parts = rest.split('\\').filter(|s| !s.is_empty());
        return match (parts.next(), parts.next()) {
            (Some(server), Some(share)) => format!("\\\\{server}\\{share}").to_lowercase(),
            _ => String::new(),
        };
    }
    match p.get(..2) {
        Some(d) if d.ends_with(':') => d.to_lowercase(),
        _ => String::new(),
    }
}

fn same_volume(a: &str, b: &str) -> bool {
    let (va, vb) = (volume(a), volume(b));
    !va.is_empty() && va == vb
}

/// Tells the source what happened (Shell drag and drop protocol). A move is done by us
/// ("optimized move"), so the source must not delete anything: performed = none, logical = move.
fn report_effect(d: &IDataObject, e: DROPEFFECT) {
    let performed = if e == DROPEFFECT_MOVE { DROPEFFECT_NONE } else { e };
    set_dword(d, w!("Performed DropEffect"), performed.0);
    set_dword(d, w!("Logical Performed DropEffect"), e.0);
}

fn set_dword(d: &IDataObject, format: PCWSTR, v: u32) {
    unsafe {
        let cf = RegisterClipboardFormatW(format);
        let Ok(hg) = GlobalAlloc(GMEM_MOVEABLE, 4) else { return };
        let p = GlobalLock(hg) as *mut u32;
        if p.is_null() {
            let _ = GlobalFree(hg);
            return;
        }
        *p = v;
        let _ = GlobalUnlock(hg);
        let fe = FORMATETC { cfFormat: cf as u16, ptd: std::ptr::null_mut(), dwAspect: DVASPECT_CONTENT.0, lindex: -1, tymed: TYMED_HGLOBAL.0 as u32 };
        let sm = STGMEDIUM { tymed: TYMED_HGLOBAL.0 as u32, u: STGMEDIUM_0 { hGlobal: hg }, pUnkForRelease: ManuallyDrop::new(None) };
        if d.SetData(&fe, &sm, true).is_err() {
            let _ = GlobalFree(hg);
        }
    }
}

impl DropTarget_Impl {
    fn effect(&self, keys: MODIFIERKEYS_FLAGS, x: i32, y: i32) -> (DROPEFFECT, Option<String>) {
        let mut p = POINT { x, y };
        unsafe {
            let _ = windows::Win32::Graphics::Gdi::ScreenToClient(self.hwnd, &mut p);
        }
        let Some(dest) = (self.target)(self.hwnd, p.x, p.y) else { return (DROPEFFECT_NONE, None) };
        let files = self.files.borrow();
        if files.is_empty() || files.iter().any(|f| f.eq_ignore_ascii_case(&dest) || dest.to_lowercase().starts_with(&(f.to_lowercase() + "\\"))) {
            return (DROPEFFECT_NONE, Some(dest));
        }
        let allowed = self.allowed.get();
        let ok = |e: DROPEFFECT| allowed.0 & e.0 != 0;
        let ctrl = keys.0 & MK_CONTROL.0 != 0;
        let shift = keys.0 & MK_SHIFT.0 != 0;
        let alt = keys.0 & MK_ALT != 0;
        let explicit = if alt || (ctrl && shift) {
            Some(DROPEFFECT_LINK)
        } else if ctrl {
            Some(DROPEFFECT_COPY)
        } else if shift {
            Some(DROPEFFECT_MOVE)
        } else {
            None
        };
        let e = match explicit {
            // A key asks for one effect: only that one, if the source allows it.
            Some(e) => {
                if ok(e) {
                    e
                } else {
                    DROPEFFECT_NONE
                }
            }
            None => {
                let first = if same_volume(&files[0], &dest) { DROPEFFECT_MOVE } else { DROPEFFECT_COPY };
                let second = if first == DROPEFFECT_MOVE { DROPEFFECT_COPY } else { DROPEFFECT_MOVE };
                if ok(first) {
                    first
                } else if ok(second) {
                    second
                } else if ok(DROPEFFECT_LINK) {
                    DROPEFFECT_LINK
                } else {
                    DROPEFFECT_NONE
                }
            }
        };
        (e, Some(dest))
    }

    fn hover(&self, x: i32, y: i32, on: bool) {
        let mut p = POINT { x, y };
        unsafe {
            let _ = windows::Win32::Graphics::Gdi::ScreenToClient(self.hwnd, &mut p);
            let lp = ((p.y as u32 as isize) << 16 & 0xFFFF0000) | (p.x as u16 as isize);
            let _ = SendMessageW(self.hwnd, WM_DROP_HOVER, WPARAM(on as usize), LPARAM(lp));
        }
    }
}

impl IDropTarget_Impl for DropTarget_Impl {
    fn DragEnter(&self, d: Option<&IDataObject>, keys: MODIFIERKEYS_FLAGS, pt: &POINTL, eff: *mut DROPEFFECT) -> Result<()> {
        *self.files.borrow_mut() = d.map(files_of).unwrap_or_default();
        unsafe {
            self.allowed.set(if eff.is_null() { DROPEFFECT_COPY | DROPEFFECT_MOVE | DROPEFFECT_LINK } else { *eff });
        }
        let (e, _) = self.effect(keys, pt.x, pt.y);
        if !eff.is_null() {
            unsafe { *eff = e };
        }
        self.hover(pt.x, pt.y, true);
        Ok(())
    }

    fn DragOver(&self, keys: MODIFIERKEYS_FLAGS, pt: &POINTL, eff: *mut DROPEFFECT) -> Result<()> {
        if !eff.is_null() {
            unsafe { self.allowed.set(*eff) };
        }
        let (e, _) = self.effect(keys, pt.x, pt.y);
        if !eff.is_null() {
            unsafe { *eff = e };
        }
        self.hover(pt.x, pt.y, true);
        Ok(())
    }

    fn DragLeave(&self) -> Result<()> {
        self.hover(0, 0, false);
        self.files.borrow_mut().clear();
        Ok(())
    }

    fn Drop(&self, d: Option<&IDataObject>, keys: MODIFIERKEYS_FLAGS, pt: &POINTL, eff: *mut DROPEFFECT) -> Result<()> {
        if let Some(d) = d {
            *self.files.borrow_mut() = files_of(d);
        }
        if !eff.is_null() {
            unsafe { self.allowed.set(*eff) };
        }
        let (e, dest) = self.effect(keys, pt.x, pt.y);
        if !eff.is_null() {
            unsafe { *eff = e };
        }
        self.hover(0, 0, false);
        let files = std::mem::take(&mut *self.files.borrow_mut());
        if let (Some(dest), false) = (dest, files.is_empty()) {
            if e == DROPEFFECT_MOVE {
                crate::ops::run(self.hwnd, crate::ops::Op::Move(files, dest));
            } else if e == DROPEFFECT_COPY {
                crate::ops::run(self.hwnd, crate::ops::Op::Copy(files, dest));
            } else if e == DROPEFFECT_LINK {
                for f in &files {
                    let target = crate::ops::unique_name(&dest, &format!("{} {}", fsys::leaf(f), crate::i18n::tr(crate::i18n::T::AliasSuffix)), ".lnk");
                    unsafe {
                        if let Ok(link) = CoCreateInstance::<_, IShellLinkW>(&ShellLink, None, CLSCTX_INPROC_SERVER) {
                            let _ = link.SetPath(&HSTRING::from(f.as_str()));
                            if let Ok(pf) = link.cast::<IPersistFile>() {
                                let _ = pf.Save(&HSTRING::from(target.as_str()), true);
                            }
                        }
                    }
                }
            }
            if e != DROPEFFECT_NONE {
                if let Some(d) = d {
                    report_effect(d, e);
                }
            }
            unsafe {
                let _ = PostMessageW(self.hwnd, WM_DROP_DONE, WPARAM(0), LPARAM(0));
            }
        }
        Ok(())
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn volumes() {
        assert!(same_volume("C:\\a\\b.txt", "c:\\x"));
        assert!(!same_volume("C:\\a", "D:\\a"));
        assert!(same_volume("\\\\srv\\share\\a", "\\\\SRV\\Share\\b\\c"));
        assert!(!same_volume("\\\\srv\\one\\a", "\\\\srv\\two\\a"));
        assert!(same_volume("\\\\?\\UNC\\srv\\share\\a", "\\\\srv\\share"));
        assert!(same_volume("\\\\?\\C:\\a", "C:\\b"));
    }
}
