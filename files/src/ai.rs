// "Quasar Intelligence" for Dateien: summaries through the local Ollama server
// (http://127.0.0.1:11434/api/chat, streaming). Plain TcpStream + a tiny JSON reader, no crates.
use std::io::{Read, Write};
use std::net::{SocketAddr, TcpStream};
use std::sync::atomic::{AtomicBool, Ordering};
use std::sync::Arc;
use std::time::Duration;

pub const DEFAULT_MODEL: &str = "hf.co/Convergent-ch/Quasar-1.0";
const ADDR: &str = "127.0.0.1:11434";

/// AI features are on unless settings.ini says `ai=0`.
pub fn enabled() -> bool {
    crate::theme::quasar_setting("ai").map(|v| v != 0).unwrap_or(true)
}

pub fn model() -> String {
    crate::theme::quasar_setting_str("aiModel").filter(|m| !m.trim().is_empty()).unwrap_or_else(|| DEFAULT_MODEL.to_string())
}

// ---- Minimal JSON ------------------------------------------------------------------------

#[derive(Clone, Debug, PartialEq)]
pub enum Json {
    Null,
    Bool(bool),
    Num(f64),
    Str(String),
    Arr(Vec<Json>),
    Obj(Vec<(String, Json)>),
}

impl Json {
    pub fn get(&self, k: &str) -> Option<&Json> {
        match self {
            Json::Obj(v) => v.iter().find(|(kk, _)| kk == k).map(|(_, v)| v),
            _ => None,
        }
    }
    pub fn str(&self) -> Option<&str> {
        match self {
            Json::Str(s) => Some(s),
            _ => None,
        }
    }
    pub fn bool(&self) -> Option<bool> {
        match self {
            Json::Bool(b) => Some(*b),
            _ => None,
        }
    }
}

pub fn escape(s: &str) -> String {
    let mut o = String::with_capacity(s.len() + 2);
    o.push('"');
    for c in s.chars() {
        match c {
            '"' => o.push_str("\\\""),
            '\\' => o.push_str("\\\\"),
            '\n' => o.push_str("\\n"),
            '\r' => o.push_str("\\r"),
            '\t' => o.push_str("\\t"),
            c if (c as u32) < 0x20 => o.push_str(&format!("\\u{:04x}", c as u32)),
            c => o.push(c),
        }
    }
    o.push('"');
    o
}

pub fn parse(s: &str) -> Option<Json> {
    let b = s.as_bytes();
    let mut i = 0;
    let v = value(b, &mut i)?;
    skip_ws(b, &mut i);
    if i == b.len() {
        Some(v)
    } else {
        None
    }
}

fn skip_ws(b: &[u8], i: &mut usize) {
    while *i < b.len() && matches!(b[*i], b' ' | b'\t' | b'\n' | b'\r') {
        *i += 1;
    }
}

fn value(b: &[u8], i: &mut usize) -> Option<Json> {
    skip_ws(b, i);
    match *b.get(*i)? {
        b'{' => {
            *i += 1;
            let mut v = Vec::new();
            skip_ws(b, i);
            if b.get(*i) == Some(&b'}') {
                *i += 1;
                return Some(Json::Obj(v));
            }
            loop {
                skip_ws(b, i);
                let k = string(b, i)?;
                skip_ws(b, i);
                if b.get(*i) != Some(&b':') {
                    return None;
                }
                *i += 1;
                let x = value(b, i)?;
                v.push((k, x));
                skip_ws(b, i);
                match b.get(*i)? {
                    b',' => *i += 1,
                    b'}' => {
                        *i += 1;
                        return Some(Json::Obj(v));
                    }
                    _ => return None,
                }
            }
        }
        b'[' => {
            *i += 1;
            let mut v = Vec::new();
            skip_ws(b, i);
            if b.get(*i) == Some(&b']') {
                *i += 1;
                return Some(Json::Arr(v));
            }
            loop {
                v.push(value(b, i)?);
                skip_ws(b, i);
                match b.get(*i)? {
                    b',' => *i += 1,
                    b']' => {
                        *i += 1;
                        return Some(Json::Arr(v));
                    }
                    _ => return None,
                }
            }
        }
        b'"' => string(b, i).map(Json::Str),
        b't' if b[*i..].starts_with(b"true") => {
            *i += 4;
            Some(Json::Bool(true))
        }
        b'f' if b[*i..].starts_with(b"false") => {
            *i += 5;
            Some(Json::Bool(false))
        }
        b'n' if b[*i..].starts_with(b"null") => {
            *i += 4;
            Some(Json::Null)
        }
        _ => {
            let st = *i;
            while *i < b.len() && matches!(b[*i], b'-' | b'+' | b'.' | b'e' | b'E' | b'0'..=b'9') {
                *i += 1;
            }
            std::str::from_utf8(&b[st..*i]).ok()?.parse().ok().map(Json::Num)
        }
    }
}

