// Colours: Windows Explorer layout, macOS Finder palette. Light/dark follows Windows, the accent
// colour follows the QuasarOS settings (same eight macOS accent colours).
use std::path::PathBuf;
use windows::core::*;
use windows::Win32::Graphics::Direct2D::Common::D2D1_COLOR_F;
use windows::Win32::System::Registry::*;

pub type Color = D2D1_COLOR_F;

pub fn hex(rgb: u32, a: f32) -> Color {
    Color {
        r: ((rgb >> 16) & 255) as f32 / 255.0,
        g: ((rgb >> 8) & 255) as f32 / 255.0,
        b: (rgb & 255) as f32 / 255.0,
        a,
    }
}

pub fn rgba(r: f32, g: f32, b: f32, a: f32) -> Color {
    Color { r, g, b, a }
}

pub fn with_alpha(c: Color, a: f32) -> Color {
    Color { a: c.a * a, ..c }
}

const ACCENT_LIGHT: [u32; 8] = [0x007AFF, 0xAF52DE, 0xFF2D55, 0xFF3B30, 0xFF9500, 0xFFCC00, 0x28CD41, 0x8E8E93];
const ACCENT_DARK: [u32; 8] = [0x0A84FF, 0xBF5AF2, 0xFF375F, 0xFF453A, 0xFF9F0A, 0xFFD60A, 0x32D74B, 0x98989D];

#[derive(Clone)]
pub struct Theme {
    pub dark: bool,
    pub accent_index: usize,
    pub accent: Color,
    pub bg: Color,
    pub stripe: Color,
    pub sidebar: Color,
    pub toolbar: Color,
    pub sep: Color,
    pub text: Color,
    pub text2: Color,
    pub text3: Color,
    pub field: Color,
    pub sel_inactive: Color,
    pub side_sel: Color,
    pub hover: Color,
    pub menu_bg: Color,
    pub menu_border: Color,
}

pub fn reg_dword(path: &str, name: &str) -> Option<u32> {
    let mut v: u32 = 0;
    let mut sz: u32 = 4;
    let r = unsafe {
        RegGetValueW(
            HKEY_CURRENT_USER,
            &HSTRING::from(path),
            &HSTRING::from(name),
            RRF_RT_REG_DWORD,
            None,
            Some(&mut v as *mut u32 as *mut _),
            Some(&mut sz),
        )
    };
    if r.is_ok() {
        Some(v)
    } else {
        None
    }
}

pub fn system_dark() -> bool {
    reg_dword("Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize", "AppsUseLightTheme") == Some(0)
}

/// settings.ini of QuasarOS (portable build next to the exe, else %LOCALAPPDATA%\QuasarOS).
pub fn quasar_settings_path() -> Option<PathBuf> {
    let exe = std::env::current_exe().ok()?;
    let dir = exe.parent()?.to_path_buf();
    if dir.join("portable.flag").exists() {
        return Some(dir.join("data").join("settings.ini"));
    }
    let la = std::env::var_os("LOCALAPPDATA")?;
    Some(PathBuf::from(la).join("QuasarOS").join("settings.ini"))
}

fn read_settings() -> Option<String> {
    let p = quasar_settings_path()?;
    let text = std::fs::read_to_string(p).ok()?;
    Some(text.strip_prefix('\u{feff}').map(|s| s.to_string()).unwrap_or(text))
}

pub fn quasar_setting_str(key: &str) -> Option<String> {
    let text = read_settings()?;
    for line in text.lines() {
        if let Some((k, v)) = line.split_once('=') {
            if k.trim() == key {
                return Some(v.trim().to_string());
            }
        }
    }
    None
}

pub fn quasar_setting(key: &str) -> Option<i32> {
    quasar_setting_str(key)?.parse().ok()
}

/// Sets one key in settings.ini. Never writes when the file cannot be read (only a missing
/// file is created), and replaces the file atomically (temp file + MoveFileEx).
pub fn write_setting(key: &str, value: &str) -> bool {
    match quasar_settings_path() {
        Some(p) => write_setting_at(&p, key, value),
        None => false,
    }
}

pub fn write_setting_at(p: &std::path::Path, key: &str, value: &str) -> bool {
    use windows::Win32::Storage::FileSystem::{MoveFileExW, MOVEFILE_REPLACE_EXISTING, MOVEFILE_WRITE_THROUGH};
    let p = p.to_path_buf();
    let Some(dir) = p.parent() else { return false };
    if !dir.exists() {
        return false;
    }
    let text = match std::fs::read(&p) {
        Ok(b) => match String::from_utf8(b) {
            Ok(s) => s,
            Err(_) => return false,
        },
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => String::new(),
        Err(_) => return false,
    };
    let text = text.strip_prefix('\u{feff}').unwrap_or(&text);
    let mut found = false;
    let mut lines: Vec<String> = Vec::new();
    for l in text.lines() {
        match l.split_once('=') {
            Some((k, v)) if k.trim() == key => {
                if v.trim() == value && !found {
                    found = true;
                    lines.push(l.to_string());
                    continue;
                }
                if !found {
                    found = true;
                    lines.push(format!("{key}={value}"));
                }
            }
            _ => lines.push(l.to_string()),
        }
    }
    if !found {
        lines.push(format!("{key}={value}"));
    }
    let out = lines.join("\n") + "\n";
    if out == text {
        return true;
    }
    let tmp = dir.join(format!("settings.ini.{}.tmp", std::process::id()));
    if std::fs::write(&tmp, out.as_bytes()).is_err() {
        let _ = std::fs::remove_file(&tmp);
        return false;
    }
    let ok = unsafe {
        MoveFileExW(&HSTRING::from(tmp.as_os_str()), &HSTRING::from(p.as_os_str()), MOVEFILE_REPLACE_EXISTING | MOVEFILE_WRITE_THROUGH).is_ok()
    };
    if !ok {
        let _ = std::fs::remove_file(&tmp);
    }
    ok
}

