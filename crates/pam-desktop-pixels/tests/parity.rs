//! The C implementation (`pixels/`) against the former Rust implementation
//! (`reference/mod.rs`, the crate's `src/lib.rs` before the port, kept
//! verbatim): byte-identical outputs on exhaustive and random inputs.
//!
//! The random corpus is the one `pixels/tests/pixels_test.c` regenerates in
//! C (same generator); its FNV-1a digest is recorded in
//! `pixels/tests/parity.digest`, so the C test keeps proving the bytes after
//! the Rust code is gone. `PAM_PIXELS_WRITE_DIGEST=1` rewrites the file.

#[allow(dead_code, clippy::all)]
mod reference;

use pam_desktop_pixels as c;

/// splitmix64, also in `pixels/tests/pixels_test.c`.
struct Rng(u64);

impl Rng {
    fn next(&mut self) -> u64 {
        self.0 = self.0.wrapping_add(0x9E37_79B9_7F4A_7C15);
        let mut z = self.0;
        z = (z ^ (z >> 30)).wrapping_mul(0xBF58_476D_1CE4_E5B9);
        z = (z ^ (z >> 27)).wrapping_mul(0x94D0_49BB_1331_11EB);
        z ^ (z >> 31)
    }

    /// Uniform-ish in `low..=high`.
    fn int(&mut self, low: i64, high: i64) -> i64 {
        low + (self.next() % (high - low + 1) as u64) as i64
    }

    fn hundredths(&mut self, low: i64, high: i64) -> f32 {
        self.int(low, high) as f32 / 100.0
    }

    fn byte(&mut self) -> u8 {
        (self.next() & 0xff) as u8
    }

    fn color(&mut self) -> [u8; 4] {
        [self.byte(), self.byte(), self.byte(), self.byte()]
    }

    fn rect(&mut self) -> [f32; 4] {
        let left = self.hundredths(-1000, 6000);
        let top = self.hundredths(-1000, 6000);
        let mut right = left + self.hundredths(0, 5000);
        let bottom = top + self.hundredths(0, 5000);
        if self.int(0, 9) == 0 {
            right = left - 3.0;
        }
        [left, top, right, bottom]
    }

    fn radii(&mut self) -> [f32; 4] {
        let mut radii = [0.0; 4];
        for radius in &mut radii {
            *radius = if self.int(0, 3) == 0 {
                0.0
            } else {
                self.hundredths(0, 2000)
            };
        }
        radii
    }
}

struct Fnv(u64);

impl Fnv {
    fn new() -> Self {
        Self(0xcbf2_9ce4_8422_2325)
    }

    fn bytes(&mut self, bytes: &[u8]) {
        for byte in bytes {
            self.0 ^= u64::from(*byte);
            self.0 = self.0.wrapping_mul(0x0100_0000_01b3);
        }
    }

    fn word(&mut self, value: u64) {
        self.bytes(&value.to_le_bytes());
    }
}

struct BlurredCase {
    width: usize,
    height: usize,
    rect: [f32; 4],
    radii: [f32; 4],
    color: [u8; 4],
    sigma: f32,
}

fn blurred_case(rng: &mut Rng) -> BlurredCase {
    BlurredCase {
        width: rng.int(0, 40) as usize,
        height: rng.int(0, 40) as usize,
        rect: rng.rect(),
        radii: rng.radii(),
        color: rng.color(),
        sigma: rng.hundredths(0, 1200),
    }
}

struct CompositeCase {
    pixels: Vec<u8>,
    width: usize,
    height: usize,
    stride: usize,
    sigma: f32,
    fill: Option<[u8; 4]>,
    boxes: Vec<reference::PaintedBox>,
}

