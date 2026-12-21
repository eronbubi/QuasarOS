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
    #[cfg(test)]
    return Some(std::env::temp_dir().join(format!("quasar-tags-test-{}.txt", std::process::id())));
    #[cfg(not(test))]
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
                            map.insert(key(path), (path.to_string(), b & 0x7F));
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
                s.map.insert(key(&np), (np, b));
            }
        }
        save(s);
    });
}

/// A copy (Dateien copied `from` to `to`) gets the same tags. Only the top item: copying a
/// folder does not copy the tags of everything inside.
pub fn copied(from: &str, to: &str) {
    let bits = get(from);
    if bits == 0 {
        return;
    }
    with(|s| {
        let to = to.trim_end_matches('\\');
        s.map.insert(key(to), (to.to_string(), bits));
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

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn set_get_move_and_keys() {
        let a = r"C:\Users\x\Docs\Plan.txt".to_string();
        let dir = r"C:\Users\x\Docs".to_string();
        let inner = r"C:\Users\x\Docs\Sub\Bild.png".to_string();
        set(&[a.clone(), inner.clone()], 0, true);
        set(&[a.clone()], 4, true);
        assert_eq!(get(&a), 0b1_0001);
        // case and slashes do not matter
        assert_eq!(get(r"c:/users/x/docs/plan.TXT"), 0b1_0001);
        // turning a colour off keeps the others; the last one removes the entry
        set(&[a.clone()], 0, false);
        assert_eq!(get(&a), 0b1_0000);
        // a moved folder takes the tags of everything inside along
        moved(&dir, r"D:\Archiv\Docs");
        assert_eq!(get(&a), 0);
        assert_eq!(get(r"D:\Archiv\Docs\Plan.txt"), 0b1_0000);
        assert_eq!(get(r"D:\Archiv\Docs\Sub\Bild.png"), 0b1);
        // a folder whose name only starts the same is not touched
        set(&[r"C:\A\Docs2\x.txt".to_string()], 2, true);
        moved(r"C:\A\Docs", r"C:\A\Neu");
        assert_eq!(get(r"C:\A\Docs2\x.txt"), 0b100);
        // non-ASCII names survive a move
        set(&[r"C:\Ä\Ölfarbe.png".to_string()], 5, true);
        moved(r"C:\Ä", r"C:\Übung");
        assert_eq!(get(r"C:\Übung\Ölfarbe.png"), 0b10_0000);
        let mut blue = tagged(4);
        blue.sort();
        assert_eq!(blue, vec![r"D:\Archiv\Docs\Plan.txt".to_string()]);
        let _ = std::fs::remove_file(file().unwrap());
    }
}
