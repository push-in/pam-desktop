//! Chromium's (Skia's) 8-bit compositing of a `backdrop-filter: blur()`
//! box, its translucent fill and the box shadows painted over it, on the
//! CPU.
//!
//! The implementation is C (`pixels/` at the repository root, compiled by
//! `build.rs`); this crate keeps the Rust API the render core and the
//! AppKit backend use. `tests/parity.rs` proves the C code byte-identical to
//! the former Rust implementation (`tests/reference/mod.rs`).
//!
//! Measured on Electron 37 (Linux and macOS, identical pixels): the blur is
//! Skia's three-box approximation of a Gaussian (box size
//! `d = ⌊σ·3·√(2π)/4 + ½⌋`, three boxes of `d`, or `d`, `d`, `d + 1` when
//! `d` is even), one axis at a time (x, then y), each rounded to 8 bits,
//! with transparent edges; the blurred result is drawn over the unblurred
//! backdrop. A box shadow is the antialiased (spread, offset) rounded
//! rectangle blurred the same way with σ = blur / 2, its alpha
//! `(α·(mask + 1)) >> 8`, not painted under its box. Every blend is
//! `source premultiplied + ⌊dst·(256 − α)/256⌋`.

/// A box painted right over the backdrop (a dialog over its mask), in
/// device pixels relative to the image: its outer shadow, painted in the
/// backdrop's layer, and its translucent background, its own layer over it.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct PaintedBox {
    /// Left, top, right, bottom.
    pub rect: [f32; 4],
    /// Corner radii: top left, top right, bottom right, bottom left.
    pub radii: [f32; 4],
    pub shadow: Option<BoxShadow>,
    /// Translucent background, in the pixels' channel order, alpha last.
    pub fill: Option<[u8; 4]>,
    /// What the fill is cut to (left, top, right, bottom).
    pub clip: Option<[f32; 4]>,
}

/// An outer `box-shadow`, in device pixels.
#[derive(Clone, Copy, Debug, PartialEq)]
pub struct BoxShadow {
    pub offset: [f32; 2],
    /// CSS blur radius (twice the deviation).
    pub blur: f32,
    pub spread: f32,
    /// In the pixels' channel order, alpha last.
    pub color: [u8; 4],
}

mod ffi {
    #[repr(C)]
    #[derive(Clone, Copy)]
    pub struct BoxShadow {
        pub offset: [f32; 2],
        pub blur: f32,
        pub spread: f32,
        pub color: [u8; 4],
    }

    #[repr(C)]
    #[derive(Clone, Copy)]
    pub struct PaintedBox {
        pub rect: [f32; 4],
        pub radii: [f32; 4],
        pub has_shadow: u8,
        pub has_fill: u8,
        pub has_clip: u8,
        pub reserved: u8,
        pub shadow: BoxShadow,
        pub fill: [u8; 4],
        pub clip: [f32; 4],
    }

    unsafe extern "C" {
        pub fn pam_desktop_pixels_over_channel(source: u32, alpha: u32, under: u8) -> u8;
        pub fn pam_desktop_pixels_box_sizes(sigma: f32, out: *mut usize) -> usize;
        pub fn pam_desktop_pixels_blur_reach(sigma: f32) -> usize;
        pub fn pam_desktop_pixels_blurred_box(
            width: usize,
            height: usize,
            rect: *const f32,
            radii: *const f32,
            color: *const u8,
            sigma: f32,
            out: *mut u8,
        ) -> i32;
        pub fn pam_desktop_pixels_composite(
            pixels: *mut u8,
            length: usize,
            width: usize,
            height: usize,
            stride: usize,
            sigma: f32,
            fill: *const u8,
            boxes: *const PaintedBox,
            box_count: usize,
        ) -> i32;
    }
}

/// Memory ran out inside the C code: abort like a failed Rust allocation.
fn out_of_memory(bytes: usize) -> ! {
    std::alloc::handle_alloc_error(
        std::alloc::Layout::from_size_align(bytes.max(1), 1)
            .unwrap_or(std::alloc::Layout::new::<u8>()),
    )
}

/// A premultiplied channel `source` with `alpha` over the channel `under`.
#[must_use]
pub fn over_channel(source: u32, alpha: u32, under: u8) -> u8 {
    // SAFETY: a pure function of its arguments.
    unsafe { ffi::pam_desktop_pixels_over_channel(source, alpha, under) }
}