impl Theme {
    pub fn load() -> Theme {
        let dark = system_dark();
        let idx = quasar_setting("accent").unwrap_or(0).clamp(0, 7) as usize;
        let accent = hex(if dark { ACCENT_DARK[idx] } else { ACCENT_LIGHT[idx] }, 1.0);
        if dark {
            Theme {
                dark,
                accent_index: idx,
                accent,
                bg: hex(0x1E1E1E, 1.0),
                stripe: hex(0x242426, 1.0),
                sidebar: hex(0x2A2A2C, 1.0),
                toolbar: hex(0x262628, 1.0),
                sep: rgba(1.0, 1.0, 1.0, 0.09),
                text: hex(0xF5F5F7, 1.0),
                text2: hex(0x98989D, 1.0),
                text3: hex(0x6E6E73, 1.0),
                field: hex(0x3A3A3C, 1.0),
                sel_inactive: hex(0x464648, 1.0),
                side_sel: rgba(1.0, 1.0, 1.0, 0.10),
                hover: rgba(1.0, 1.0, 1.0, 0.07),
                menu_bg: hex(0x2C2C2E, 1.0),
                menu_border: rgba(1.0, 1.0, 1.0, 0.12),
            }
        } else {
            Theme {
                dark,
                accent_index: idx,
                accent,
                bg: hex(0xFFFFFF, 1.0),
                stripe: hex(0xF4F5F5, 1.0),
                sidebar: hex(0xEDEDEF, 1.0),
                toolbar: hex(0xF7F7F8, 1.0),
                sep: rgba(0.0, 0.0, 0.0, 0.09),
                text: hex(0x1D1D1F, 1.0),
                text2: hex(0x86868B, 1.0),
                text3: hex(0xAEAEB2, 1.0),
                field: hex(0xE6E6E9, 1.0),
                sel_inactive: hex(0xDCDCDE, 1.0),
                side_sel: rgba(0.0, 0.0, 0.0, 0.085),
                hover: rgba(0.0, 0.0, 0.0, 0.05),
                menu_bg: hex(0xF6F6F7, 1.0),
                menu_border: rgba(0.0, 0.0, 0.0, 0.12),
            }
        }
    }
}

/// Debug log (only with QF_DEBUG=1): %TEMP%\quasarfiles.log
pub fn dlog(msg: &str) {
    if std::env::var_os("QF_DEBUG").is_none() {
        return;
    }
    if let Some(t) = std::env::var_os("TEMP") {
        use std::io::Write;
        if let Ok(mut f) = std::fs::OpenOptions::new().create(true).append(true).open(std::path::Path::new(&t).join("quasarfiles.log")) {
            let _ = writeln!(f, "{:?} {msg}", std::time::SystemTime::now().duration_since(std::time::UNIX_EPOCH).unwrap_or_default().as_millis());
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn tmp(name: &str) -> std::path::PathBuf {
        let d = std::env::temp_dir().join(format!("dateien-test-theme-{}-{name}", std::process::id()));
        let _ = std::fs::create_dir_all(&d);
        d.join("settings.ini")
    }

    #[test]
    fn write_setting_replaces_one_key_and_keeps_the_rest() {
        let p = tmp("a");
        std::fs::write(&p, "accent=3\nfilesMode=0\nlanguage=de\n").unwrap();
        assert!(write_setting_at(&p, "filesMode", "1"));
        assert_eq!(std::fs::read_to_string(&p).unwrap(), "accent=3\nfilesMode=1\nlanguage=de\n");
        assert!(write_setting_at(&p, "newKey", "x"));
        assert!(std::fs::read_to_string(&p).unwrap().ends_with("newKey=x\n"));
        let _ = std::fs::remove_dir_all(p.parent().unwrap());
    }

    #[test]
    fn write_setting_never_wipes_an_unreadable_file() {
        let p = tmp("b");
        // not UTF-8: must not be rewritten
        std::fs::write(&p, b"accent=3\n\xff\xfe garbage\n").unwrap();
        assert!(!write_setting_at(&p, "filesMode", "1"));
        assert_eq!(std::fs::read(&p).unwrap(), b"accent=3\n\xff\xfe garbage\n");
        // missing file is created
        let q = tmp("c");
        let _ = std::fs::remove_file(&q);
        assert!(write_setting_at(&q, "filesMode", "1"));
        assert_eq!(std::fs::read_to_string(&q).unwrap(), "filesMode=1\n");
        let _ = std::fs::remove_dir_all(p.parent().unwrap());
        let _ = std::fs::remove_dir_all(q.parent().unwrap());
    }
}
