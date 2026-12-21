// Colour tags for files and folders, like Finder's (QuasarOS 3.1). They are kept in file-tags.txt
// next to settings.ini, one "<bits> <path>" per line, so tagging never changes the file itself
// (no streams, no new modified date). Renames and moves made in Dateien carry the tags along.
use std::collections::HashMap;
use std::sync::Mutex;
use std::time::{Duration, Instant, SystemTime};
use windows::core::w;
use windows::Win32::Foundation::{CloseHandle, HANDLE, WAIT_ABANDONED, WAIT_OBJECT_0};
use windows::Win32::System::Threading::{CreateMutexW, ReleaseMutex, WaitForSingleObject};

pub const COUNT: usize = 7;
/// red, orange, yellow, green, blue, purple, grey
pub const COLORS: [u32; COUNT] = [0xFF3B30, 0xFF9500, 0xFFCC00, 0x34C759, 0x0A84FF, 0xAF52DE, 0x8E8E93];

// Every Dateien window is its own process. Each keeps a copy of the file in memory, looks at
// the file again at most every 0.7 s for reading, and re-reads it before every change under a
// mutex shared by all processes, so two windows never undo each other's tags.
struct Store {
    map: HashMap<String, (String, u8)>, // key(path) -> (path as written, bits)
    stamp: Option<(u64, SystemTime)>,   // size and time of the file as last read
    checked: Option<Instant>,
    broken: bool,                       // the file could not be read: never overwrite it
}

static STORE: Mutex<Option<Store>> = Mutex::new(None);

fn file() -> Option<std::path::PathBuf> {
    #[cfg(test)]
    return Some(std::env::temp_dir().join(format!("quasar-tags-test-{}.txt", std::process::id())));
    #[cfg(not(test))]
    Some(crate::theme::quasar_settings_path()?.with_file_name("file-tags.txt"))
}

fn stamp() -> Option<(u64, SystemTime)> {
    let m = std::fs::metadata(file()?).ok()?;
    Some((m.len(), m.modified().ok()?))
}

/// Ok(empty) when there is no file yet; Err when it exists but cannot be read.
fn read_file() -> Result<HashMap<String, (String, u8)>, ()> {
    let Some(p) = file() else { return Ok(HashMap::new()) };
    let bytes = match std::fs::read(&p) {
        Ok(b) => b,
        Err(e) if e.kind() == std::io::ErrorKind::NotFound => return Ok(HashMap::new()),
        Err(_) => return Err(()),
    };
    let text = String::from_utf8(bytes).map_err(|_| ())?;
    let mut map = HashMap::new();
    for line in text.lines() {
        if let Some((bits, path)) = line.split_once(' ') {
            if let Ok(b) = bits.parse::<u8>() {
                if b & 0x7F != 0 && !path.is_empty() {
                    map.insert(key(path), (path.to_string(), b & 0x7F));
                }
            }
        }
    }
    Ok(map)
}

fn refresh(s: &mut Store, force: bool) {
    if !force && s.checked.map(|t| t.elapsed() < Duration::from_millis(700)).unwrap_or(false) {
        return;
    }
    s.checked = Some(Instant::now());
    let now = stamp();
    if !force && now == s.stamp && s.stamp.is_some() {
        return;
    }
    match read_file() {
        Ok(m) => {
            s.map = m;
            s.broken = false;
            s.stamp = now;
        }
        Err(()) => s.broken = true, // keep what we have, and do not write over the file
    }
}

fn with<R>(f: impl FnOnce(&mut Store) -> R) -> R {
    let mut g = STORE.lock().unwrap_or_else(|e| e.into_inner());
    let s = g.get_or_insert_with(|| Store { map: HashMap::new(), stamp: None, checked: None, broken: false });
    refresh(s, false);
    f(s)
}

