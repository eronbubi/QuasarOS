// Direct2D / DirectWrite drawing helpers. Everything is drawn in physical pixels.
use crate::theme::Color;
use std::cell::RefCell;
use std::collections::HashMap;
use windows::core::*;
use windows::Foundation::Numerics::Matrix3x2;
use windows::Win32::Foundation::*;
use windows::Win32::Graphics::Direct2D::Common::*;
use windows::Win32::Graphics::Direct2D::*;
use windows::Win32::Graphics::DirectWrite::*;
use windows::Win32::Graphics::Dxgi::Common::*;
use windows::Win32::UI::WindowsAndMessaging::GetClientRect;

pub type Rect = D2D_RECT_F;

pub fn rect(x: f32, y: f32, w: f32, h: f32) -> Rect {
    Rect { left: x, top: y, right: x + w, bottom: y + h }
}
pub fn ltrb(l: f32, t: f32, r: f32, b: f32) -> Rect {
    Rect { left: l, top: t, right: r, bottom: b }
}
pub fn pt(x: f32, y: f32) -> D2D_POINT_2F {
    D2D_POINT_2F { x, y }
}
pub fn inside(r: &Rect, x: f32, y: f32) -> bool {
    x >= r.left && x < r.right && y >= r.top && y < r.bottom
}
pub fn inflate(r: &Rect, d: f32) -> Rect {
    ltrb(r.left - d, r.top - d, r.right + d, r.bottom + d)
}
pub fn wide(s: &str) -> Vec<u16> {
    s.encode_utf16().collect()
}

#[derive(Clone, Copy, PartialEq, Eq, Hash)]
pub enum Align {
    Left,
    Center,
    Right,
}

#[derive(Clone, Copy, PartialEq, Eq, Hash)]
pub enum Weight {
    Regular,
    Medium,
    Semibold,
    Bold,
}

impl Weight {
    fn dw(self) -> DWRITE_FONT_WEIGHT {
        match self {
            Weight::Regular => DWRITE_FONT_WEIGHT_REGULAR,
            Weight::Medium => DWRITE_FONT_WEIGHT_MEDIUM,
            Weight::Semibold => DWRITE_FONT_WEIGHT_SEMI_BOLD,
            Weight::Bold => DWRITE_FONT_WEIGHT_BOLD,
        }
    }
}

pub struct Factories {
    pub d2d: ID2D1Factory,
    pub dw: IDWriteFactory,
    pub family: HSTRING,
}

thread_local! {
    static FACTORIES: RefCell<Option<std::rc::Rc<Factories>>> = const { RefCell::new(None) };
}

pub fn factories() -> std::rc::Rc<Factories> {
    FACTORIES.with(|f| {
        if let Some(x) = f.borrow().as_ref() {
            return x.clone();
        }
        let d2d: ID2D1Factory = unsafe { D2D1CreateFactory(D2D1_FACTORY_TYPE_SINGLE_THREADED, None).expect("Direct2D") };
        let dw: IDWriteFactory = unsafe { DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED).expect("DirectWrite") };
        let family = pick_family(&dw);
        let rc = std::rc::Rc::new(Factories { d2d, dw, family });
        *f.borrow_mut() = Some(rc.clone());
        rc
    })
}

/// Releases the Direct2D/DirectWrite factories of this thread. Call before the process ends:
/// a factory released by the thread-local teardown after `main` tears down D2D's internal D3D
/// device while the thread pool is already gone (STATUS_INVALID_PARAMETER crash at exit).
pub fn release_factories() {
    FACTORIES.with(|f| f.borrow_mut().take());
}

fn pick_family(dw: &IDWriteFactory) -> HSTRING {
    let mut coll: Option<IDWriteFontCollection> = None;
    unsafe {
        let _ = dw.GetSystemFontCollection(&mut coll, false);
    }
    if let Some(c) = coll {
        for name in ["SF Pro Text", "SF Pro", "Inter", "Segoe UI Variable Text", "Segoe UI"] {
            let mut idx = 0u32;
            let mut exists = BOOL(0);
            unsafe {
                let _ = c.FindFamilyName(&HSTRING::from(name), &mut idx, &mut exists);
            }
            if exists.as_bool() {
                return HSTRING::from(name);
            }
        }
    }
    HSTRING::from("Segoe UI")
}

