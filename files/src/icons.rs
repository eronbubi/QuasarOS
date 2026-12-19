// macOS-style icons drawn with vectors (own artwork, no Apple assets): blue folders with a tab,
// white document pages with a folded corner and a coloured type label, drives, app plates.
// Shell icons and image thumbnails are loaded on background threads and cached.
use crate::gfx::*;
use crate::theme::*;
use std::collections::{HashMap, HashSet};
use std::sync::mpsc::{channel, Receiver, Sender};
use std::sync::{Arc, Mutex};
use windows::core::*;
use windows::Win32::Foundation::*;
use windows::Win32::Graphics::Direct2D::ID2D1Bitmap;
use windows::Win32::Graphics::Gdi::*;
use windows::Win32::System::Com::*;
use windows::Win32::UI::Shell::*;
use windows::Win32::UI::WindowsAndMessaging::PostMessageW;

#[derive(Clone, Copy, PartialEq, Debug)]
pub enum Glyph {
    None,
    Desktop,
    Downloads,
    Documents,
    Pictures,
    Music,
    Videos,
    Home,
    Apps,
}

// ---- Folder ------------------------------------------------------------------------
pub fn folder(g: &Gfx, r: Rect, glyph: Glyph) {
    let s = (r.right - r.left).min(r.bottom - r.top);
    let x = r.left + ((r.right - r.left) - s) / 2.0;
    let y = r.top + ((r.bottom - r.top) - s) / 2.0;
    let p = |fx: f32, fy: f32| (x + fx * s, y + fy * s);
    let rad = (s * 0.07).max(1.0);
    let back = hex(0x4FA3EC, 1.0);
    let front = hex(0x70BCF7, 1.0);
    // back panel with the tab
    let (l, t) = p(0.06, 0.16);
    let (rr, b) = p(0.94, 0.86);
    let (tab_r, _) = p(0.42, 0.0);
    let tab_drop = s * 0.07;
    if let Some(geo) = g.path(|k| unsafe {
        k.BeginFigure(pt(l, t + rad), windows::Win32::Graphics::Direct2D::Common::D2D1_FIGURE_BEGIN_FILLED);
        arc(k, l + rad, t, rad);
        k.AddLine(pt(tab_r - rad * 0.6, t));
        k.AddLine(pt(tab_r + tab_drop * 0.8, t + tab_drop));
        k.AddLine(pt(rr - rad, t + tab_drop));
        arc(k, rr, t + tab_drop + rad, rad);
        k.AddLine(pt(rr, b - rad));
        arc(k, rr - rad, b, rad);
        k.AddLine(pt(l + rad, b));
        arc(k, l, b - rad, rad);
        k.EndFigure(windows::Win32::Graphics::Direct2D::Common::D2D1_FIGURE_END_CLOSED);
    }) {
        if s >= 24.0 {
            g.translate(0.0, s * 0.012);
            g.fill_geom(&geo, rgba(0.0, 0.0, 0.0, 0.10));
            g.reset_transform();
        }
        g.fill_geom(&geo, back);
    }
    // front panel
    let (fl, ft) = p(0.06, 0.29);
    g.fill_rr(ltrb(fl, ft, rr, b), rad, front);
    if s >= 24.0 {
        g.line(fl + rad, ft + 0.5, rr - rad, ft + 0.5, rgba(1.0, 1.0, 1.0, 0.45), (s * 0.012).max(1.0));
    }
    // embossed symbol on the front
    if glyph != Glyph::None && s >= 28.0 {
        let cx = x + s * 0.5;
        let cy = y + s * 0.585;
        symbol(g, glyph, cx, cy, s * 0.30, hex(0x3A8BD8, 0.95), (s * 0.035).max(1.2));
    }
}