/// A change: under the shared mutex, from the file as it is now, then written back.
fn change(f: impl FnOnce(&mut Store) -> bool) {
    let lock = SharedLock::take();
    let mut g = STORE.lock().unwrap_or_else(|e| e.into_inner());
    let s = g.get_or_insert_with(|| Store { map: HashMap::new(), stamp: None, checked: None, broken: false });
    refresh(s, true);
    if s.broken || lock.is_none() {
        return; // better no change than tags lost in someone else's file
    }
    if f(s) {
        save(s);
        s.stamp = stamp();
    }
}

struct SharedLock(HANDLE);
impl SharedLock {
    fn take() -> Option<SharedLock> {
        unsafe {
            let h = CreateMutexW(None, false, w!("Local\\QuasarOS.FileTags")).ok()?;
            let r = WaitForSingleObject(h, 3000);
            if r == WAIT_OBJECT_0 || r == WAIT_ABANDONED {
                Some(SharedLock(h))
            } else {
                let _ = CloseHandle(h);
                None
            }
        }
    }
}
impl Drop for SharedLock {
    fn drop(&mut self) {
        unsafe {
            let _ = ReleaseMutex(self.0);
            let _ = CloseHandle(self.0);
        }
    }
}

fn save(s: &Store) {
    if let Some(p) = file() {
        let mut lines: Vec<String> = s.map.values().map(|(path, b)| format!("{} {}", b, path)).collect();
        lines.sort();
        let tmp = p.with_extension("txt.tmp");
        if std::fs::write(&tmp, lines.join("\n") + "\n").is_ok() {
            if std::fs::rename(&tmp, &p).is_err() {
                let _ = std::fs::remove_file(&tmp);
            }
        }
    }
}