thread_local! {
    static MONO: RefCell<Option<HSTRING>> = const { RefCell::new(None) };
}

/// Monospace family for code (Cascadia Mono, else Consolas).
fn mono_family(dw: &IDWriteFactory) -> HSTRING {
    MONO.with(|m| {
        if let Some(f) = m.borrow().as_ref() {
            return f.clone();
        }
        let mut pick = HSTRING::from("Consolas");
        let mut coll: Option<IDWriteFontCollection> = None;
        unsafe {
            let _ = dw.GetSystemFontCollection(&mut coll, false);
        }
        if let Some(c) = coll {
            for name in ["Cascadia Mono", "Consolas"] {
                let mut idx = 0u32;
                let mut exists = BOOL(0);
                unsafe {
                    let _ = c.FindFamilyName(&HSTRING::from(name), &mut idx, &mut exists);
                }
                if exists.as_bool() {
                    pick = HSTRING::from(name);
                    break;
                }
            }
        }
        *m.borrow_mut() = Some(pick.clone());
        pick
    })
}

pub struct Gfx {
    pub f: std::rc::Rc<Factories>,
    pub rt: Option<ID2D1RenderTarget>,
    hwnd_rt: Option<ID2D1HwndRenderTarget>,
    /// Offscreen mode (tests, headless renders): draws into this WIC bitmap instead of a window.
    wic: Option<(windows::Win32::Graphics::Imaging::IWICImagingFactory, windows::Win32::Graphics::Imaging::IWICBitmap)>,
    offscreen: bool,
    brush: Option<ID2D1SolidColorBrush>,
    formats: RefCell<HashMap<(i32, Weight, Align, bool), IDWriteTextFormat>>,
    /// Locale the cached formats were made for (font fallback picks e.g. Simplified Chinese
    /// glyphs for zh-CN).
    locale: RefCell<String>,
    pub scale: f32,
}

impl Gfx {
    pub fn new(scale: f32) -> Gfx {
        Gfx {
            f: factories(),
            rt: None,
            hwnd_rt: None,
            wic: None,
            offscreen: false,
            brush: None,
            formats: RefCell::new(HashMap::new()),
            locale: RefCell::new(crate::i18n::locale().to_string()),
            scale,
        }
    }

    /// Gfx that renders into a bitmap of w x h pixels (nothing appears on screen).
    pub fn offscreen(w: u32, h: u32, scale: f32) -> Gfx {
        let mut g = Gfx::new(scale);
        g.offscreen = true;
        g.make_wic(w, h);
        g
    }

    fn make_wic(&mut self, w: u32, h: u32) {
        use windows::Win32::Graphics::Imaging::*;
        use windows::Win32::System::Com::*;
        self.rt = None;
        self.brush = None;
        self.wic = None;
        unsafe {
            let Ok(f) = CoCreateInstance::<_, IWICImagingFactory>(&CLSID_WICImagingFactory, None, CLSCTX_INPROC_SERVER) else { return };
            let Ok(bmp) = f.CreateBitmap(w.max(1), h.max(1), &GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnLoad) else { return };
            let props = D2D1_RENDER_TARGET_PROPERTIES {
                r#type: D2D1_RENDER_TARGET_TYPE_DEFAULT,
                pixelFormat: D2D1_PIXEL_FORMAT { format: DXGI_FORMAT_B8G8R8A8_UNORM, alphaMode: D2D1_ALPHA_MODE_PREMULTIPLIED },
                dpiX: 96.0,
                dpiY: 96.0,
                usage: D2D1_RENDER_TARGET_USAGE_NONE,
                minLevel: D2D1_FEATURE_LEVEL_DEFAULT,
            };
            if let Ok(rt) = self.f.d2d.CreateWicBitmapRenderTarget(&bmp, &props) {
                rt.SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
                self.brush = rt.CreateSolidColorBrush(&Color { r: 0.0, g: 0.0, b: 0.0, a: 1.0 }, None).ok();
                self.rt = Some(rt);
                self.wic = Some((f, bmp));
            }
        }
    }