/// Small outline symbols (sidebar, folder fronts).
pub fn symbol(g: &Gfx, glyph: Glyph, cx: f32, cy: f32, sz: f32, c: Color, w: f32) {
    let h = sz / 2.0;
    match glyph {
        Glyph::Desktop => {
            g.stroke_rr(ltrb(cx - h, cy - h * 0.75, cx + h, cy + h * 0.45), sz * 0.08, c, w);
            g.line(cx, cy + h * 0.45, cx, cy + h * 0.8, c, w);
            g.line(cx - h * 0.45, cy + h * 0.8, cx + h * 0.45, cy + h * 0.8, c, w);
        }
        Glyph::Downloads => {
            g.stroke_circle(cx, cy, h * 0.95, c, w);
            g.line(cx, cy - h * 0.5, cx, cy + h * 0.45, c, w);
            g.line(cx - h * 0.38, cy + h * 0.08, cx, cy + h * 0.47, c, w);
            g.line(cx + h * 0.38, cy + h * 0.08, cx, cy + h * 0.47, c, w);
        }
        Glyph::Documents => {
            let r = ltrb(cx - h * 0.7, cy - h, cx + h * 0.7, cy + h);
            g.stroke_rr(r, sz * 0.08, c, w);
            for i in 0..3 {
                let yy = cy - h * 0.4 + i as f32 * h * 0.4;
                g.line(cx - h * 0.38, yy, cx + h * 0.38, yy, c, w * 0.9);
            }
        }
        Glyph::Pictures => {
            g.stroke_rr(ltrb(cx - h, cy - h * 0.75, cx + h, cy + h * 0.75), sz * 0.1, c, w);
            if let Some(geo) = g.path(|k| unsafe {
                k.BeginFigure(pt(cx - h * 0.75, cy + h * 0.55), windows::Win32::Graphics::Direct2D::Common::D2D1_FIGURE_BEGIN_FILLED);
                k.AddLine(pt(cx - h * 0.2, cy - h * 0.05));
                k.AddLine(pt(cx + h * 0.15, cy + h * 0.3));
                k.AddLine(pt(cx + h * 0.4, cy + h * 0.1));
                k.AddLine(pt(cx + h * 0.75, cy + h * 0.55));
                k.EndFigure(windows::Win32::Graphics::Direct2D::Common::D2D1_FIGURE_END_CLOSED);
            }) {
                g.fill_geom(&geo, c);
            }
            g.fill_circle(cx + h * 0.4, cy - h * 0.35, h * 0.14, c);
        }
        Glyph::Music => {
            g.fill_circle(cx - h * 0.45, cy + h * 0.55, h * 0.28, c);
            g.fill_circle(cx + h * 0.55, cy + h * 0.4, h * 0.28, c);
            g.line(cx - h * 0.2, cy + h * 0.55, cx - h * 0.2, cy - h * 0.75, c, w);
            g.line(cx + h * 0.8, cy + h * 0.4, cx + h * 0.8, cy - h * 0.9, c, w);
            g.line(cx - h * 0.2, cy - h * 0.75, cx + h * 0.8, cy - h * 0.9, c, w * 1.6);
        }
        Glyph::Videos => {
            g.stroke_rr(ltrb(cx - h, cy - h * 0.7, cx + h, cy + h * 0.7), sz * 0.1, c, w);
            if let Some(geo) = g.path(|k| unsafe {
                k.BeginFigure(pt(cx - h * 0.25, cy - h * 0.35), windows::Win32::Graphics::Direct2D::Common::D2D1_FIGURE_BEGIN_FILLED);
                k.AddLine(pt(cx + h * 0.4, cy));
                k.AddLine(pt(cx - h * 0.25, cy + h * 0.35));
                k.EndFigure(windows::Win32::Graphics::Direct2D::Common::D2D1_FIGURE_END_CLOSED);
            }) {
                g.fill_geom(&geo, c);
            }
        }
        Glyph::Home => {
            if let Some(geo) = g.path(|k| unsafe {
                k.BeginFigure(pt(cx - h * 0.85, cy - h * 0.05), windows::Win32::Graphics::Direct2D::Common::D2D1_FIGURE_BEGIN_HOLLOW);
                k.AddLine(pt(cx, cy - h * 0.85));
                k.AddLine(pt(cx + h * 0.85, cy - h * 0.05));
                k.EndFigure(windows::Win32::Graphics::Direct2D::Common::D2D1_FIGURE_END_OPEN);
            }) {
                g.stroke_geom(&geo, c, w);
            }
            g.stroke_rr(ltrb(cx - h * 0.6, cy - h * 0.25, cx + h * 0.6, cy + h * 0.85), sz * 0.04, c, w);
            g.line(cx, cy + h * 0.85, cx, cy + h * 0.35, c, w * 1.4);
        }
        Glyph::Apps => {
            for i in 0..2 {
                for j in 0..2 {
                    let x0 = cx - h * 0.85 + i as f32 * h * 0.95;
                    let y0 = cy - h * 0.85 + j as f32 * h * 0.95;
                    g.stroke_rr(rect(x0, y0, h * 0.75, h * 0.75), h * 0.2, c, w);
                }
            }
        }
        Glyph::None => {}
    }
}

