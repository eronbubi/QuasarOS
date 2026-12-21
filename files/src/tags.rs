// Colour tags for files and folders, like Finder's (QuasarOS 3.1). They are kept in file-tags.txt
// next to settings.ini, one "<bits> <path>" per line, so tagging never changes the file itself
// (no streams, no new modified date). Renames and moves made in Dateien carry the tags along.
use std::collections::HashMap;
use std::sync::Mutex;

pub const COUNT: usize = 7;
/// red, orange, yellow, green, blue, purple, grey
pub const COLORS: [u32; COUNT] = [0xFF3B30, 0xFF9500, 0xFFCC00, 0x34C759, 0x0A84FF, 0xAF52DE, 0x8E8E93];

struct Store {
    map: HashMap<String, (String, u8)>, // lower-case path -> (path as written, bits)
}

static STORE: Mutex<Option<Store>> = Mutex::new(None);

fn file() -> Option<std::path::PathBuf> {
    Some(crate::theme::quasar_settings_path()?.with_file_name("file-tags.txt"))
}

fn with<R>(f: impl FnOnce(&mut Store) -> R) -> R {
    let mut g = STORE.lock().unwrap_or_else(|e| e.into_inner());
    if g.is_none() {
        let mut map = HashMap::new();
        if let Some(text) = file().and_then(|p| std::fs::read_to_string(p).ok()) {
            for line in text.lines() {
                if let Some((bits, path)) = line.split_once(' ') {
                    if let Ok(b) = bits.parse::<u8>() {
                        if b != 0 && !path.is_empty() {
                            map.insert(path.to_lowercase(), (path.to_string(), b & 0x7F));
                        }
                    }
                }
            }
        }
        *g = Some(Store { map });
    }
    f(g.as_mut().unwrap())
}

fn save(s: &Store) {
    if let Some(p) = file() {
        let mut lines: Vec<String> = s.map.values().map(|(path, b)| format!("{} {}", b, path)).collect();
        lines.sort();
        let tmp = p.with_extension("txt.tmp");
        if std::fs::write(&tmp, lines.join("\n") + "\n").is_ok() {
            let _ = std::fs::rename(&tmp, &p);
        }
    }
}

fn key(p: &str) -> String {
    p.replace('/', "\\").trim_end_matches('\\').to_lowercase()
}

pub fn get(path: &str) -> u8 {
    with(|s| s.map.get(&key(path)).map(|v| v.1).unwrap_or(0))
}

/// Turns one colour on or off for several paths at once.
pub fn set(paths: &[String], color: usize, on: bool) {
    if color >= COUNT {
        return;
    }
    with(|s| {
        for p in paths {
            let k = key(p);
            let bits = s.map.get(&k).map(|v| v.1).unwrap_or(0);
            let nb = if on { bits | (1 << color) } else { bits & !(1 << color) };
            if nb == 0 {
                s.map.remove(&k);
            } else {
                s.map.insert(k, (p.trim_end_matches('\\').to_string(), nb));
            }
        }
        save(s);
    });
}

/// A file or folder got a new path (rename or move in Dateien): its tags, and those of
/// everything inside a moved folder, follow.
pub fn moved(old: &str, new: &str) {
    let ok = key(old);
    let prefix = format!("{}\\", ok);
    with(|s| {
        let hit: Vec<String> = s.map.keys().filter(|k| **k == ok || k.starts_with(&prefix)).cloned().collect();
        if hit.is_empty() {
            return;
        }
        let new = new.trim_end_matches('\\');
        for k in hit {
            if let Some((path, b)) = s.map.remove(&k) {
                let skip = old.trim_end_matches('\\').chars().count();
                let rest: String = path.chars().skip(skip).collect();
                let np = format!("{}{}", new, rest);
                s.map.insert(np.to_lowercase(), (np, b));
            }
        }
        save(s);
    });
}

/// Every path with this colour (the paths may no longer exist).
pub fn tagged(color: usize) -> Vec<String> {
    if color >= COUNT {
        return Vec::new();
    }
    with(|s| s.map.values().filter(|(_, b)| b & (1 << color) != 0).map(|(p, _)| p.clone()).collect())
}
