//! Stage 5f parity: replays `media` … `endmedia` scripts (gen_media_cases.py)
//! against the images, drawings, web view and media controllers, and the
//! `m*` function cases against their pure helpers. driver_media.c prints the
//! same lines for the C core.

use std::path::PathBuf;
use std::sync::Arc;

use pam_desktop_ui::animator::{Animator, Owner, Timer, Timers};
use pam_desktop_ui::backdrop;
use pam_desktop_ui::backend::{
    DrawCommand, DrawPaint, DrawPathSegment, ImageFit, ImageSource, MediaEvent, MediaSource, Modifiers,
    PointerButton, PointerEvent, PointerPhase, WebSource, WebViewEvent,
};
use pam_desktop_ui::color::Color;
use pam_desktop_ui::context::{Ctx, HostCommand, OutEvent};
use pam_desktop_ui::drawing::{self, Drawings};
use pam_desktop_ui::geometry::{Point, Rect, Size};
use pam_desktop_ui::images::{ImageEnvironment, ImageInbound, Images};
use pam_desktop_ui::media::{self, Media, MediaEnvironment, MediaInbound};
use pam_desktop_ui::runtime::Inbox;
use pam_desktop_ui::scene::{Change, Scene};
use pam_desktop_ui::style::{BackdropBox, Radii, Shadow};
use pam_desktop_ui::webview::{self, WebViews};

use super::{T, W, mutation};

fn fit(f: ImageFit) -> u64 {
    match f {
        ImageFit::Cover => 0,
        ImageFit::Contain => 1,
        ImageFit::Fill => 2,
        ImageFit::Center => 3,
        ImageFit::Repeat => 4,
    }
}

fn f64_token(t: &mut T) -> f64 {
    f64::from_bits(u64::from_str_radix(t.tok(), 16).unwrap())
}

fn draw_command(w: &mut W, c: &DrawCommand) {
    w.0.push_str(">");
    match c {
        DrawCommand::Path {
            segments,
            fill,
            stroke,
            width,
        } => {
            w.w("path");
            w.u(segments.len() as u64);
            for s in segments {
                match s {
                    DrawPathSegment::Move(p) => {
                        w.w("M");
                        w.point(*p);
                    }
                    DrawPathSegment::Line(p) => {
                        w.w("L");
                        w.point(*p);
                    }
                    DrawPathSegment::Cubic {
                        control1,
                        control2,
                        to,
                    } => {
                        w.w("C");
                        w.point(*control1);
                        w.point(*control2);
                        w.point(*to);
                    }
                    DrawPathSegment::Close => w.w("Z"),
                }
            }
            match fill {
                None => w.none(),
                Some(DrawPaint::Solid(c)) => {
                    w.w("solid");
                    w.c(*c);
                }
                Some(DrawPaint::LinearGradient {
                    from,
                    to,
                    start,
                    end,
                }) => {
                    w.w("linear");
                    w.point(*from);
                    w.point(*to);
                    w.c(*start);
                    w.c(*end);
                }
            }
            w.oc(*stroke);
            w.f(*width);
        }
        DrawCommand::Text {
            text,
            baseline,
            font,
            color,
            align,
        } => {
            w.w("text");
            w.s(text);
            w.point(*baseline);
            w.s(&font.family);
            w.f(font.size);
            w.u(u64::from(font.weight));
            w.b(font.italic);
            w.s(&font.features);
            w.c(*color);
            w.u(*align as u64);
        }
        DrawCommand::Rect {
            rect,
            radius,
            color,
        } => {
            w.w("rect");
            w.rect(*rect);
            w.f(*radius);
            w.c(*color);
        }
        DrawCommand::Circle {
            center,
            radius,
            color,
        } => {
            w.w("circle");
            w.point(*center);
            w.f(*radius);
            w.c(*color);
        }
        DrawCommand::Line {
            from,
            to,
            width,
            color,
        } => {
            w.w("line");
            w.point(*from);
            w.point(*to);
            w.f(*width);
            w.c(*color);
        }
        DrawCommand::Stroke {
            points,
            width,
            color,
            erase,
        } => {
            w.w("stroke");
            w.u(points.len() as u64);
            for p in points {
                w.point(*p);
            }
            w.f(*width);
            w.c(*color);
            w.b(*erase);
        }
        DrawCommand::PushGroup { clip } => {
            w.w("push");
            w.rect(*clip);
        }
        DrawCommand::PopGroup => w.w("pop"),
        DrawCommand::Bitmap {
            size,
            scale_x,
            scale_y,
        } => {
            w.w("bitmap");
            w.size(*size);
            w.f(*scale_x);
            w.f(*scale_y);
        }
    }
    w.end();
}