// ---- Documents -----------------------------------------------------------------------
pub struct Category {
    pub label: String,
    pub color: u32,
    pub image: bool,
    pub app: bool,
}

pub fn category(ext: &str) -> Category {
    let e = ext.to_lowercase();
    let (color, image, app) = match e.as_str() {
        "pdf" => (0xE5413A, false, false),
        "doc" | "docx" | "rtf" | "odt" | "pages" => (0x2B5797, false, false),
        "xls" | "xlsx" | "csv" | "ods" | "numbers" => (0x1E7145, false, false),
        "ppt" | "pptx" | "odp" | "key" => (0xC43E1C, false, false),
        "zip" | "rar" | "7z" | "tar" | "gz" | "bz2" | "xz" | "cab" | "iso" => (0x8E8E93, false, false),
        "mp3" | "wav" | "flac" | "m4a" | "aac" | "ogg" | "wma" | "mid" | "opus" => (0xFF2D55, false, false),
        "mp4" | "mov" | "mkv" | "avi" | "webm" | "wmv" | "m4v" => (0xAF52DE, false, false),
        "png" | "jpg" | "jpeg" | "gif" | "bmp" | "webp" | "heic" | "tif" | "tiff" | "ico" | "svg" => (0x34AADC, true, false),
        "rs" | "py" | "js" | "ts" | "tsx" | "jsx" | "c" | "cpp" | "h" | "hpp" | "cs" | "java" | "go" | "html" | "css" | "json" | "xml"
        | "yml" | "yaml" | "toml" | "ps1" | "bat" | "cmd" | "sh" | "lua" | "kt" | "swift" | "sql" => (0x5856D6, false, false),
        "exe" | "msi" | "lnk" | "url" | "appref-ms" | "msix" | "appx" => (0x8E8E93, false, true),
        _ => (0x8E8E93, false, false),
    };
    // At most five characters (not bytes: extensions can contain any Unicode character).
    let label: String = e.to_uppercase().chars().take(5).collect();
    Category { label, color, image, app }
}