fn composite_case(rng: &mut Rng) -> CompositeCase {
    let width = rng.int(1, 32) as usize;
    let height = rng.int(1, 32) as usize;
    let stride = width * 4 + rng.int(0, 2) as usize * 4 + rng.int(0, 3) as usize;
    let mut length = stride * (height - 1) + width * 4;
    if rng.int(0, 19) == 0 {
        length -= 1;
    }
    let pixels = (0..length).map(|_| rng.byte()).collect();
    let sigma = rng.hundredths(0, 1000);
    let fill = (rng.int(0, 2) != 0).then(|| rng.color());
    let count = rng.int(0, 3);
    let mut boxes = Vec::new();
    for _ in 0..count {
        let rect = rng.rect();
        let radii = rng.radii();
        let shadow = (rng.int(0, 2) != 0).then(|| reference::BoxShadow {
            offset: [rng.hundredths(-1000, 1000), rng.hundredths(-1000, 1000)],
            blur: rng.hundredths(0, 2000),
            spread: rng.hundredths(-500, 500),
            color: rng.color(),
        });
        let fill = (rng.int(0, 2) != 0).then(|| rng.color());
        let clip = (rng.int(0, 2) == 0).then(|| rng.rect());
        boxes.push(reference::PaintedBox {
            rect,
            radii,
            shadow,
            fill,
            clip,
        });
    }
    CompositeCase {
        pixels,
        width,
        height,
        stride,
        sigma,
        fill,
        boxes,
    }
}

fn to_c(boxes: &[reference::PaintedBox]) -> Vec<c::PaintedBox> {
    boxes
        .iter()
        .map(|painted| c::PaintedBox {
            rect: painted.rect,
            radii: painted.radii,
            shadow: painted.shadow.map(|shadow| c::BoxShadow {
                offset: shadow.offset,
                blur: shadow.blur,
                spread: shadow.spread,
                color: shadow.color,
            }),
            fill: painted.fill,
            clip: painted.clip,
        })
        .collect()
}

const SEED: u64 = 0x5041_4d50_4958_454c; // "PAMPIXEL"
const BLURRED_CASES: usize = 2000;
const COMPOSITE_CASES: usize = 2000;

#[test]
fn over_channel_matches_on_its_whole_domain() {
    for source in 0..=511_u32 {
        for alpha in 0..=256_u32 {
            for under in 0..=255_u8 {
                assert_eq!(
                    c::over_channel(source, alpha, under),
                    reference::over_channel(source, alpha, under),
                    "over_channel({source}, {alpha}, {under})"
                );
            }
        }
    }
}

#[test]
fn box_sizes_and_reach_match_on_special_and_swept_values() {
    let specials = [
        0.0,
        -0.0,
        -1.0,
        f32::NAN,
        f32::MIN_POSITIVE,
        0.25,
        0.5,
        0.531_923,
        0.531_924,
        0.6,
        1.0,
        1e6,
        1e30,
        f32::MAX,
        f32::INFINITY,
        f32::NEG_INFINITY,
    ];
    for sigma in specials {
        assert_eq!(c::box_sizes(sigma), reference::box_sizes(sigma), "{sigma}");
        // Beyond ~1e9 the Rust sum of the box sizes overflows (a debug
        // panic, a wrap in release, which the C code matches).
        if sigma.is_finite() && sigma < 1e9 {
            assert_eq!(
                c::blur_reach(sigma),
                reference::blur_reach(sigma),
                "{sigma}"
            );
        }
    }
    // Every f32 in 0..=64 one bit pattern apart would be 1.1e9 calls; the
    // exhaustive run is `exhaustive_box_sizes` (ignored by default).
    for step in 0..=200_000_u32 {
        let sigma = step as f32 / 1000.0;
        assert_eq!(c::box_sizes(sigma), reference::box_sizes(sigma), "{sigma}");
        assert_eq!(
            c::blur_reach(sigma),
            reference::blur_reach(sigma),
            "{sigma}"
        );
    }
}

