// File system: listing folders (background threads), drives, known folders, formatting.
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::Arc;
use windows::core::*;
use windows::Win32::Foundation::*;
use windows::Win32::Storage::FileSystem::*;
use windows::Win32::System::Com::CoTaskMemFree;
use windows::Win32::UI::Shell::*;

#[derive(Clone, Debug)]
pub struct Item {
    pub name: String,
    pub path: String,
    pub dir: bool,
    pub size: u64,
    pub mtime: u64,
    pub attrs: u32,
    pub ext: String, // lower case, without dot
}

impl Item {
    pub fn hidden(&self) -> bool {
        self.attrs & FILE_ATTRIBUTE_HIDDEN.0 != 0
    }
}

#[derive(Clone, Debug, PartialEq)]
pub enum Loc {
    Pc,
    Dir(String),
    Search { root: String, query: String },
}

impl Loc {
    pub fn dir(&self) -> Option<&str> {
        match self {
            Loc::Dir(d) => Some(d),
            _ => None,
        }
    }
}

pub fn from_wide(buf: &[u16]) -> String {
    let n = buf.iter().position(|&c| c == 0).unwrap_or(buf.len());
    String::from_utf16_lossy(&buf[..n])
}

fn filetime(ft: FILETIME) -> u64 {
    ((ft.dwHighDateTime as u64) << 32) | ft.dwLowDateTime as u64
}

fn item_from(dir: &str, d: &WIN32_FIND_DATAW) -> Item {
    let name = from_wide(&d.cFileName);
    let isdir = d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY.0 != 0;
    let ext = if isdir {
        String::new()
    } else {
        match name.rfind('.') {
            Some(i) if i > 0 => name[i + 1..].to_lowercase(),
            _ => String::new(),
        }
    };
    let path = if dir.ends_with('\\') { format!("{dir}{name}") } else { format!("{dir}\\{name}") };
    Item {
        path,
        dir: isdir,
        size: ((d.nFileSizeHigh as u64) << 32) | d.nFileSizeLow as u64,
        mtime: filetime(d.ftLastWriteTime),
        attrs: d.dwFileAttributes,
        ext,
        name,
    }
}

fn visible(d: &WIN32_FIND_DATAW, show_hidden: bool) -> bool {
    let a = d.dwFileAttributes;
    if show_hidden {
        // Protected operating system files stay hidden, like in Explorer.
        return !(a & FILE_ATTRIBUTE_HIDDEN.0 != 0 && a & FILE_ATTRIBUTE_SYSTEM.0 != 0);
    }
    a & FILE_ATTRIBUTE_HIDDEN.0 == 0
}

/// Lists one folder. Fast path: FindFirstFileEx with large fetch and no short names.
pub fn list_dir(dir: &str, show_hidden: bool) -> std::result::Result<Vec<Item>, String> {
    let pattern = if dir.ends_with('\\') { format!("{dir}*") } else { format!("{dir}\\*") };
    let mut d = WIN32_FIND_DATAW::default();
    let h = unsafe {
        FindFirstFileExW(
            &HSTRING::from(pattern.as_str()),
            FindExInfoBasic,
            &mut d as *mut _ as *mut _,
            FindExSearchNameMatch,
            None,
            FIND_FIRST_EX_LARGE_FETCH,
        )
    };
    let h = match h {
        Ok(h) => h,
        Err(e) => {
            let code = (e.code().0 & 0xFFFF) as u32;
            if code == ERROR_FILE_NOT_FOUND.0 {
                return Ok(Vec::new());
            }
            return Err(e.message().to_string());
        }
    };
    let mut out = Vec::with_capacity(256);
    loop {
        let n = from_wide(&d.cFileName);
        if n != "." && n != ".." && visible(&d, show_hidden) {
            out.push(item_from(dir, &d));
        }
        if unsafe { FindNextFileW(h, &mut d) }.is_err() {
            break;
        }
    }
    unsafe {
        let _ = FindClose(h);
    }
    Ok(out)
}