/// White page with folded corner; optional app icon in the middle and a type label at the bottom.
pub fn document(g: &Gfx, r: Rect, cat: &Category, inner: Option<&ID2D1Bitmap>) {
    let s = (r.right - r.left).min(r.bottom - r.top);
    let x = r.left + ((r.right - r.left) - s) / 2.0;
    let y = r.top + ((r.bottom - r.top) - s) / 2.0;
    let (x0, y0, x1, y1) = (x + s * 0.17, y + s * 0.05, x + s * 0.83, y + s * 0.95);
    let fold = s * 0.2;
    let rad = (s * 0.04).max(1.0);
    let page = g.path(|k| unsafe {
        k.BeginFigure(pt(x0 + rad, y0), windows::Win32::Graphics::Direct2D::Common::D2D1_FIGURE_BEGIN_FILLED);
        k.AddLine(pt(x1 - fold, y0));
        k.AddLine(pt(x1, y0 + fold));
        k.AddLine(pt(x1, y1 - rad));
        arc(k, x1 - rad, y1, rad);
        k.AddLine(pt(x0 + rad, y1));
        arc(k, x0, y1 - rad, rad);
        k.AddLine(pt(x0, y0 + rad));
        arc(k, x0 + rad, y0, rad);
        k.EndFigure(windows::Win32::Graphics::Direct2D::Common::D2D1_FIGURE_END_CLOSED);
    });
    if let Some(geo) = &page {
        if s >= 24.0 {
            g.translate(0.0, s * 0.012);
            g.fill_geom(geo, rgba(0.0, 0.0, 0.0, 0.08));
            g.reset_transform();
        }
        g.fill_geom(geo, hex(0xFFFFFF, 1.0));
        g.stroke_geom(geo, hex(0xC7C7CC, 1.0), (s * 0.012).max(1.0));
    }
    if let Some(f) = g.path(|k| unsafe {
        k.BeginFigure(pt(x1 - fold, y0), windows::Win32::Graphics::Direct2D::Common::D2D1_FIGURE_BEGIN_FILLED);
        k.AddLine(pt(x1 - fold, y0 + fold - rad));
        arc(k, x1 - fold + rad, y0 + fold, rad);
        k.AddLine(pt(x1, y0 + fold));
        k.EndFigure(windows::Win32::Graphics::Direct2D::Common::D2D1_FIGURE_END_CLOSED);
    }) {
        g.fill_geom(&f, hex(0xE8E8ED, 1.0));
        g.stroke_geom(&f, hex(0xC7C7CC, 1.0), (s * 0.012).max(1.0));
    }
    if let Some(b) = inner {
        let isz = s * 0.36;
        g.draw_bitmap(b, rect(x + s * 0.5 - isz / 2.0, y + s * 0.42 - isz / 2.0, isz, isz), 1.0);
    } else if s >= 28.0 {
        // a few text lines
        for i in 0..4 {
            let yy = y0 + s * (0.30 + i as f32 * 0.08);
            let w = if i == 3 { 0.24 } else { 0.42 };
            g.line(x + s * 0.29, yy, x + s * (0.29 + w), yy, hex(0xD1D1D6, 1.0), (s * 0.025).max(1.0));
        }
    }
    if s >= 28.0 && !cat.label.is_empty() {
        let size = (s * 0.13).max(8.0);
        g.text(&cat.label, ltrb(x0, y1 - s * 0.24, x1, y1 - s * 0.05), size, Weight::Bold, hex(cat.color, 1.0), Align::Center);
    }
}

/// App icon on a light macOS plate.
pub fn app_plate(g: &Gfx, r: Rect, b: Option<&ID2D1Bitmap>, dark: bool) {
    let s = (r.right - r.left).min(r.bottom - r.top);
    let x = r.left + ((r.right - r.left) - s) / 2.0;
    let y = r.top + ((r.bottom - r.top) - s) / 2.0;
    if s < 26.0 {
        if let Some(b) = b {
            g.draw_bitmap(b, rect(x, y, s, s), 1.0);
        }
        return;
    }
    let body = s * 0.84;
    let bx = x + (s - body) / 2.0;
    let by = y + (s - body) / 2.0;
    let rad = body * 0.225;
    g.fill_rr(rect(bx, by + body * 0.02, body, body), rad, rgba(0.0, 0.0, 0.0, 0.14));
    g.fill_rr(rect(bx, by, body, body), rad, if dark { hex(0x3A3A3C, 1.0) } else { hex(0xF5F5F7, 1.0) });
    g.stroke_rr(rect(bx, by, body, body), rad, if dark { rgba(1.0, 1.0, 1.0, 0.1) } else { rgba(0.0, 0.0, 0.0, 0.08) }, 1.0);
    if let Some(b) = b {
        let isz = body * 0.64;
        g.draw_bitmap(b, rect(bx + (body - isz) / 2.0, by + (body - isz) / 2.0, isz, isz), 1.0);
    }
}