/// Every finite f32 bit pattern up to 1e9 pixels (`cargo test --release --
/// --ignored`).
#[test]
#[ignore = "exhaustive: ~2^31 values, run on purpose"]
fn exhaustive_box_sizes() {
    let limit = 1.0e9_f32.to_bits();
    let threads = 4_u32;
    let handles: Vec<_> = (0..threads)
        .map(|thread| {
            std::thread::spawn(move || {
                let mut bits = thread;
                while bits <= limit {
                    for sigma in [f32::from_bits(bits), -f32::from_bits(bits)] {
                        assert_eq!(c::box_sizes(sigma), reference::box_sizes(sigma), "{sigma}");
                        assert_eq!(
                            c::blur_reach(sigma),
                            reference::blur_reach(sigma),
                            "{sigma}"
                        );
                    }
                    bits += threads;
                }
            })
        })
        .collect();
    for handle in handles {
        handle.join().expect("no divergence");
    }
}

#[test]
fn blurred_boxes_match_on_random_and_special_inputs() {
    let mut rng = Rng(SEED);
    for index in 0..BLURRED_CASES {
        let case = blurred_case(&mut rng);
        assert_eq!(
            c::blurred_box(
                case.width,
                case.height,
                case.rect,
                case.radii,
                case.color,
                case.sigma
            ),
            reference::blurred_box(
                case.width,
                case.height,
                case.rect,
                case.radii,
                case.color,
                case.sigma
            ),
            "blurred case {index}"
        );
    }
    let odd = [
        f32::NAN,
        f32::INFINITY,
        f32::NEG_INFINITY,
        -0.0,
        1e-30,
        1e30,
    ];
    for (index, value) in odd.iter().enumerate() {
        let rects = [
            [*value, 2.0, 10.0, 12.0],
            [1.0, *value, 10.0, 12.0],
            [1.0, 2.0, *value, 12.0],
            [1.0, 2.0, 10.0, *value],
        ];
        for rect in rects {
            for radii in [[0.0; 4], [*value; 4], [3.0, *value, 0.0, 5.5]] {
                for sigma in [0.0, 2.5, *value] {
                    if !sigma.is_finite() || sigma > 1e3 {
                        continue;
                    }
                    assert_eq!(
                        c::blurred_box(16, 14, rect, radii, [200, 10, 60, 180], sigma),
                        reference::blurred_box(16, 14, rect, radii, [200, 10, 60, 180], sigma),
                        "odd case {index} {rect:?} {radii:?} {sigma}"
                    );
                }
            }
        }
    }
}

#[test]
fn composites_match_on_random_and_special_inputs() {
    let mut rng = Rng(SEED ^ 1);
    for index in 0..COMPOSITE_CASES {
        let case = composite_case(&mut rng);
        let mut expected = case.pixels.clone();
        reference::composite(
            &mut expected,
            case.width,
            case.height,
            case.stride,
            case.sigma,
            case.fill,
            &case.boxes,
        );
        let mut actual = case.pixels.clone();
        c::composite(
            &mut actual,
            case.width,
            case.height,
            case.stride,
            case.sigma,
            case.fill,
            &to_c(&case.boxes),
        );
        assert_eq!(actual, expected, "composite case {index}");
    }
    // Non-finite geometry where Rust stays bounded: fills and clips (no
    // shadow, whose mask would span the non-finite extent).
    let odd = [f32::NAN, f32::INFINITY, f32::NEG_INFINITY, -0.0];
    for value in odd {
        for slot in 0..4 {
            let mut rect = [2.0, 3.0, 20.0, 18.0];
            rect[slot] = value;
            let mut clip = [0.0, 0.0, 15.0, 15.0];
            clip[slot] = value;
            let boxes = [reference::PaintedBox {
                rect,
                radii: [value, 4.0, 0.0, 2.0],
                shadow: None,
                fill: Some([30, 60, 90, 120]),
                clip: Some(clip),
            }];
            let pixels: Vec<u8> = (0..24 * 20 * 4).map(|i| (i * 7 % 256) as u8).collect();
            let mut expected = pixels.clone();
            reference::composite(&mut expected, 24, 20, 96, 1.5, None, &boxes);
            let mut actual = pixels;
            c::composite(&mut actual, 24, 20, 96, 1.5, None, &to_c(&boxes));
            assert_eq!(actual, expected, "odd composite {value} at {slot}");
        }
    }
}