/// The path as kept in the file: without a trailing backslash, except for a drive root ("C:\").
fn shown(p: &str) -> String {
    let t = p.trim_end_matches('\\');
    if t.len() == 2 && t.ends_with(':') {
        format!("{t}\\")
    } else {
        t.to_string()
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
    change(|s| {
        for p in paths {
            let k = key(p);
            let bits = s.map.get(&k).map(|v| v.1).unwrap_or(0);
            let nb = if on { bits | (1 << color) } else { bits & !(1 << color) };
            if nb == 0 {
                s.map.remove(&k);
            } else {
                s.map.insert(k, (shown(p), nb));
            }
        }
        true
    });
}

/// A file or folder got a new path (rename or move in Dateien): its tags, and those of
/// everything inside a moved folder, follow.
pub fn moved(old: &str, new: &str) {
    let ok = key(old);
    let prefix = format!("{}\\", ok);
    change(|s| {
        let hit: Vec<String> = s.map.keys().filter(|k| **k == ok || k.starts_with(&prefix)).cloned().collect();
        if hit.is_empty() {
            return false;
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
        true
    });
}

/// A copy (Dateien copied `from` to `to`) gets the same tags. Only the top item: copying a
/// folder does not copy the tags of everything inside.
pub fn copied(from: &str, to: &str) {
    change(|s| {
        let Some(bits) = s.map.get(&key(from)).map(|v| v.1) else { return false };
        let to = to.trim_end_matches('\\');
        s.map.insert(key(to), (to.to_string(), bits));
        true
    });
}

/// Every path with this colour (the paths may no longer exist).
pub fn tagged(color: usize) -> Vec<String> {
    if color >= COUNT {
        return Vec::new();
    }
    with(|s| s.map.values().filter(|(_, b)| b & (1 << color) != 0).map(|(p, _)| p.clone()).collect())
}

// ---- own names for the colours (file-tag-names.txt: "<index> <name>" per line) ----------
static NAMES: Mutex<Option<(Option<(u64, SystemTime)>, Instant, [String; COUNT])>> = Mutex::new(None);

fn names_file() -> Option<std::path::PathBuf> {
    #[cfg(test)]
    return Some(std::env::temp_dir().join(format!("quasar-tags-test-names-{}.txt", std::process::id())));
    #[cfg(not(test))]
    Some(crate::theme::quasar_settings_path()?.with_file_name("file-tag-names.txt"))
}

fn names_stamp() -> Option<(u64, SystemTime)> {
    let m = std::fs::metadata(names_file()?).ok()?;
    Some((m.len(), m.modified().ok()?))
}

fn read_names() -> [String; COUNT] {
    let mut out: [String; COUNT] = Default::default();
    if let Some(text) = names_file().and_then(|p| std::fs::read(p).ok()).and_then(|b| String::from_utf8(b).ok()) {
        for line in text.lines() {
            if let Some((i, n)) = line.split_once(' ') {
                if let Ok(i) = i.parse::<usize>() {
                    if i < COUNT {
                        out[i] = n.trim().chars().take(40).collect();
                    }
                }
            }
        }
    }
    out
}

/// The name the user gave a colour, if any (re-read when the file changes, at most every 0.7 s).
pub fn name(i: usize) -> Option<String> {
    let mut g = NAMES.lock().unwrap_or_else(|e| e.into_inner());
    let fresh = match g.as_ref() {
        Some((_, t, _)) => t.elapsed() < Duration::from_millis(700),
        None => false,
    };
    if !fresh {
        let st = names_stamp();
        let same = matches!(g.as_ref(), Some((old, _, _)) if *old == st && st.is_some());
        let names = if same { g.as_ref().map(|x| x.2.clone()).unwrap_or_default() } else { read_names() };
        *g = Some((st, Instant::now(), names));
    }
    g.as_ref().and_then(|x| x.2.get(i).cloned()).filter(|n| !n.is_empty())
}

/// Gives a colour a name; an empty name goes back to the colour's own name.
pub fn set_name(i: usize, new: &str) {
    if i >= COUNT {
        return;
    }
    let Some(p) = names_file() else { return };
    let _lock = SharedLock::take();
    let mut names = read_names();
    names[i] = new.trim().replace(['\r', '\n'], " ").chars().take(40).collect();
    let text: String = names.iter().enumerate().filter(|(_, n)| !n.is_empty()).map(|(k, n)| format!("{k} {n}\n")).collect();
    if text.is_empty() {
        let _ = std::fs::remove_file(&p);
    } else {
        let tmp = p.with_extension("tmp");
        if std::fs::write(&tmp, text.as_bytes()).is_ok() {
            let _ = std::fs::rename(&tmp, &p);
        }
    }
    *NAMES.lock().unwrap_or_else(|e| e.into_inner()) = None;
}

/// The tests that use the tag store run one at a time (one store per process).
#[cfg(test)]
pub(crate) static TEST_LOCK: Mutex<()> = Mutex::new(());

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn own_names() {
        let _one = TEST_LOCK.lock().unwrap_or_else(|e| e.into_inner());
        set_name(2, "  Arbeit  ");
        set_name(5, "Privat\nzwei");
        assert_eq!(name(2).as_deref(), Some("Arbeit"));
        assert_eq!(name(5).as_deref(), Some("Privat zwei"));
        assert_eq!(name(0), None);
        set_name(2, "");
        assert_eq!(name(2), None);
        set_name(5, "");
        assert!(!names_file().unwrap().exists());
    }

    #[test]
    fn set_get_move_and_keys() {
        let _one = TEST_LOCK.lock().unwrap_or_else(|e| e.into_inner());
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
        // another Dateien window (another process) wrote the file meanwhile: nothing is lost
        let f = file().unwrap();
        let mut text = std::fs::read_to_string(&f).unwrap();
        text.push_str("8 C:\\Other\\Fenster.txt\n");
        std::fs::write(&f, text).unwrap();
        set(&[r"C:\Mine.txt".to_string()], 1, true);
        assert_eq!(get(r"C:\Other\Fenster.txt"), 8);
        assert_eq!(get(r"C:\Mine.txt"), 2);
        assert_eq!(get(r"D:\Archiv\Docs\Plan.txt"), 0b1_0000);
        // a file that cannot be read is never overwritten
        std::fs::write(&f, [0xFFu8, 0xFE, 0x00, 0x41]).unwrap();
        set(&[r"C:\Neu.txt".to_string()], 3, true);
        assert_eq!(std::fs::read(&f).unwrap(), vec![0xFFu8, 0xFE, 0x00, 0x41]);
        let _ = std::fs::remove_file(f);
    }
}
