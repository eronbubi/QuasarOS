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
    /// Creation time on this disk: when a download or copy arrived ("Date Added" in Finder).
    pub ctime: u64,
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
    /// everything with one colour tag (tags.rs)
    Tag(u8),
    /// recently opened files (Windows' Recent folder), newest first
    Recent,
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
        ctime: filetime(d.ftCreationTime),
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

/// Recently opened files: the shortcuts in Windows' Recent folder, resolved, newest first. Only
/// files that still exist; folders are left out (as in Finder's Recents), and so are network
/// paths (a slow server must not hold the list up). Needs COM on the calling thread.
/// QUASAR_RECENT_DIR replaces the folder (tests never show the real list).
#[allow(dead_code)] // the whole list at once (tests); the app takes it in batches
pub fn recent_files(max: usize) -> Vec<Item> {
    let mut all = Vec::new();
    recent_files_each(max, |batch| all.extend(batch));
    all
}

/// The same, handed out in small batches as they are found (the newest come first).
pub fn recent_files_each(max: usize, mut out_batch: impl FnMut(Vec<Item>)) {
    use windows::Win32::System::Com::*;
    let dir = std::env::var("QUASAR_RECENT_DIR").ok().or_else(|| known_folder(&FOLDERID_Recent));
    let Some(dir) = dir else { return };
    let mut links: Vec<(u64, String)> = Vec::new();
    if let Ok(rd) = std::fs::read_dir(&dir) {
        for e in rd.flatten() {
            let p = e.path();
            if !p.extension().map(|x| x.eq_ignore_ascii_case("lnk")).unwrap_or(false) {
                continue;
            }
            let t = e.metadata().ok().and_then(|m| m.modified().ok()).and_then(|t| t.duration_since(std::time::UNIX_EPOCH).ok()).map(|d| d.as_secs()).unwrap_or(0);
            links.push((t, p.to_string_lossy().to_string()));
        }
    }
    links.sort_by(|a, b| b.0.cmp(&a.0));
    let mut found = 0usize;
    let mut batch: Vec<Item> = Vec::new();
    let mut seen = std::collections::HashSet::new();
    for (opened, lnk) in links.iter().take(max * 3) {
        if found >= max {
            break;
        }
        let target = unsafe {
            let Ok(link) = CoCreateInstance::<_, IShellLinkW>(&ShellLink, None, CLSCTX_INPROC_SERVER) else { continue };
            let Ok(pf) = link.cast::<IPersistFile>() else { continue };
            if pf.Load(&HSTRING::from(lnk.as_str()), STGM_READ).is_err() {
                continue;
            }
            let mut buf = [0u16; 1024];
            // flags 0: environment variables in the stored path come back expanded
            if link.GetPath(&mut buf, std::ptr::null_mut(), 0).is_err() {
                continue;
            }
            let n = buf.iter().position(|&c| c == 0).unwrap_or(buf.len());
            String::from_utf16_lossy(&buf[..n])
        };
        if target.is_empty() || target.starts_with("\\\\") || !seen.insert(target.to_lowercase()) {
            continue;
        }
        let root: String = target.chars().take(3).collect();
        if unsafe { GetDriveTypeW(&HSTRING::from(root.as_str())) } == 4 {   // DRIVE_REMOTE
            continue;
        }
        if let Some(mut it) = item_for(&target) {
            if !it.dir {
                // "Date Added" of this view is the time it was last opened (FILETIME units)
                it.ctime = (opened + 11_644_473_600) * 10_000_000;
                batch.push(it);
                found += 1;
                if batch.len() >= 20 {
                    out_batch(std::mem::take(&mut batch));
                }
            }
        }
    }
    if !batch.is_empty() {
        out_batch(batch);
    }
}