fn string(b: &[u8], i: &mut usize) -> Option<String> {
    if b.get(*i) != Some(&b'"') {
        return None;
    }
    *i += 1;
    let mut out: Vec<u8> = Vec::new();
    loop {
        let c = *b.get(*i)?;
        *i += 1;
        match c {
            b'"' => return String::from_utf8(out).ok(),
            b'\\' => {
                let e = *b.get(*i)?;
                *i += 1;
                match e {
                    b'n' => out.push(b'\n'),
                    b't' => out.push(b'\t'),
                    b'r' => out.push(b'\r'),
                    b'b' => out.push(8),
                    b'f' => out.push(12),
                    b'u' => {
                        let hex = |i: &mut usize| -> Option<u32> {
                            let h = std::str::from_utf8(b.get(*i..*i + 4)?).ok()?;
                            *i += 4;
                            u32::from_str_radix(h, 16).ok()
                        };
                        let mut cp = hex(i)?;
                        if (0xD800..0xDC00).contains(&cp) && b.get(*i) == Some(&b'\\') && b.get(*i + 1) == Some(&b'u') {
                            *i += 2;
                            let lo = hex(i)?;
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (lo.wrapping_sub(0xDC00) & 0x3FF);
                        }
                        let ch = char::from_u32(cp).unwrap_or('\u{FFFD}');
                        let mut buf = [0u8; 4];
                        out.extend_from_slice(ch.encode_utf8(&mut buf).as_bytes());
                    }
                    other => out.push(other),
                }
            }
            c => out.push(c),
        }
    }
}

// ---- Thinking ------------------------------------------------------------------------------

/// Removes `<think>...</think>` blocks; an unfinished block hides everything after it.
pub fn strip_think(s: &str) -> String {
    let mut out = String::new();
    let mut rest = s;
    loop {
        match rest.find("<think>") {
            Some(a) => {
                out.push_str(&rest[..a]);
                match rest[a..].find("</think>") {
                    Some(b) => rest = &rest[a + b + "</think>".len()..],
                    None => break,
                }
            }
            None => {
                out.push_str(rest);
                break;
            }
        }
    }
    out.trim_start().to_string()
}

// ---- HTTP ------------------------------------------------------------------------------------

fn connect(timeout: Duration) -> std::io::Result<TcpStream> {
    let addr: SocketAddr = ADDR.parse().unwrap();
    let s = TcpStream::connect_timeout(&addr, timeout)?;
    let _ = s.set_nodelay(true);
    Ok(s)
}

/// Is the Ollama server up? (short timeout, run off the UI thread)
pub fn available() -> bool {
    let Ok(mut s) = connect(Duration::from_millis(600)) else { return false };
    let _ = s.set_read_timeout(Some(Duration::from_millis(1500)));
    if s.write_all(b"GET /api/version HTTP/1.1\r\nHost: 127.0.0.1\r\nConnection: close\r\n\r\n").is_err() {
        return false;
    }
    let mut buf = [0u8; 64];
    match s.read(&mut buf) {
        Ok(n) => std::str::from_utf8(&buf[..n]).map(|t| t.starts_with("HTTP/1.1 200") || t.starts_with("HTTP/1.0 200")).unwrap_or(false),
        Err(_) => false,
    }
}