/// What a backend receives for a host command, one line each.
fn command(w: &mut W, c: &HostCommand) {
    match c {
        HostCommand::LoadImage {
            key,
            source,
            max_dimension,
        } => {
            w.0.push_str(">");
            w.w("load");
            w.u(*key);
            match source {
                ImageSource::Bytes(bytes) => {
                    w.w("b");
                    w.y(bytes);
                }
                ImageSource::File(path) => {
                    w.w("f");
                    w.s(path.to_str().unwrap_or("?"));
                }
            }
            w.ou(max_dimension.map(u64::from));
            w.end();
        }
        HostCommand::ReleaseImage(key) => {
            w.0.push_str(">");
            w.w("release");
            w.u(*key);
            w.end();
        }
        HostCommand::SetImage { id, content } => {
            w.0.push_str(">");
            w.w("image");
            w.u(*id);
            match content {
                None => w.none(),
                Some(c) => {
                    w.u(c.key);
                    w.u(fit(c.fit));
                    w.oc(c.tint);
                    w.oc(c.overlay);
                    w.insets(c.insets);
                    w.f(c.opacity);
                }
            }
            w.end();
        }
        HostCommand::SetMedia { id, state } => {
            w.0.push_str(">");
            w.w("media");
            w.u(*id);
            match &state.source {
                None => {
                    w.u(0);
                    w.s("");
                }
                Some(MediaSource::Url(url)) => {
                    w.u(1);
                    w.s(url);
                }
                Some(MediaSource::File(path)) => {
                    w.u(2);
                    w.s(path.to_str().unwrap_or("?"));
                }
            }
            w.b(state.playing);
            w.u(u64::from(state.seek.0));
            w.d(state.seek.1);
            w.b(state.controls);
            w.b(state.looping);
            w.b(state.muted);
            w.f(state.volume);
            w.f(state.rate);
            w.u(fit(state.fit));
            w.end();
        }
        HostCommand::SetWebView { id, state } => {
            w.0.push_str(">");
            w.w("web");
            w.u(*id);
            match &state.source {
                WebSource::None => {
                    w.u(0);
                    w.s("");
                }
                WebSource::Url(url) => {
                    w.u(1);
                    w.s(url);
                }
                WebSource::Html(html) => {
                    w.u(2);
                    w.s(html);
                }
            }
            w.u(u64::from(state.stop));
            w.b(state.javascript);
            w.b(state.dom_storage);
            w.s(&state.user_agent);
            w.s(&state.injected_script);
            w.b(state.inline_media);
            w.u(state.allowed_hosts.len() as u64);
            for host in &state.allowed_hosts {
                w.s(host);
            }
            w.b(state.scroll_enabled);
            w.end();
        }
        HostCommand::SetDrawing { id, commands } => {
            w.0.push_str(">");
            w.w("drawing");
            w.u(*id);
            w.u(commands.len() as u64);
            w.end();
            for c in commands {
                draw_command(w, c);
            }
        }
        _ => {
            w.0.push_str("> other");
            w.end();
        }
    }
}