/// The digest of the reference outputs on the shared corpus, checked by the
/// C test after Rust is gone.
#[test]
fn reference_digest_is_recorded() {
    let mut digest = Fnv::new();
    for source in 0..=511_u32 {
        for alpha in 0..=256_u32 {
            for under in 0..=255_u8 {
                digest.bytes(&[reference::over_channel(source, alpha, under)]);
            }
        }
    }
    for step in 0..=4096_u32 {
        let sigma = step as f32 / 64.0;
        let sizes = reference::box_sizes(sigma);
        digest.word(sizes.len() as u64);
        for size in sizes {
            digest.word(size as u64);
        }
        digest.word(reference::blur_reach(sigma) as u64);
    }
    let mut rng = Rng(SEED);
    for _ in 0..BLURRED_CASES {
        let case = blurred_case(&mut rng);
        digest.bytes(&reference::blurred_box(
            case.width,
            case.height,
            case.rect,
            case.radii,
            case.color,
            case.sigma,
        ));
    }
    let mut rng = Rng(SEED ^ 1);
    for _ in 0..COMPOSITE_CASES {
        let mut case = composite_case(&mut rng);
        reference::composite(
            &mut case.pixels,
            case.width,
            case.height,
            case.stride,
            case.sigma,
            case.fill,
            &case.boxes,
        );
        digest.bytes(&case.pixels);
    }
    let text = format!("{:016x}\n", digest.0);
    let path =
        std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("../../pixels/tests/parity.digest");
    if std::env::var_os("PAM_PIXELS_WRITE_DIGEST").is_some() {
        std::fs::write(&path, &text).expect("digest written");
    }
    let recorded = std::fs::read_to_string(&path).expect("pixels/tests/parity.digest");
    assert_eq!(recorded, text, "recorded digest of the reference outputs");
}

/// Window-sized buffers: a dialog over its mask at Chromium's blur radii.
#[test]
fn large_composites_match() {
    let mut rng = Rng(SEED ^ 2);
    for index in 0..24 {
        let width = rng.int(120, 420) as usize;
        let height = rng.int(90, 300) as usize;
        let stride = width * 4 + rng.int(0, 16) as usize * 4;
        let pixels: Vec<u8> = (0..stride * height).map(|_| rng.byte()).collect();
        let sigma = rng.hundredths(0, 4000);
        let fill = (rng.int(0, 2) != 0).then(|| rng.color());
        let dialog = reference::PaintedBox {
            rect: [
                rng.hundredths(0, 8000),
                rng.hundredths(0, 6000),
                rng.hundredths(9000, 40000),
                rng.hundredths(7000, 28000),
            ],
            radii: rng.radii(),
            shadow: Some(reference::BoxShadow {
                offset: [rng.hundredths(-800, 800), rng.hundredths(-800, 2400)],
                blur: rng.hundredths(0, 8000),
                spread: rng.hundredths(-1000, 1000),
                color: rng.color(),
            }),
            fill: Some(rng.color()),
            clip: None,
        };
        let inner = reference::PaintedBox {
            rect: rng.rect(),
            radii: rng.radii(),
            shadow: None,
            fill: Some(rng.color()),
            clip: Some(dialog.rect),
        };
        let boxes = [dialog, inner];
        let mut expected = pixels.clone();
        reference::composite(&mut expected, width, height, stride, sigma, fill, &boxes);
        let mut actual = pixels;
        c::composite(
            &mut actual,
            width,
            height,
            stride,
            sigma,
            fill,
            &to_c(&boxes),
        );
        assert_eq!(actual, expected, "large composite {index}");
        let (w, h) = (width / 2, height / 2);
        assert_eq!(
            c::blurred_box(w, h, boxes[0].rect, boxes[0].radii, [9, 8, 7, 200], sigma),
            reference::blurred_box(w, h, boxes[0].rect, boxes[0].radii, [9, 8, 7, 200], sigma),
            "large blurred box {index}"
        );
    }
}