    /// Saves the offscreen bitmap as PNG.
    pub fn save_png(&self, path: &str) -> bool {
        use windows::Win32::Graphics::Imaging::*;
        let Some((f, bmp)) = &self.wic else { return false };
        unsafe {
            let run = || -> windows::core::Result<()> {
                let stream = f.CreateStream()?;
                stream.InitializeFromFilename(&HSTRING::from(path), GENERIC_WRITE.0)?;
                let enc = f.CreateEncoder(&GUID_ContainerFormatPng, std::ptr::null())?;
                enc.Initialize(&stream, WICBitmapEncoderNoCache)?;
                let mut frame = None;
                enc.CreateNewFrame(&mut frame, std::ptr::null_mut())?;
                let frame = frame.ok_or_else(windows::core::Error::empty)?;
                frame.Initialize(None)?;
                frame.WriteSource(bmp, std::ptr::null())?;
                frame.Commit()?;
                enc.Commit()?;
                Ok(())
            };
            run().is_ok()
        }
    }

    fn check_locale(&self) {
        let l = crate::i18n::locale();
        if *self.locale.borrow() != l {
            *self.locale.borrow_mut() = l.to_string();
            self.formats.borrow_mut().clear();
        }
    }

    pub fn s(&self, v: f32) -> f32 {
        v * self.scale
    }

    pub fn ensure(&mut self, hwnd: HWND) -> bool {
        if self.rt.is_some() {
            return true;
        }
        if self.offscreen {
            return false;
        }
        let mut rc = RECT::default();
        unsafe {
            let _ = GetClientRect(hwnd, &mut rc);
        }
        let props = D2D1_RENDER_TARGET_PROPERTIES {
            r#type: D2D1_RENDER_TARGET_TYPE_DEFAULT,
            pixelFormat: D2D1_PIXEL_FORMAT { format: DXGI_FORMAT_B8G8R8A8_UNORM, alphaMode: D2D1_ALPHA_MODE_IGNORE },
            dpiX: 96.0,
            dpiY: 96.0,
            usage: D2D1_RENDER_TARGET_USAGE_NONE,
            minLevel: D2D1_FEATURE_LEVEL_DEFAULT,
        };
        let hprops = D2D1_HWND_RENDER_TARGET_PROPERTIES {
            hwnd,
            pixelSize: D2D_SIZE_U { width: (rc.right - rc.left).max(1) as u32, height: (rc.bottom - rc.top).max(1) as u32 },
            presentOptions: D2D1_PRESENT_OPTIONS_NONE,
        };
        match unsafe { self.f.d2d.CreateHwndRenderTarget(&props, &hprops) } {
            Ok(rt) => {
                unsafe {
                    rt.SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
                }
                self.brush = unsafe { rt.CreateSolidColorBrush(&Color { r: 0.0, g: 0.0, b: 0.0, a: 1.0 }, None).ok() };
                self.rt = rt.cast::<ID2D1RenderTarget>().ok();
                self.hwnd_rt = Some(rt);
                self.rt.is_some()
            }
            Err(_) => false,
        }
    }

    pub fn resize(&mut self, w: u32, h: u32) {
        if self.offscreen {
            self.make_wic(w, h);
            return;
        }
        if let Some(rt) = &self.hwnd_rt {
            unsafe {
                let _ = rt.Resize(&D2D_SIZE_U { width: w.max(1), height: h.max(1) });
            }
        }
    }

    pub fn drop_target(&mut self) {
        if self.offscreen {
            return;
        }
        self.rt = None;
        self.hwnd_rt = None;
        self.brush = None;
    }

    pub fn rt(&self) -> &ID2D1RenderTarget {
        self.rt.as_ref().unwrap()
    }

    pub fn brush(&self, c: Color) -> &ID2D1SolidColorBrush {
        let b = self.brush.as_ref().unwrap();
        unsafe {
            b.SetColor(&c);
        }
        b
    }