fn change_line(w: &mut W, change: &Change) {
    match change {
        Change::Created(id, kind) => {
            w.w("C");
            w.u(*id);
            w.u(u64::from(*kind as u8));
        }
        Change::Removed(id, kind) => {
            w.w("R");
            w.u(*id);
            w.u(u64::from(*kind as u8));
        }
        Change::Updated(id, key) => {
            w.w("U");
            w.u(*id);
            w.u(u64::from(*key as u16));
        }
        Change::Motion { id, .. } => {
            w.w("M");
            w.u(*id);
        }
        Change::Style { id, key, .. } => {
            w.w("S");
            w.u(*id);
            w.u(u64::from(*key as u16));
        }
        Change::Children(id) => {
            w.w("H");
            w.u(*id);
        }
        Change::Frame(id) => {
            w.w("F");
            w.u(*id);
        }
    }
}

struct World {
    scene: Scene,
    animator: Animator,
    timers: Timers,
    events: Vec<OutEvent>,
    commands: Vec<HostCommand>,
    now_ms: u64,
    viewport: Size,
    reduced_motion: bool,
    images: Images,
    drawings: Drawings,
    media: Media,
    web_views: WebViews,
}

macro_rules! ctx {
    ($world:expr) => {
        Ctx {
            scene: &mut $world.scene,
            animator: &mut $world.animator,
            timers: &mut $world.timers,
            events: &mut $world.events,
            commands: &mut $world.commands,
            now_ms: $world.now_ms,
            viewport: $world.viewport,
            reduced_motion: $world.reduced_motion,
        }
    };
}

impl World {
    /// The runtime's follow-ups: natural sizes to the canvases, posters to
    /// the images, then the scene changes to every controller.
    fn settle(&mut self, w: &mut W) {
        for _ in 0..2 {
            for (id, size) in self.images.take_natural_sizes() {
                w.0.push_str("> natural");
                w.u(id);
                match size {
                    Some(s) => w.size(s),
                    None => w.none(),
                }
                w.end();
                let mut ctx = ctx!(self);
                self.drawings.set_natural_size(&mut ctx, id, size);
            }
            for (id, hidden) in self.media.take_poster_changes() {
                w.0.push_str("> poster");
                w.u(id);
                w.b(hidden);
                w.end();
                let mut ctx = ctx!(self);
                self.images.set_suppressed(&mut ctx, id, hidden);
            }
        }
        let changes = self.scene.take_changes();
        if !changes.is_empty() {
            w.0.push_str("> changes");
            for change in &changes {
                change_line(w, change);
            }
            w.end();
        }
        for change in changes {
            let mut ctx = ctx!(self);
            self.images.on_change(&mut ctx, change);
            self.drawings.on_change(&mut ctx, change);
            self.media.on_change(&mut ctx, change);
            self.web_views.on_change(&mut ctx, change);
        }
    }

    fn output(&mut self, w: &mut W) {
        for event in std::mem::take(&mut self.events) {
            w.0.push_str("> event");
            w.u(event.node);
            w.u(u64::from(event.kind));
            w.y(&event.payload);
            w.end();
        }
        for c in std::mem::take(&mut self.commands) {
            command(w, &c);
        }
    }
}