/// Box sizes of Skia's blur for `sigma` (pixels); empty below one pixel.
#[must_use]
pub fn box_sizes(sigma: f32) -> Vec<usize> {
    let mut sizes = [0_usize; 3];
    // SAFETY: `sizes` has room for the three sizes the C code writes.
    let count = unsafe { ffi::pam_desktop_pixels_box_sizes(sigma, sizes.as_mut_ptr()) };
    sizes[..count.min(3)].to_vec()
}

/// `filter: blur(sigma)` of a box painted in one colour, for a renderer
/// without GPU filters: the antialiased rounded rectangle `rect` (left,
/// top, right, bottom; corner radii TL, TR, BR, BL; device pixels) in the
/// straight RGBA `color`, on a transparent `width` × `height` image,
/// blurred like Skia (three boxes, transparent beyond the edges).
/// Premultiplied RGBA, `width * 4` bytes per row.
#[must_use]
pub fn blurred_box(
    width: usize,
    height: usize,
    rect: [f32; 4],
    radii: [f32; 4],
    color: [u8; 4],
    sigma: f32,
) -> Vec<u8> {
    let mut pixels = vec![0_u8; width * height * 4];
    // SAFETY: `pixels` holds `width * height * 4` bytes; the arrays outlive
    // the call.
    let status = unsafe {
        ffi::pam_desktop_pixels_blurred_box(
            width,
            height,
            rect.as_ptr(),
            radii.as_ptr(),
            color.as_ptr(),
            sigma,
            pixels.as_mut_ptr(),
        )
    };
    if status != 0 {
        out_of_memory(pixels.len());
    }
    pixels
}

/// How far a Skia blur of `sigma` spreads past the blurred shape, in pixels.
#[must_use]
pub fn blur_reach(sigma: f32) -> usize {
    // SAFETY: a pure function of its argument.
    unsafe { ffi::pam_desktop_pixels_blur_reach(sigma) }
}

/// `backdrop-filter: blur(sigma)`, an optional translucent RGBA `fill`
/// and the `boxes` painted over it, applied in place to opaque 4-byte
/// pixels (`stride` bytes per row; the channel order of the colours is the
/// pixels') the way Chromium paints them: the fill and the boxes' shadows
/// make one layer (shadows over the fill), drawn over the blur, which is
/// drawn over the unblurred backdrop; then each box's translucent
/// background (its own layer). Everything in device pixels.
#[allow(clippy::too_many_arguments)]
pub fn composite(
    pixels: &mut [u8],
    width: usize,
    height: usize,
    stride: usize,
    sigma: f32,
    fill: Option<[u8; 4]>,
    boxes: &[PaintedBox],
) {
    let boxes: Vec<ffi::PaintedBox> = boxes
        .iter()
        .map(|painted| ffi::PaintedBox {
            rect: painted.rect,
            radii: painted.radii,
            has_shadow: u8::from(painted.shadow.is_some()),
            has_fill: u8::from(painted.fill.is_some()),
            has_clip: u8::from(painted.clip.is_some()),
            reserved: 0,
            shadow: painted.shadow.map_or(
                ffi::BoxShadow {
                    offset: [0.0; 2],
                    blur: 0.0,
                    spread: 0.0,
                    color: [0; 4],
                },
                |shadow| ffi::BoxShadow {
                    offset: shadow.offset,
                    blur: shadow.blur,
                    spread: shadow.spread,
                    color: shadow.color,
                },
            ),
            fill: painted.fill.unwrap_or([0; 4]),
            clip: painted.clip.unwrap_or([0.0; 4]),
        })
        .collect();
    let fill_pointer = fill.as_ref().map_or(std::ptr::null(), |fill| fill.as_ptr());
    // SAFETY: `pixels` is valid for `pixels.len()` bytes (the C code checks
    // the geometry against it); `fill` and `boxes` outlive the call.
    let status = unsafe {
        ffi::pam_desktop_pixels_composite(
            pixels.as_mut_ptr(),
            pixels.len(),
            width,
            height,
            stride,
            sigma,
            fill_pointer,
            boxes.as_ptr(),
            boxes.len(),
        )
    };
    if status != 0 {
        out_of_memory(width.saturating_mul(height).saturating_mul(4));
    }
}