/// Streaming body reader: undoes chunked transfer encoding and splits NDJSON lines.
struct Body {
    chunked: bool,
    pending: Vec<u8>,
    chunk_left: usize,
    line: Vec<u8>,
}

impl Body {
    /// Feeds raw body bytes, returns complete lines.
    fn feed(&mut self, data: &[u8]) -> Vec<String> {
        let mut out = Vec::new();
        if !self.chunked {
            self.push_payload(data, &mut out);
            return out;
        }
        self.pending.extend_from_slice(data);
        loop {
            if self.chunk_left > 0 && self.chunk_left != usize::MAX {
                let n = self.chunk_left.min(self.pending.len());
                if n == 0 {
                    break;
                }
                let part: Vec<u8> = self.pending.drain(..n).collect();
                self.chunk_left -= n;
                self.push_payload(&part, &mut out);
                if self.chunk_left == 0 {
                    // the CRLF after the chunk data
                    self.chunk_left = usize::MAX;
                }
                continue;
            }
            if self.chunk_left == usize::MAX {
                if self.pending.len() < 2 {
                    break;
                }
                self.pending.drain(..2);
                self.chunk_left = 0;
                continue;
            }
            // size line
            let Some(p) = self.pending.windows(2).position(|w| w == b"\r\n") else { break };
            let line: Vec<u8> = self.pending.drain(..p + 2).collect();
            let txt = String::from_utf8_lossy(&line[..p]);
            let size = usize::from_str_radix(txt.split(';').next().unwrap_or("0").trim(), 16).unwrap_or(0);
            if size == 0 {
                break;
            }
            self.chunk_left = size;
        }
        out
    }

    fn push_payload(&mut self, data: &[u8], out: &mut Vec<String>) {
        for &c in data {
            if c == b'\n' {
                let l = String::from_utf8_lossy(&self.line).trim().to_string();
                if !l.is_empty() {
                    out.push(l);
                }
                self.line.clear();
            } else {
                self.line.push(c);
            }
        }
    }

    fn finish(&mut self) -> Option<String> {
        let l = String::from_utf8_lossy(&self.line).trim().to_string();
        self.line.clear();
        if l.is_empty() {
            None
        } else {
            Some(l)
        }
    }
}

pub enum Event {
    /// The visible summary so far (thinking removed).
    Text(String),
    Done,
    Error(String),
    /// The model is not installed (name).
    NoModel(String),
    Offline,
}

pub const SYSTEM_PROMPT: &str = "You summarize files for a file manager's preview. Write a short, clear summary (3 to 6 sentences or a few bullet points) of what the file contains and what it is for. Always answer in the same language the file is written in. For source code, say what the code does. Do not add an introduction like \"Here is a summary\".";

/// Builds the /api/chat request body.
pub fn request_body(model: &str, name: &str, text: &str, cpu_only: bool) -> String {
    let user = format!("File name: {name}\n\n{text}");
    let opts = if cpu_only { ",\"options\":{\"num_gpu\":0,\"temperature\":0.3},\"keep_alive\":0" } else { ",\"options\":{\"temperature\":0.3}" };
    format!(
        "{{\"model\":{},\"stream\":true,\"think\":false,\"messages\":[{{\"role\":\"system\",\"content\":{}}},{{\"role\":\"user\",\"content\":{}}}]{opts}}}",
        escape(model),
        escape(SYSTEM_PROMPT),
        escape(&user)
    )
}

/// First ~8000 characters of a text (on a character boundary).
pub fn excerpt(text: &str, max_chars: usize) -> &str {
    match text.char_indices().nth(max_chars) {
        Some((i, _)) => &text[..i],
        None => text,
    }
}