/// Picture thumbnail with a white border like the Finder.
pub fn thumbnail(g: &Gfx, r: Rect, b: &ID2D1Bitmap) {
    let size = unsafe { b.GetSize() };
    let s = (r.right - r.left).min(r.bottom - r.top);
    let k = (s / size.width.max(size.height)).min(1.0e6);
    let (w, h) = (size.width * k, size.height * k);
    let x = r.left + ((r.right - r.left) - w) / 2.0;
    let y = r.top + ((r.bottom - r.top) - h) / 2.0;
    let bw = if s >= 40.0 { (s * 0.03).max(2.0) } else { 0.0 };
    if bw > 0.0 {
        g.fill(rect(x - bw, y - bw + s * 0.012, w + 2.0 * bw, h + 2.0 * bw), rgba(0.0, 0.0, 0.0, 0.12));
        g.fill(rect(x - bw, y - bw, w + 2.0 * bw, h + 2.0 * bw), hex(0xFFFFFF, 1.0));
    }
    g.draw_bitmap(b, rect(x, y, w, h), 1.0);
}

pub fn drive(g: &Gfx, r: Rect, removable: bool, dark: bool) {
    let s = (r.right - r.left).min(r.bottom - r.top);
    let x = r.left + ((r.right - r.left) - s) / 2.0;
    let y = r.top + ((r.bottom - r.top) - s) / 2.0;
    let body = ltrb(x + s * 0.08, y + s * 0.3, x + s * 0.92, y + s * 0.72);
    let rad = s * 0.08;
    g.fill_rr(rect(body.left, body.top + s * 0.015, body.right - body.left, body.bottom - body.top), rad, rgba(0.0, 0.0, 0.0, 0.12));
    let base = if removable { hex(0xD8D8DC, 1.0) } else { hex(0xC9CBD1, 1.0) };
    g.fill_rr(body, rad, if dark { hex(0x8E8E93, 1.0) } else { base });
    g.fill_rr(ltrb(body.left, body.top + (body.bottom - body.top) * 0.62, body.right, body.bottom), rad, if dark { hex(0x6E6E73, 1.0) } else { hex(0xA8AAB0, 1.0) });
    g.fill_circle(body.right - s * 0.12, body.top + (body.bottom - body.top) * 0.8, s * 0.025, hex(0x34C759, 1.0));
}

pub fn computer(g: &Gfx, r: Rect, dark: bool) {
    let s = (r.right - r.left).min(r.bottom - r.top);
    let x = r.left + ((r.right - r.left) - s) / 2.0;
    let y = r.top + ((r.bottom - r.top) - s) / 2.0;
    let scr = ltrb(x + s * 0.1, y + s * 0.16, x + s * 0.9, y + s * 0.68);
    g.fill_rr(scr, s * 0.05, if dark { hex(0x8E8E93, 1.0) } else { hex(0x3A3A3C, 1.0) });
    g.fill_rr(inflate(&scr, -s * 0.04), s * 0.02, hex(0x5AB0F2, 1.0));
    g.fill(ltrb(x + s * 0.44, scr.bottom, x + s * 0.56, y + s * 0.8), hex(0xAEAEB2, 1.0));
    g.fill_rr(ltrb(x + s * 0.3, y + s * 0.8, x + s * 0.7, y + s * 0.85), s * 0.02, hex(0xAEAEB2, 1.0));
}

// ---- Async loading of shell icons and thumbnails ---------------------------------------------
pub const WM_ICONS: u32 = 0x8000 + 21;

struct Req {
    key: String,
    path: String,
    size: u32,
    thumb: bool,
}

struct Loaded {
    key: String,
    w: u32,
    h: u32,
    px: Vec<u8>,
}

/// Bitmaps kept at most; the least recently drawn ones go first.
const CACHE_MAX: usize = 1500;
const CACHE_KEEP: usize = 1100;

