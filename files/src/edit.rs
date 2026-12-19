// Single-line text input (path bar, search, rename). Indices are UTF-16 units so they match
// DirectWrite hit testing.
use windows::Win32::UI::Input::KeyboardAndMouse::*;

#[derive(Clone, Default)]
pub struct TextEdit {
    pub text: Vec<u16>,
    pub caret: usize,
    pub anchor: usize,
}

impl TextEdit {
    pub fn new(s: &str) -> TextEdit {
        let text: Vec<u16> = s.encode_utf16().collect();
        let n = text.len();
        TextEdit { text, caret: n, anchor: 0 }
    }

    pub fn string(&self) -> String {
        String::from_utf16_lossy(&self.text)
    }

    pub fn set(&mut self, s: &str) {
        self.text = s.encode_utf16().collect();
        self.caret = self.text.len();
        self.anchor = self.caret;
    }

    pub fn sel(&self) -> (usize, usize) {
        (self.caret.min(self.anchor), self.caret.max(self.anchor))
    }

    pub fn has_sel(&self) -> bool {
        self.caret != self.anchor
    }

    /// Selects the name without its extension (rename like the Finder).
    pub fn select_stem(&mut self) {
        let s = self.string();
        let stem = match s.rfind('.') {
            Some(i) if i > 0 => s[..i].encode_utf16().count(),
            _ => self.text.len(),
        };
        self.anchor = 0;
        self.caret = stem;
    }

    pub fn select_all(&mut self) {
        self.anchor = 0;
        self.caret = self.text.len();
    }

    fn delete_sel(&mut self) -> bool {
        let (a, b) = self.sel();
        if a == b {
            return false;
        }
        self.text.drain(a..b);
        self.caret = a;
        self.anchor = a;
        true
    }

    pub fn insert(&mut self, s: &str) {
        self.delete_sel();
        let ins: Vec<u16> = s.encode_utf16().filter(|&c| c != 13 && c != 10).collect();
        let n = ins.len();
        self.text.splice(self.caret..self.caret, ins);
        self.caret += n;
        self.anchor = self.caret;
    }

    pub fn char(&mut self, c: u16) -> bool {
        if c < 32 || c == 127 {
            return false;
        }
        self.delete_sel();
        self.text.insert(self.caret, c);
        self.caret += 1;
        self.anchor = self.caret;
        true
    }

    fn word_left(&self, mut i: usize) -> usize {
        while i > 0 && self.text[i - 1] == b' ' as u16 {
            i -= 1;
        }
        while i > 0 && self.text[i - 1] != b' ' as u16 {
            i -= 1;
        }
        i
    }

    fn word_right(&self, mut i: usize) -> usize {
        let n = self.text.len();
        while i < n && self.text[i] != b' ' as u16 {
            i += 1;
        }
        while i < n && self.text[i] == b' ' as u16 {
            i += 1;
        }
        i
    }

    /// Returns true if handled. Clipboard keys are handled by the caller (needs the window).
    pub fn key(&mut self, vk: VIRTUAL_KEY, ctrl: bool, shift: bool) -> bool {
        let n = self.text.len();
        let mv = |e: &mut TextEdit, to: usize| {
            e.caret = to;
            if !shift {
                e.anchor = to;
            }
        };
        match vk {
            VK_LEFT => {
                let to = if !shift && self.has_sel() { self.sel().0 } else if ctrl { self.word_left(self.caret) } else { self.caret.saturating_sub(1) };
                mv(self, to);
            }
            VK_RIGHT => {
                let to = if !shift && self.has_sel() { self.sel().1 } else if ctrl { self.word_right(self.caret) } else { (self.caret + 1).min(n) };
                mv(self, to);
            }
            VK_HOME => mv(self, 0),
            VK_END => mv(self, n),
            VK_BACK => {
                if !self.delete_sel() && self.caret > 0 {
                    let from = if ctrl { self.word_left(self.caret) } else { self.caret - 1 };
                    self.text.drain(from..self.caret);
                    self.caret = from;
                    self.anchor = from;
                }
            }
            VK_DELETE => {
                if !self.delete_sel() && self.caret < n {
                    let to = if ctrl { self.word_right(self.caret) } else { self.caret + 1 };
                    self.text.drain(self.caret..to);
                }
            }
            _ => {
                if ctrl && vk == VIRTUAL_KEY(b'A' as u16) {
                    self.select_all();
                    return true;
                }
                return false;
            }
        }
        true
    }

    pub fn selected_text(&self) -> String {
        let (a, b) = self.sel();
        String::from_utf16_lossy(&self.text[a..b])
    }

    pub fn cut(&mut self) -> String {
        let s = self.selected_text();
        self.delete_sel();
        s
    }
}