/// One file or folder by its full path (for the tag lists); None when it is gone.
pub fn item_for(path: &str) -> Option<Item> {
    let p = path.trim_end_matches('\\');
    let dir = parent(p)?;
    let mut d = WIN32_FIND_DATAW::default();
    let h = unsafe { FindFirstFileW(&HSTRING::from(p), &mut d) }.ok()?;
    unsafe {
        let _ = FindClose(h);
    }
    Some(item_from(&dir, &d))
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
            out.push(Drive { name: crate::i18n::f1(crate::i18n::T::NetworkDrive, &letter), root, total: 0, free: 0, removable: false });
            continue;
        }
        let letter = root.trim_end_matches('\\').to_string();
        let mut name = if shell_speaks_ui_language() {
            let mut info = SHFILEINFOW::default();
            unsafe {
                SHGetFileInfoW(&hroot, FILE_FLAGS_AND_ATTRIBUTES(0), Some(&mut info), std::mem::size_of::<SHFILEINFOW>() as u32, SHGFI_DISPLAYNAME);
            }
            from_wide(&info.szDisplayName)
        } else {
            // The shell would name unlabelled drives in the Windows language: use the volume
            // label, else a generic name in the UI language.
            let mut label = [0u16; 261];
            let ok = unsafe { GetVolumeInformationW(&hroot, Some(&mut label), None, None, None, None).is_ok() };
            let label = if ok { from_wide(&label) } else { String::new() };
            use crate::i18n::{tr, T};
            let generic = match kind {
                2 => tr(T::UsbDrive),
                5 => tr(T::OpticalDrive),
                _ => tr(T::LocalDisk),
            };
            format!("{} ({letter})", if label.is_empty() { generic } else { label.as_str() })
        };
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
    if let Some(rest) = t.strip_prefix("\\\\") {
        // "\\server\share" is the root of a network path
        if rest.split('\\').filter(|s| !s.is_empty()).count() <= 2 {
            return None;
        }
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

/// Is the Windows display language the same as the app language? Then the shell's own type
/// names fit; otherwise Dateien names the kinds itself (no German names in an English UI).
fn shell_speaks_ui_language() -> bool {
    use crate::i18n::Lang;
    let primary = unsafe { windows::Win32::Globalization::GetUserDefaultUILanguage() } & 0x3FF;
    let want = match crate::i18n::lang() {
        Lang::En => 0x09,
        Lang::De => 0x07,
        Lang::Ru => 0x19,
        Lang::Zh => 0x04,
        Lang::Hi => 0x39,
        Lang::Ar => 0x01,
    };
    primary == want
}

fn own_kind(ext: &str) -> String {
    use crate::i18n::{f1, tr, T};
    let up = ext.to_uppercase();
    let t = match ext {
        "" => return tr(T::KindFile).to_string(),
        "txt" | "log" | "text" => return tr(T::KindText).to_string(),
        "pdf" => return tr(T::KindPdf).to_string(),
        "exe" | "msi" | "appx" | "msix" | "appref-ms" => return tr(T::KindApp).to_string(),
        "lnk" | "url" => return tr(T::KindAlias).to_string(),
        "png" | "jpg" | "jpeg" | "gif" | "bmp" | "webp" | "heic" | "tif" | "tiff" | "ico" | "svg" | "avif" => T::KindImage,
        "mp3" | "wav" | "flac" | "m4a" | "aac" | "ogg" | "wma" | "mid" | "opus" => T::KindAudio,
        "mp4" | "mov" | "mkv" | "avi" | "webm" | "wmv" | "m4v" => T::KindVideo,
        "zip" | "rar" | "7z" | "tar" | "gz" | "bz2" | "xz" | "cab" | "iso" => T::KindArchive,
        "doc" | "docx" | "rtf" | "odt" | "xls" | "xlsx" | "ods" | "csv" | "ppt" | "pptx" | "odp" | "md" => T::KindDoc,
        "rs" | "py" | "js" | "ts" | "tsx" | "jsx" | "c" | "cpp" | "h" | "hpp" | "cs" | "java" | "go" | "html" | "css" | "json" | "xml" | "yml" | "yaml" | "toml"
        | "ps1" | "bat" | "cmd" | "sh" | "lua" | "kt" | "swift" | "sql" | "ini" => T::KindCode,
        _ => T::KindExtFile,
    };
    f1(t, &up)
}

pub fn type_name(ext: &str, dir: bool) -> String {
    if dir {
        return crate::i18n::tr(crate::i18n::T::Folder).into();
    }
    if !shell_speaks_ui_language() {
        return own_kind(ext);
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
        own_kind(ext)
    } else {
        t
    }
}

/// macOS style sizes in the UI language.
pub fn fmt_size(b: u64) -> String {
    crate::i18n::size(b)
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

/// "Today at 6:37 PM", "Heute, 18:37" or "Dec 12, 2026 at 10:20 AM" like the Finder, in the
/// UI language.
pub fn fmt_date(ft: u64) -> String {
    if ft == 0 {
        return "--".into();
    }
    let st = local(ft);
    let now = unsafe { windows::Win32::System::SystemInformation::GetLocalTime() };
    let dn = day_number(&st);
    let today = day_number(&now);
    if dn == today || dn == today - 1 {
        crate::i18n::relative_day(dn == today, st.wHour, st.wMinute)
    } else {
        crate::i18n::date_time(st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute)
    }
}

pub fn explorer_flag(name: &str) -> Option<u32> {
    crate::theme::reg_dword("Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced", name)
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn parents() {
        assert_eq!(parent("C:\\a\\b"), Some("C:\\a".into()));
        assert_eq!(parent("C:\\a"), Some("C:\\".into()));
        assert_eq!(parent("C:\\"), None);
        assert_eq!(parent("\\\\srv\\share\\dir"), Some("\\\\srv\\share".into()));
        assert_eq!(parent("\\\\srv\\share"), None);
        assert_eq!(leaf("C:\\a\\b.txt"), "b.txt");
    }
}

#[cfg(test)]
mod recent_tests {
    /// Against the real Recent folder: only counts and timing are printed, never names.
    #[test]
    #[ignore]
    fn real_recent_folder_counts_only() {
        unsafe {
            let _ = windows::Win32::System::Com::CoInitializeEx(None, windows::Win32::System::Com::COINIT_APARTMENTTHREADED);
        }
        let t = std::time::Instant::now();
        let items = super::recent_files(150);
        let ms = t.elapsed().as_millis();
        let sorted = items.windows(2).all(|w| w[0].ctime >= w[1].ctime);
        let dirs = items.iter().filter(|i| i.dir).count();
        eprintln!("recent files: {} items in {} ms, newest first: {}, folders: {}", items.len(), ms, sorted, dirs);
        assert!(sorted && dirs == 0);
    }
}