pub struct IconCache {
    map: HashMap<String, (Option<ID2D1Bitmap>, u64)>,
    pending: HashSet<String>,
    tick: u64,
    tx: Sender<Req>,
    rx: Receiver<Loaded>,
}

fn hbitmap_pixels(hb: HBITMAP) -> Option<(u32, u32, Vec<u8>)> {
    unsafe {
        let mut bm = BITMAP::default();
        if GetObjectW(hb, std::mem::size_of::<BITMAP>() as i32, Some(&mut bm as *mut _ as *mut _)) == 0 {
            return None;
        }
        let (w, h) = (bm.bmWidth.max(1) as u32, bm.bmHeight.unsigned_abs().max(1));
        let mut bi = BITMAPINFO::default();
        bi.bmiHeader.biSize = std::mem::size_of::<BITMAPINFOHEADER>() as u32;
        bi.bmiHeader.biWidth = w as i32;
        bi.bmiHeader.biHeight = -(h as i32);
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        bi.bmiHeader.biCompression = BI_RGB.0;
        let mut px = vec![0u8; (w * h * 4) as usize];
        let dc = GetDC(None);
        let n = GetDIBits(dc, hb, 0, h, Some(px.as_mut_ptr() as *mut _), &mut bi, DIB_RGB_COLORS);
        ReleaseDC(None, dc);
        if n == 0 {
            return None;
        }
        // Bitmaps without alpha (photos) come back fully transparent: make them opaque.
        if px.chunks_exact(4).all(|p| p[3] == 0) {
            for p in px.chunks_exact_mut(4) {
                p[3] = 255;
            }
        }
        Some((w, h, px))
    }
}

/// Small and transparent picture formats are decoded directly (keeps transparency, which the
/// shell thumbnail of a PNG loses).
fn load_wic(path: &str, size: u32) -> Option<(u32, u32, Vec<u8>)> {
    use windows::Win32::Graphics::Imaging::*;
    unsafe {
        let f: IWICImagingFactory = CoCreateInstance(&CLSID_WICImagingFactory, None, CLSCTX_INPROC_SERVER).ok()?;
        let dec = f.CreateDecoderFromFilename(&HSTRING::from(path), None, GENERIC_READ, WICDecodeMetadataCacheOnDemand).ok()?;
        let fr = dec.GetFrame(0).ok()?;
        let (mut w, mut h) = (0u32, 0u32);
        fr.GetSize(&mut w, &mut h).ok()?;
        if w == 0 || h == 0 || (w as u64) * (h as u64) > 40_000_000 {
            return None;
        }
        let k = (size as f32 / w.max(h) as f32).min(4.0);
        let (tw, th) = (((w as f32 * k).round() as u32).max(1), ((h as f32 * k).round() as u32).max(1));
        let sc = f.CreateBitmapScaler().ok()?;
        // pixel art stays crisp when enlarged
        let mode = if k > 1.0 { WICBitmapInterpolationModeNearestNeighbor } else { WICBitmapInterpolationModeFant };
        sc.Initialize(&fr, tw, th, mode).ok()?;
        let conv = f.CreateFormatConverter().ok()?;
        conv.Initialize(&sc, &GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, None, 0.0, WICBitmapPaletteTypeCustom).ok()?;
        let mut px = vec![0u8; (tw * th * 4) as usize];
        conv.CopyPixels(std::ptr::null(), tw * 4, &mut px).ok()?;
        Some((tw, th, px))
    }
}

fn load(r: &Req) -> Option<(u32, u32, Vec<u8>)> {
    if r.thumb {
        let lower = r.path.to_lowercase();
        if lower.ends_with(".png") || lower.ends_with(".gif") || lower.ends_with(".bmp") || lower.ends_with(".ico") {
            if let Some(x) = load_wic(&r.path, r.size) {
                return Some(x);
            }
        }
    }
    shell_image(&r.path, r.size, r.thumb)
}