pub(super) fn media_script(lines: &[&str], w: &mut W) {
    let root = PathBuf::from(std::env::var("PD_MEDIA_SANDBOX").unwrap_or_else(|_| String::from("/nonexistent")));
    let inbox = Inbox::new(|| {});
    let mut world = World {
        scene: Scene::new(),
        animator: Animator::new(),
        timers: Timers::default(),
        events: Vec::new(),
        commands: Vec::new(),
        now_ms: 0,
        viewport: Size::new(800.0, 600.0),
        reduced_motion: false,
        images: Images::new(ImageEnvironment {
            cache_root: root.join("cache/pam-images-v1"),
            files_root: root.join("data/pam-files"),
            assets: root.join("assets"),
            client: None,
            inbox: Arc::clone(&inbox),
            allow_insecure: false,
        }),
        drawings: Drawings::default(),
        media: Media::new(MediaEnvironment {
            cache_root: root.join("cache/pam-media-v1"),
            files_root: root.join("data/pam-files"),
            assets: root.join("assets"),
            client: None,
            inbox: Arc::clone(&inbox),
        }),
        web_views: WebViews::default(),
    };
    let mut i = 0;
    while i < lines.len() {
        let mut t = T(lines[i].split_whitespace());
        i += 1;
        let op = t.tok();
        w.0.push_str("op ");
        w.0.push_str(op);
        w.end();
        let world = &mut world;
        match op {
            "apply" => {
                let n = t.u64() as usize;
                let batch = lines[i..i + n]
                    .iter()
                    .map(|line| mutation(&mut T(line.split_whitespace())))
                    .collect();
                i += n;
                world.scene.apply(batch);
            }
            "env" => world.scene.environment.scale = t.f32(),
            "now" => world.now_ms = t.u64(),
            "viewport" => world.viewport = Size::new(t.f32(), t.f32()),
            "reduced" => world.reduced_motion = t.u64() == 1,
            "commit" => {
                let mut ctx = ctx!(world);
                world.images.after_commit(&mut ctx);
                world.drawings.after_commit(&mut ctx);
                for (id, size) in world.images.take_natural_sizes() {
                    w.0.push_str("> natural");
                    w.u(id);
                    match size {
                        Some(s) => w.size(s),
                        None => w.none(),
                    }
                    w.end();
                    world.drawings.set_natural_size(&mut ctx, id, size);
                }
                world.web_views.after_commit(&mut ctx);
                world.media.after_commit(&mut ctx);
            }
            "tick" => {
                let now = world.now_ms;
                for sample in world.animator.tick(now) {
                    let mut ctx = ctx!(world);
                    match sample.owner {
                        Owner::Image(id) => {
                            w.0.push_str("> sample image");
                            w.u(id);
                            w.f(sample.value);
                            w.b(sample.finished);
                            w.end();
                            world.images.on_sample(&mut ctx, id, sample.value);
                        }
                        Owner::MediaBar(id) => {
                            w.0.push_str("> sample bar");
                            w.u(id);
                            w.f(sample.value);
                            w.b(sample.finished);
                            w.end();
                            world.media.on_bar_sample(&mut ctx, id, sample.value);
                        }
                        _ => {
                            w.0.push_str("> sample other");
                            w.end();
                        }
                    }
                }
            }
            "due" => {
                let has_position = t.u64() == 1;
                let position = f64_token(&mut t);
                let duration = f64_token(&mut t);
                let now = world.now_ms;
                for timer in world.timers.take_due(now) {
                    let mut ctx = ctx!(world);
                    match timer {
                        Timer::MediaProgress(id) | Timer::MediaRelease(id) => {
                            w.0.push_str(if matches!(timer, Timer::MediaProgress(_)) {
                                "> due progress"
                            } else {
                                "> due release"
                            });
                            w.u(id);
                            w.end();
                            world.media.on_timer(&mut ctx, timer, has_position.then_some((position, duration)));
                        }
                        Timer::WebViewTimeout(id) => {
                            w.0.push_str("> due web");
                            w.u(id);
                            w.end();
                            world.web_views.on_timer(&mut ctx, id);
                        }
                        _ => {
                            w.0.push_str("> due other");
                            w.end();
                        }
                    }
                }
            }
            "img_loaded" => {
                let key = t.u64();
                let size = Size::new(t.f32(), t.f32());
                let mut ctx = ctx!(world);
                world.images.loaded(&mut ctx, key, size);
            }
            "img_failed" => {
                let key = t.u64();
                let message = t.string();
                let mut ctx = ctx!(world);
                world.images.failed(&mut ctx, key, &message);
            }
            "img_fetched" => {
                let key = t.u64();
                let result = if t.u64() == 1 {
                    if t.tok() == "b" {
                        Ok(ImageSource::Bytes(Arc::from(t.bytes())))
                    } else {
                        Ok(ImageSource::File(PathBuf::from(t.string())))
                    }
                } else {
                    Err(t.string())
                };
                let mut ctx = ctx!(world);
                world.images.on_inbound(&mut ctx, ImageInbound::Fetched { key, result });
            }
            "img_progress" => {
                let key = t.u64();
                let (loaded, total) = (t.u64(), t.u64());
                let mut ctx = ctx!(world);
                world.images.on_inbound(&mut ctx, ImageInbound::Progress { key, loaded, total });
            }
            "img_purge" => {
                let mut ctx = ctx!(world);
                world.images.purge_idle(&mut ctx);
            }
            "media_event" => {
                let id = t.u64();
                let event = match t.tok() {
                    "ready" => MediaEvent::Ready {
                        width: t.u64() as u32,
                        height: t.u64() as u32,
                        duration: f64_token(&mut t),
                    },
                    "rendered" => MediaEvent::Rendered,
                    "buffering" => MediaEvent::Buffering(t.u64() == 1),
                    "ended" => MediaEvent::Ended,
                    "failed" => MediaEvent::Failed(t.string()),
                    _ => MediaEvent::Playing(t.u64() == 1),
                };
                let mut ctx = ctx!(world);
                world.media.on_event(&mut ctx, id, event);
            }
            "media_stored" => {
                let (node, ticket) = (t.u64(), t.u64());
                let result = if t.u64() == 1 {
                    let path = PathBuf::from(t.string());
                    Ok((path, t.u64()))
                } else {
                    Err(t.string())
                };
                let mut ctx = ctx!(world);
                world.media.on_inbound(&mut ctx, MediaInbound::Stored { node, ticket, result });
            }
            "media_progress" => {
                let (node, ticket, loaded, total) = (t.u64(), t.u64(), t.u64(), t.u64());
                let mut ctx = ctx!(world);
                world.media.on_inbound(
                    &mut ctx,
                    MediaInbound::Progress {
                        node,
                        ticket,
                        loaded,
                        total,
                    },
                );
            }
            "media_scroll" => world.media.on_scroll(),
            "media_evaluate" => {
                let mut ctx = ctx!(world);
                world.media.evaluate(&mut ctx);
            }
            "web_event" => {
                let id = t.u64();
                let event = match t.tok() {
                    "loaded" => WebViewEvent::Loaded { url: t.string() },
                    "failed" => WebViewEvent::Failed(t.string()),
                    "blocked" => WebViewEvent::Blocked { url: t.string() },
                    _ => WebViewEvent::Message {
                        message: t.string(),
                        url: t.string(),
                    },
                };
                let mut ctx = ctx!(world);
                world.web_views.on_event(&mut ctx, id, event);
            }
            "pointer" => {
                let phase = match t.u64() {
                    0 => PointerPhase::Down,
                    1 => PointerPhase::Up,
                    2 => PointerPhase::Move,
                    3 => PointerPhase::Cancel,
                    _ => PointerPhase::Leave,
                };
                let button = match t.u64() {
                    0 => PointerButton::Primary,
                    1 => PointerButton::Secondary,
                    _ => PointerButton::Middle,
                };
                let position = Point::new(t.f32(), t.f32());
                let pointer = PointerEvent {
                    window: 0,
                    phase,
                    position,
                    button,
                    modifiers: Modifiers::default(),
                    click_count: 1,
                    time_ms: t.u64(),
                };
                let mut ctx = ctx!(world);
                let handled = world.drawings.on_pointer(&mut ctx, pointer);
                w.0.push_str("> handled");
                w.b(handled);
                w.end();
            }
            "draw_flush" => {
                let mut ctx = ctx!(world);
                world.drawings.flush(&mut ctx);
            }
            "draw_cancel" => {
                let mut ctx = ctx!(world);
                let handled = world.drawings.cancel(&mut ctx);
                w.0.push_str("> handled");
                w.b(handled);
                w.end();
            }
            other => panic!("bad media op {other}"),
        }
        world.output(w);
        world.settle(w);
        world.output(w);
    }
}