    pub fn fmt(&self, size: f32, w: Weight, a: Align) -> IDWriteTextFormat {
        self.fmt_dir(size, w, a, false)
    }

    /// Text format; `rtl` = right-to-left reading direction with the same visual alignment
    /// (Arabic text keeps its place in the layout, only its own order is right to left).
    pub fn fmt_dir(&self, size: f32, w: Weight, a: Align, rtl: bool) -> IDWriteTextFormat {
        self.check_locale();
        let key = ((size * 4.0).round() as i32, w, a, rtl);
        if let Some(f) = self.formats.borrow().get(&key) {
            return f.clone();
        }
        let loc = HSTRING::from(self.locale.borrow().as_str());
        let f = unsafe {
            self.f
                .dw
                .CreateTextFormat(&self.f.family, None, w.dw(), DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, &loc)
                .expect("text format")
        };
        unsafe {
            let _ = f.SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            let _ = f.SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            if rtl {
                let _ = f.SetReadingDirection(DWRITE_READING_DIRECTION_RIGHT_TO_LEFT);
            }
            let _ = f.SetTextAlignment(match (a, rtl) {
                (Align::Left, false) | (Align::Right, true) => DWRITE_TEXT_ALIGNMENT_LEADING,
                (Align::Center, _) => DWRITE_TEXT_ALIGNMENT_CENTER,
                (Align::Right, false) | (Align::Left, true) => DWRITE_TEXT_ALIGNMENT_TRAILING,
            });
            let trim = DWRITE_TRIMMING { granularity: DWRITE_TRIMMING_GRANULARITY_CHARACTER, delimiter: 0, delimiterCount: 0 };
            if let Ok(sign) = self.f.dw.CreateEllipsisTrimmingSign(&f) {
                let _ = f.SetTrimming(&trim, &sign);
            }
        }
        self.formats.borrow_mut().insert(key, f.clone());
        f
    }

    /// Wrapping format for two-line labels (icon view).
    pub fn fmt_wrap(&self, size: f32, w: Weight) -> IDWriteTextFormat {
        self.check_locale();
        let loc = HSTRING::from(self.locale.borrow().as_str());
        let f = unsafe {
            self.f
                .dw
                .CreateTextFormat(&self.f.family, None, w.dw(), DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, &loc)
                .expect("text format")
        };
        unsafe {
            let _ = f.SetWordWrapping(DWRITE_WORD_WRAPPING_EMERGENCY_BREAK);
            let _ = f.SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
            let _ = f.SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            let trim = DWRITE_TRIMMING { granularity: DWRITE_TRIMMING_GRANULARITY_CHARACTER, delimiter: 0, delimiterCount: 0 };
            if let Ok(sign) = self.f.dw.CreateEllipsisTrimmingSign(&f) {
                let _ = f.SetTrimming(&trim, &sign);
            }
        }
        f
    }