/// Recursive name search below root. Sends batches; stops when `stop` is set.
pub fn search(root: &str, query: &str, show_hidden: bool, stop: Arc<AtomicBool>, mut emit: impl FnMut(Vec<Item>) -> bool) {
    let q = query.to_lowercase();
    let mut stack = vec![root.to_string()];
    let mut batch = Vec::new();
    let mut found = 0usize;
    while let Some(dir) = stack.pop() {
        if stop.load(Ordering::Relaxed) {
            return;
        }
        let Ok(items) = list_dir(&dir, show_hidden) else { continue };
        for it in items {
            if it.dir && it.attrs & FILE_ATTRIBUTE_REPARSE_POINT.0 == 0 {
                stack.push(it.path.clone());
            }
            if it.name.to_lowercase().contains(&q) {
                batch.push(it);
                found += 1;
            }
        }
        if batch.len() >= 64 {
            if !emit(std::mem::take(&mut batch)) {
                return;
            }
        }
        if found >= 5000 {
            break;
        }
    }
    emit(batch);
}

#[derive(Clone, Debug)]
pub struct Drive {
    pub root: String,
    pub name: String,
    pub total: u64,
    pub free: u64,
    pub removable: bool,
}

pub fn drives() -> Vec<Drive> {
    let mut buf = vec![0u16; 512];
    let n = unsafe { GetLogicalDriveStringsW(Some(&mut buf)) } as usize;
    let mut out = Vec::new();
    for root in buf[..n.min(buf.len())].split(|&c| c == 0).filter(|s| !s.is_empty()) {
        let root = String::from_utf16_lossy(root);
        let hroot = HSTRING::from(root.as_str());
        let kind = unsafe { GetDriveTypeW(&hroot) };
        if kind == 1 {
            continue; // DRIVE_NO_ROOT_DIR
        }
        if kind == 4 {
            // Network drive: any query can block for a long time while the share is offline.
            let letter = root.trim_end_matches('\\').to_string();
            out.push(Drive { name: format!("Netzlaufwerk ({letter})"), root, total: 0, free: 0, removable: false });
            continue;
        }
        let mut info = SHFILEINFOW::default();
        unsafe {
            SHGetFileInfoW(&hroot, FILE_FLAGS_AND_ATTRIBUTES(0), Some(&mut info), std::mem::size_of::<SHFILEINFOW>() as u32, SHGFI_DISPLAYNAME);
        }
        let mut name = from_wide(&info.szDisplayName);
        if name.is_empty() {
            name = root.clone();
        }
        let (mut free, mut total) = (0u64, 0u64);
        unsafe {
            let _ = GetDiskFreeSpaceExW(&hroot, Some(&mut free), Some(&mut total), None);
        }
        out.push(Drive { root, name, total, free, removable: kind == 2 || kind == 5 });
    }
    out
}

pub fn known_folder(id: &GUID) -> Option<String> {
    unsafe {
        let p = SHGetKnownFolderPath(id, KNOWN_FOLDER_FLAG(0), None).ok()?;
        let s = p.to_string().ok();
        CoTaskMemFree(Some(p.0 as *const _));
        s
    }
}

pub fn free_space(dir: &str) -> Option<u64> {
    let root: String = dir.chars().take(3).collect();
    if dir.starts_with("\\\\") || unsafe { GetDriveTypeW(&HSTRING::from(root.as_str())) } == 4 {
        return None; // network locations can block
    }
    let mut free = 0u64;
    unsafe { GetDiskFreeSpaceExW(&HSTRING::from(dir), Some(&mut free), None, None).ok()? };
    Some(free)
}

pub fn is_dir(p: &str) -> bool {
    let a = unsafe { GetFileAttributesW(&HSTRING::from(p)) };
    a != INVALID_FILE_ATTRIBUTES && a & FILE_ATTRIBUTE_DIRECTORY.0 != 0
}

pub fn exists(p: &str) -> bool {
    unsafe { GetFileAttributesW(&HSTRING::from(p)) != INVALID_FILE_ATTRIBUTES }
}

pub fn parent(p: &str) -> Option<String> {
    let t = p.trim_end_matches('\\');
    if t.len() <= 2 {
        return None; // "C:" -> This PC
    }
    let i = t.rfind('\\')?;
    let par = &t[..i];
    Some(if par.len() == 2 && par.ends_with(':') { format!("{par}\\") } else { par.to_string() })
}