/// FNV-1a 64 of a pixel buffer.
fn fnv(bytes: &[u8]) -> u64 {
    let mut hash = 0xcbf2_9ce4_8422_2325_u64;
    for byte in bytes {
        hash ^= u64::from(*byte);
        hash = hash.wrapping_mul(0x0100_0000_01b3);
    }
    hash
}

/// Pixels both sides derive from a seed (xorshift64), opaque.
fn pixels(width: usize, height: usize, stride: usize, seed: u64) -> Vec<u8> {
    let mut state = seed | 1;
    let mut out = vec![0_u8; stride * (height - 1) + width * 4];
    for (index, byte) in out.iter_mut().enumerate() {
        state ^= state << 13;
        state ^= state >> 7;
        state ^= state << 17;
        *byte = if index % 4 == 3 { 255 } else { (state >> 24) as u8 };
    }
    out
}

fn color_token(t: &mut T) -> Option<Color> {
    let token = t.tok();
    (token != "-").then(|| {
        let v = u32::from_str_radix(token, 16).unwrap();
        Color::rgba((v >> 24) as u8, (v >> 16) as u8, (v >> 8) as u8, v as u8)
    })
}

/// The `m*` function cases; false for other ops.
pub(super) fn function_case(op: &str, t: &mut T, w: &mut W) -> bool {
    match op {
        "mcanvas" => {
            let commands = drawing::parse_canvas(&t.string());
            w.u(commands.len() as u64);
            w.end();
            for c in &commands {
                draw_command(w, c);
            }
            w.0.push_str("<");
        }
        "mcomposite" => {
            let (width, height, pad) = (t.u64() as usize, t.u64() as usize, t.u64() as usize);
            let stride = width * 4 + pad;
            let sigma = t.f32();
            let fill = color_token(t);
            let count = t.u64();
            let mut boxes = Vec::new();
            for _ in 0..count {
                let rect = Rect::new(t.f32(), t.f32(), t.f32(), t.f32());
                let radii = Radii {
                    top_left: t.f32(),
                    top_right: t.f32(),
                    bottom_right: t.f32(),
                    bottom_left: t.f32(),
                };
                let shadow = (t.u64() == 1).then(|| Shadow {
                    offset: Point::new(t.f32(), t.f32()),
                    blur: t.f32(),
                    spread: t.f32(),
                    color: color_token(t).unwrap_or(Color::rgba(0, 0, 0, 0)),
                    inset: t.u64() == 1,
                });
                let fill = color_token(t);
                let clip = (t.u64() == 1).then(|| Rect::new(t.f32(), t.f32(), t.f32(), t.f32()));
                boxes.push(BackdropBox {
                    rect,
                    radii,
                    shadow,
                    fill,
                    clip,
                });
            }
            let scale = t.f32();
            let seed = t.u64();
            let mut buffer = pixels(width, height, stride, seed);
            backdrop::composite(&mut buffer, width, height, stride, sigma, fill, &boxes, scale);
            w.0.push_str(&format!(" {:016x}", fnv(&buffer)));
        }
        "mskia" => {
            let source = color_token(t).unwrap();
            let under = color_token(t).unwrap();
            w.c(backdrop::skia_over(source, under));
        }
        "mboxes" => {
            for size in backdrop::box_sizes(t.f32()) {
                w.u(size as u64);
            }
        }
        "mhost" => match webview::host_of(&t.string()) {
            Some(host) => w.s(&host),
            None => w.none(),
        },
        "mallowed" => {
            let count = t.u64();
            let hosts: Vec<String> = (0..count).map(|_| t.string()).collect();
            let url = t.string();
            w.b(webview::navigation_allowed(&hosts, &url));
            w.s(&webview::blocked_message(&url));
        }
        "mclock" => {
            w.s(&media::format_clock(f64_token(t)));
        }
        _ => return false,
    }
    true
}