/// Streams a summary. `emit` gets the events; returns when done, failed or stopped.
pub fn summarize(model: &str, name: &str, text: &str, stop: Arc<AtomicBool>, mut emit: impl FnMut(Event)) {
    let cpu_only = std::env::var_os("QF_OLLAMA_CPU").is_some();
    let body = request_body(model, name, excerpt(text, 8000), cpu_only);
    let mut s = match connect(Duration::from_millis(800)) {
        Ok(s) => s,
        Err(_) => {
            emit(Event::Offline);
            return;
        }
    };
    let _ = s.set_read_timeout(Some(Duration::from_millis(250)));
    let req = format!("POST /api/chat HTTP/1.1\r\nHost: 127.0.0.1\r\nContent-Type: application/json\r\nContent-Length: {}\r\nConnection: close\r\n\r\n", body.len());
    if s.write_all(req.as_bytes()).and_then(|_| s.write_all(body.as_bytes())).is_err() {
        emit(Event::Offline);
        return;
    }
    let mut head = Vec::new();
    let mut parser: Option<Body> = None;
    let mut status = 0u32;
    let mut full = String::new();
    let mut last_sent = String::new();
    let mut buf = vec![0u8; 16384];
    let started = std::time::Instant::now();
    let mut error_body = String::new();
    loop {
        if stop.load(Ordering::Relaxed) {
            let _ = s.shutdown(std::net::Shutdown::Both);
            return;
        }
        let n = match s.read(&mut buf) {
            Ok(0) => break,
            Ok(n) => n,
            Err(e) if matches!(e.kind(), std::io::ErrorKind::WouldBlock | std::io::ErrorKind::TimedOut) => {
                // loading a model can take a while; give up after 3 minutes without an answer
                if started.elapsed().as_secs() > 180 && full.is_empty() {
                    emit(Event::Error("timeout".into()));
                    return;
                }
                continue;
            }
            Err(e) => {
                emit(Event::Error(e.to_string()));
                return;
            }
        };
        let owned: Vec<u8>;
        let data: &[u8] = if parser.is_none() {
            head.extend_from_slice(&buf[..n]);
            let Some(p) = head.windows(4).position(|w| w == b"\r\n\r\n") else { continue };
            let h = String::from_utf8_lossy(&head[..p]).to_string();
            status = h.split_whitespace().nth(1).and_then(|c| c.parse().ok()).unwrap_or(0);
            let chunked = h.lines().any(|l| {
                let l = l.to_ascii_lowercase();
                l.starts_with("transfer-encoding:") && l.contains("chunked")
            });
            parser = Some(Body { chunked, pending: Vec::new(), chunk_left: 0, line: Vec::new() });
            owned = head[p + 4..].to_vec();
            head.clear();
            &owned
        } else {
            &buf[..n]
        };
        let lines = parser.as_mut().unwrap().feed(data);
        for l in lines {
            if status != 200 {
                error_body.push_str(&l);
                continue;
            }
            let Some(j) = parse(&l) else { continue };
            if let Some(e) = j.get("error").and_then(|e| e.str()) {
                emit(Event::Error(e.to_string()));
                return;
            }
            if let Some(c) = j.get("message").and_then(|m| m.get("content")).and_then(|c| c.str()) {
                full.push_str(c);
                let vis = strip_think(&full);
                if vis != last_sent {
                    last_sent = vis.clone();
                    emit(Event::Text(vis));
                }
            }
            if j.get("done").and_then(|d| d.bool()) == Some(true) {
                emit(Event::Done);
                return;
            }
        }
    }
    if let Some(p) = parser.as_mut() {
        if let Some(l) = p.finish() {
            error_body.push_str(&l);
        }
    }
    if status != 200 {
        let msg = parse(&error_body).and_then(|j| j.get("error").and_then(|e| e.str()).map(|s| s.to_string())).unwrap_or_else(|| format!("HTTP {status}"));
        if status == 404 || msg.contains("not found") {
            emit(Event::NoModel(model.to_string()));
        } else {
            emit(Event::Error(msg));
        }
        return;
    }
    emit(Event::Done);
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn json_roundtrip() {
        let j = parse(r#"{"model":"x","message":{"role":"assistant","content":"Hallo \"Welt\"\n\u00e4\ud83d\ude00"},"done":false,"n":[1,2.5,-3e2]}"#).unwrap();
        assert_eq!(j.get("message").unwrap().get("content").unwrap().str().unwrap(), "Hallo \"Welt\"\nä😀");
        assert_eq!(j.get("done").unwrap().bool(), Some(false));
        assert_eq!(parse(&escape("a\"b\\c\nd\u{1}")).unwrap(), Json::Str("a\"b\\c\nd\u{1}".into()));
        assert!(parse("{\"a\":}").is_none());
    }

    #[test]
    fn think_blocks_are_removed() {
        assert_eq!(strip_think("<think>plan</think>\n\nThe file is a list."), "The file is a list.");
        assert_eq!(strip_think("A <think>x</think>B"), "A B");
        assert_eq!(strip_think("<think>still thinking"), "");
        assert_eq!(strip_think("no think"), "no think");
    }

    #[test]
    fn chunked_ndjson_is_split_across_reads() {
        let mut b = Body { chunked: true, pending: Vec::new(), chunk_left: 0, line: Vec::new() };
        let raw = b"e\r\n{\"a\":1}\n{\"b\":2\r\n3\r\n}\n\n\r\n0\r\n\r\n";
        let mut lines = Vec::new();
        for c in raw.chunks(3) {
            lines.extend(b.feed(c));
        }
        assert_eq!(lines, vec!["{\"a\":1}".to_string(), "{\"b\":2}".to_string()]);
    }

    #[test]
    fn excerpt_cuts_on_chars() {
        let t = "äöü".repeat(5000);
        assert_eq!(excerpt(&t, 8000).chars().count(), 8000);
        assert_eq!(excerpt("abc", 8000), "abc");
    }

    #[test]
    fn request_has_think_false_and_stream() {
        let b = request_body("m", "a.txt", "x", false);
        let j = parse(&b).unwrap();
        assert_eq!(j.get("think").unwrap().bool(), Some(false));
        assert_eq!(j.get("stream").unwrap().bool(), Some(true));
    }

    /// Live test against the local Ollama server (CPU only, model unloaded afterwards so a
    /// running game keeps its GPU). Skipped when Ollama is not running.
    #[test]
    #[ignore]
    fn live_summary_from_ollama() {
        std::env::set_var("QF_OLLAMA_CPU", "1");
        if !available() {
            eprintln!("ollama not running: skipped");
            return;
        }
        let model = std::env::var("QF_TEST_MODEL").unwrap_or_else(|_| DEFAULT_MODEL.to_string());
        let text = "Einkaufsliste für Samstag: Milch, Brot, zwei Kilo Äpfel, Kaffee. Danach das Fahrrad zur Werkstatt bringen und um 18 Uhr Oma anrufen.";
        let mut out = String::new();
        let mut done = false;
        let mut err = None;
        summarize(&model, "liste.txt", text, Arc::new(AtomicBool::new(false)), |e| match e {
            Event::Text(t) => out = t,
            Event::Done => done = true,
            Event::Error(e) => err = Some(e),
            Event::NoModel(m) => err = Some(format!("no model {m}")),
            Event::Offline => err = Some("offline".into()),
        });
        eprintln!("summary: {out}");
        assert!(err.is_none(), "{err:?}");
        assert!(done);
        assert!(!out.trim().is_empty());
        assert!(!out.contains("<think>"));
    }

    #[test]
    #[ignore]
    fn live_available() {
        assert!(available());
    }

    #[test]
    #[ignore]
    fn live_missing_model_is_reported() {
        if !available() {
            return;
        }
        let mut got = None;
        summarize("no-such-model-qf-test", "a.txt", "hello", Arc::new(AtomicBool::new(false)), |e| {
            if let Event::NoModel(m) = e {
                got = Some(m)
            }
        });
        assert_eq!(got.as_deref(), Some("no-such-model-qf-test"));
    }
}