/// Shell thumbnail (thumb = true) or icon of a file as premultiplied BGRA pixels.
/// Call on a thread with COM initialised.
pub fn shell_image(path: &str, size: u32, thumb: bool) -> Option<(u32, u32, Vec<u8>)> {
    unsafe {
        let f: IShellItemImageFactory = SHCreateItemFromParsingName(&HSTRING::from(path), None).ok()?;
        let flags = if thumb { SIIGBF_THUMBNAILONLY | SIIGBF_BIGGERSIZEOK } else { SIIGBF_ICONONLY | SIIGBF_BIGGERSIZEOK };
        let hb = f.GetImage(SIZE { cx: size as i32, cy: size as i32 }, flags).ok()?;
        let out = hbitmap_pixels(hb);
        let _ = DeleteObject(hb);
        out
    }
}

/// Decodes a picture with WIC, fitted into max x max pixels (keeps the aspect ratio).
pub fn decode_image(path: &str, max: u32) -> Option<(u32, u32, Vec<u8>)> {
    load_wic(path, max)
}

impl IconCache {
    pub fn new(hwnd: HWND) -> IconCache {
        let (tx, rxq) = channel::<Req>();
        let (txr, rx) = channel::<Loaded>();
        let rxq = Arc::new(Mutex::new(rxq));
        let h = hwnd.0 as isize;
        for _ in 0..3 {
            let rxq = rxq.clone();
            let txr = txr.clone();
            std::thread::spawn(move || {
                unsafe {
                    let _ = CoInitializeEx(None, COINIT_APARTMENTTHREADED);
                }
                loop {
                    let req = { rxq.lock().unwrap().recv() };
                    let Ok(req) = req else { break };
                    let (w, hh, px) = load(&req).unwrap_or((0, 0, Vec::new()));
                    if txr.send(Loaded { key: req.key, w, h: hh, px }).is_err() {
                        break;
                    }
                    unsafe {
                        let _ = PostMessageW(HWND(h as *mut _), WM_ICONS, WPARAM(0), LPARAM(0));
                    }
                }
            });
        }
        IconCache { map: HashMap::new(), pending: HashSet::new(), tick: 0, tx, rx }
    }

    /// Cached bitmap or None (and starts loading it). Keys of thumbnails contain the file's
    /// modification time, so a changed file gets a new picture.
    pub fn get(&mut self, key: &str, path: &str, size: u32, thumb: bool) -> Option<ID2D1Bitmap> {
        self.tick += 1;
        if let Some(v) = self.map.get_mut(key) {
            v.1 = self.tick;
            return v.0.clone();
        }
        if self.pending.insert(key.to_string()) {
            let _ = self.tx.send(Req { key: key.to_string(), path: path.to_string(), size, thumb });
        }
        None
    }

    /// True if loading failed for this key (draw the fallback).
    pub fn failed(&self, key: &str) -> bool {
        matches!(self.map.get(key), Some((None, _)))
    }

    pub fn pump(&mut self, g: &Gfx) -> bool {
        let mut any = false;
        while let Ok(l) = self.rx.try_recv() {
            self.pending.remove(&l.key);
            let b = if l.px.is_empty() { None } else { g.bitmap(l.w, l.h, &l.px) };
            self.tick += 1;
            self.map.insert(l.key, (b, self.tick));
            any = true;
        }
        if self.map.len() > CACHE_MAX {
            let mut ages: Vec<u64> = self.map.values().map(|v| v.1).collect();
            ages.sort_unstable();
            let cut = ages[self.map.len() - CACHE_KEEP];
            self.map.retain(|_, v| v.1 >= cut);
        }
        any
    }

    pub fn clear(&mut self) {
        self.map.clear();
        self.pending.clear();
    }
}

#[cfg(test)]
mod tests {
    #[test]
    fn labels_are_cut_by_characters() {
        // used to panic: truncate(5) inside a multi-byte character
        assert_eq!(super::category("äöüßéè").label, "ÄÖÜSS");
        assert_eq!(super::category("png").label, "PNG");
    }
}