    /// Wrapping paragraph format (Quick Look text): proportional or monospace for code.
    pub fn fmt_para(&self, size: f32, w: Weight, mono: bool) -> IDWriteTextFormat {
        self.check_locale();
        let loc = HSTRING::from(self.locale.borrow().as_str());
        let fam = if mono { mono_family(&self.f.dw) } else { self.f.family.clone() };
        let f = unsafe {
            self.f
                .dw
                .CreateTextFormat(&fam, None, w.dw(), DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, size, &loc)
                .expect("text format")
        };
        unsafe {
            let _ = f.SetWordWrapping(if mono { DWRITE_WORD_WRAPPING_EMERGENCY_BREAK } else { DWRITE_WORD_WRAPPING_WRAP });
            let _ = f.SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
            let _ = f.SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
            let _ = f.SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, size * 1.45, size * 1.12);
        }
        f
    }

    pub fn make_layout(&self, s: &str, f: &IDWriteTextFormat, width: f32) -> Option<IDWriteTextLayout> {
        let ws = wide(s);
        unsafe {
            let l = self.f.dw.CreateTextLayout(&ws, f, width.max(1.0), 100000.0).ok()?;
            if crate::i18n::is_rtl_text(s) {
                let _ = l.SetReadingDirection(DWRITE_READING_DIRECTION_RIGHT_TO_LEFT);
            }
            Some(l)
        }
    }

    pub fn layout_height(l: &IDWriteTextLayout) -> f32 {
        let mut m = DWRITE_TEXT_METRICS::default();
        unsafe {
            let _ = l.GetMetrics(&mut m);
        }
        m.height
    }

    pub fn draw_layout(&self, l: &IDWriteTextLayout, x: f32, y: f32, c: Color) {
        unsafe { self.rt().DrawTextLayout(pt(x, y), l, self.brush(c), D2D1_DRAW_TEXT_OPTIONS_CLIP) }
    }

    pub fn set_scale_transform(&self, sx: f32, sy: f32) {
        let m = Matrix3x2 { M11: sx, M12: 0.0, M21: 0.0, M22: sy, M31: 0.0, M32: 0.0 };
        unsafe { self.rt().SetTransform(&m) }
    }

    pub fn text(&self, s: &str, r: Rect, size: f32, w: Weight, c: Color, a: Align) {
        let f = self.fmt_dir(size, w, a, crate::i18n::is_rtl_text(s));
        let ws = wide(s);
        unsafe {
            self.rt().DrawText(&ws, &f, &r, self.brush(c), D2D1_DRAW_TEXT_OPTIONS_CLIP, DWRITE_MEASURING_MODE_NATURAL);
        }
    }

    pub fn text_with(&self, s: &str, r: Rect, f: &IDWriteTextFormat, c: Color) {
        let ws = wide(s);
        unsafe {
            let _ = f.SetReadingDirection(if crate::i18n::is_rtl_text(s) { DWRITE_READING_DIRECTION_RIGHT_TO_LEFT } else { DWRITE_READING_DIRECTION_LEFT_TO_RIGHT });
            self.rt().DrawText(&ws, f, &r, self.brush(c), D2D1_DRAW_TEXT_OPTIONS_CLIP, DWRITE_MEASURING_MODE_NATURAL);
        }
    }

    pub fn layout(&self, s: &str, size: f32, w: Weight) -> Option<IDWriteTextLayout> {
        let f = self.fmt_dir(size, w, Align::Left, crate::i18n::is_rtl_text(s));
        let ws = wide(s);
        unsafe { self.f.dw.CreateTextLayout(&ws, &f, 100000.0, 1000.0).ok() }
    }

    pub fn text_w(&self, s: &str, size: f32, w: Weight) -> f32 {
        if s.is_empty() {
            return 0.0;
        }
        let mut m = DWRITE_TEXT_METRICS::default();
        if let Some(l) = self.layout(s, size, w) {
            unsafe {
                let _ = l.GetMetrics(&mut m);
            }
        }
        m.widthIncludingTrailingWhitespace
    }

    /// x offset of the caret before UTF-16 index `idx`.
    pub fn caret_x(&self, s: &str, size: f32, w: Weight, idx: usize) -> f32 {
        let Some(l) = self.layout(s, size, w) else { return 0.0 };
        let mut x = 0.0f32;
        let mut y = 0.0f32;
        let mut m = DWRITE_HIT_TEST_METRICS::default();
        unsafe {
            let _ = l.HitTestTextPosition(idx as u32, false, &mut x, &mut y, &mut m);
        }
        x
    }

    /// UTF-16 index closest to x.
    pub fn hit_index(&self, s: &str, size: f32, w: Weight, x: f32) -> usize {
        let Some(l) = self.layout(s, size, w) else { return 0 };
        let mut trailing = BOOL(0);
        let mut inside_ = BOOL(0);
        let mut m = DWRITE_HIT_TEST_METRICS::default();
        unsafe {
            let _ = l.HitTestPoint(x, 1.0, &mut trailing, &mut inside_, &mut m);
        }
        (m.textPosition + if trailing.as_bool() { m.length } else { 0 }) as usize
    }

    pub fn fill(&self, r: Rect, c: Color) {
        unsafe { self.rt().FillRectangle(&r, self.brush(c)) }
    }
    pub fn fill_rr(&self, r: Rect, rad: f32, c: Color) {
        let rr = D2D1_ROUNDED_RECT { rect: r, radiusX: rad, radiusY: rad };
        unsafe { self.rt().FillRoundedRectangle(&rr, self.brush(c)) }
    }
    pub fn stroke_rr(&self, r: Rect, rad: f32, c: Color, w: f32) {
        let rr = D2D1_ROUNDED_RECT { rect: r, radiusX: rad, radiusY: rad };
        unsafe { self.rt().DrawRoundedRectangle(&rr, self.brush(c), w, None) }
    }
    pub fn fill_circle(&self, cx: f32, cy: f32, r: f32, c: Color) {
        let e = D2D1_ELLIPSE { point: pt(cx, cy), radiusX: r, radiusY: r };
        unsafe { self.rt().FillEllipse(&e, self.brush(c)) }
    }
    pub fn stroke_circle(&self, cx: f32, cy: f32, r: f32, c: Color, w: f32) {
        let e = D2D1_ELLIPSE { point: pt(cx, cy), radiusX: r, radiusY: r };
        unsafe { self.rt().DrawEllipse(&e, self.brush(c), w, None) }
    }
    pub fn line(&self, x0: f32, y0: f32, x1: f32, y1: f32, c: Color, w: f32) {
        unsafe { self.rt().DrawLine(pt(x0, y0), pt(x1, y1), self.brush(c), w, None) }
    }

    /// Builds a path geometry. `f` receives the sink.
    pub fn path(&self, f: impl FnOnce(&ID2D1GeometrySink)) -> Option<ID2D1PathGeometry> {
        unsafe {
            let p = self.f.d2d.CreatePathGeometry().ok()?;
            let s = p.Open().ok()?;
            f(&s);
            s.Close().ok()?;
            Some(p)
        }
    }
    pub fn fill_geom(&self, g: &ID2D1PathGeometry, c: Color) {
        unsafe { self.rt().FillGeometry(g, self.brush(c), None) }
    }
    pub fn stroke_geom(&self, g: &ID2D1PathGeometry, c: Color, w: f32) {
        unsafe { self.rt().DrawGeometry(g, self.brush(c), w, None) }
    }

    pub fn clip(&self, r: Rect) {
        unsafe { self.rt().PushAxisAlignedClip(&r, D2D1_ANTIALIAS_MODE_ALIASED) }
    }
    pub fn unclip(&self) {
        unsafe { self.rt().PopAxisAlignedClip() }
    }
    pub fn translate(&self, x: f32, y: f32) {
        let m = Matrix3x2::translation(x, y);
        unsafe { self.rt().SetTransform(&m) }
    }
    pub fn reset_transform(&self) {
        let m = Matrix3x2::identity();
        unsafe { self.rt().SetTransform(&m) }
    }

    pub fn bitmap(&self, w: u32, h: u32, px: &[u8]) -> Option<ID2D1Bitmap> {
        let props = D2D1_BITMAP_PROPERTIES {
            pixelFormat: D2D1_PIXEL_FORMAT { format: DXGI_FORMAT_B8G8R8A8_UNORM, alphaMode: D2D1_ALPHA_MODE_PREMULTIPLIED },
            dpiX: 96.0,
            dpiY: 96.0,
        };
        unsafe {
            self.rt
                .as_ref()?
                .CreateBitmap(D2D_SIZE_U { width: w, height: h }, Some(px.as_ptr() as *const _), w * 4, &props)
                .ok()
        }
    }

    pub fn draw_bitmap(&self, b: &ID2D1Bitmap, r: Rect, opacity: f32) {
        unsafe {
            self.rt().DrawBitmap(b, Some(&r), opacity, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR, None);
        }
    }
}

pub fn arc(sink: &ID2D1GeometrySink, x: f32, y: f32, r: f32) {
    let a = D2D1_ARC_SEGMENT {
        point: pt(x, y),
        size: D2D_SIZE_F { width: r, height: r },
        rotationAngle: 0.0,
        sweepDirection: D2D1_SWEEP_DIRECTION_CLOCKWISE,
        arcSize: D2D1_ARC_SIZE_SMALL,
    };
    unsafe { sink.AddArc(&a) }
}