pub fn leaf(p: &str) -> String {
    let t = p.trim_end_matches('\\');
    match t.rfind('\\') {
        Some(i) => t[i + 1..].to_string(),
        None => t.to_string(),
    }
}

pub fn shell_display_name(p: &str) -> String {
    let mut info = SHFILEINFOW::default();
    unsafe {
        SHGetFileInfoW(&HSTRING::from(p), FILE_FLAGS_AND_ATTRIBUTES(0), Some(&mut info), std::mem::size_of::<SHFILEINFOW>() as u32, SHGFI_DISPLAYNAME);
    }
    let s = from_wide(&info.szDisplayName);
    if s.is_empty() {
        leaf(p)
    } else {
        s
    }
}

pub fn type_name(ext: &str, dir: bool) -> String {
    if dir {
        return "Ordner".into();
    }
    let probe = if ext.is_empty() { "file".to_string() } else { format!("x.{ext}") };
    let mut info = SHFILEINFOW::default();
    unsafe {
        SHGetFileInfoW(
            &HSTRING::from(probe.as_str()),
            FILE_ATTRIBUTE_NORMAL,
            Some(&mut info),
            std::mem::size_of::<SHFILEINFOW>() as u32,
            SHGFI_TYPENAME | SHGFI_USEFILEATTRIBUTES,
        );
    }
    let t = from_wide(&info.szTypeName);
    if t.is_empty() {
        if ext.is_empty() { "Datei".into() } else { format!("{}-Datei", ext.to_uppercase()) }
    } else {
        t
    }
}

/// macOS style sizes: decimal units, German decimal comma.
pub fn fmt_size(b: u64) -> String {
    if b < 1000 {
        return format!("{b} Byte");
    }
    let units = ["KB", "MB", "GB", "TB", "PB"];
    let mut v = b as f64 / 1000.0;
    let mut i = 0;
    while v >= 1000.0 && i < units.len() - 1 {
        v /= 1000.0;
        i += 1;
    }
    let s = if v < 10.0 { format!("{v:.1}") } else { format!("{v:.0}") };
    format!("{} {}", s.replace('.', ","), units[i])
}

fn local(ft: u64) -> SYSTEMTIME {
    let f = FILETIME { dwLowDateTime: ft as u32, dwHighDateTime: (ft >> 32) as u32 };
    let mut l = FILETIME::default();
    let mut st = SYSTEMTIME::default();
    unsafe {
        let _ = windows::Win32::Storage::FileSystem::FileTimeToLocalFileTime(&f, &mut l);
        let _ = windows::Win32::System::Time::FileTimeToSystemTime(&l, &mut st);
    }
    st
}

fn day_number(st: &SYSTEMTIME) -> i64 {
    // Days since a fixed epoch (proleptic Gregorian), good enough for "today"/"yesterday".
    let (y, m, d) = (st.wYear as i64, st.wMonth as i64, st.wDay as i64);
    let a = (14 - m) / 12;
    let yy = y + 4800 - a;
    let mm = m + 12 * a - 3;
    d + (153 * mm + 2) / 5 + 365 * yy + yy / 4 - yy / 100 + yy / 400 - 32045
}

/// "Heute, 18:37", "Gestern, 09:12" or "12.12.2026, 10:20" like the Finder.
pub fn fmt_date(ft: u64) -> String {
    if ft == 0 {
        return "--".into();
    }
    let st = local(ft);
    let now = unsafe { windows::Win32::System::SystemInformation::GetLocalTime() };
    let dn = day_number(&st);
    let today = day_number(&now);
    let time = format!("{:02}:{:02}", st.wHour, st.wMinute);
    if dn == today {
        format!("Heute, {time}")
    } else if dn == today - 1 {
        format!("Gestern, {time}")
    } else {
        format!("{:02}.{:02}.{}, {time}", st.wDay, st.wMonth, st.wYear)
    }
}

pub fn explorer_flag(name: &str) -> Option<u32> {
    crate::theme::reg_dword("Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced", name)
}
