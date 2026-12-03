//! Replays the stage 5h chrome parity cases (core/tests/chrome/gen_cases.py)
//! against the Rust toasts, marquees, error overlay, inspector and observers,
//! on a real scene flushed to a recording backend, and prints one block per
//! case. driver.c prints the same for the C controllers; the outputs must be
//! byte-identical.
#![allow(dead_code, unused_imports)]

use std::fmt::Write as _;
use std::io::{Read, Write as _};
use std::str::SplitWhitespace;

use pam_desktop_ui::accessibility::{Accessibility, Action as A11yAction};
use pam_desktop_ui::animator::{Animator, MotionProperty, Owner, Timer, Timers};
use pam_desktop_ui::backend::{
    AlertConfig, Backend, ImageContent, ImageKey, ImageSource, InputConfig, Modifiers, NodeId,
    PointerButton, PointerEvent, PointerPhase, ScrollConfig, TextContent, TextGeometry, ViewClass,
    WindowConfig, WindowId, WindowMetrics,
};
use pam_desktop_ui::color::Color;
use pam_desktop_ui::context::{Ctx, HostCommand, OutEvent};
use pam_desktop_ui::error_overlay::{Effect, ErrorOverlay};
use pam_desktop_ui::geometry::{Affine, Insets, Point, Rect, Size};
use pam_desktop_ui::i18n;
use pam_desktop_ui::inspector::{Inspector, describe};
use pam_desktop_ui::marquee::Marquees;
use pam_desktop_ui::observers::Observers;
use pam_desktop_ui::props::{PropMap, Props};
use pam_desktop_ui::scene::{
    Action, Change, Dirty, IdMap, LayerOverride, LayerSlot, MotionValues, Scene, StyleLayer,
    StyleValue, TRANSITION_STYLES,
};
use pam_desktop_ui::shell::{
    Cursor, FileDialogConfig, MenuNode, NotificationConfig, Shortcut, TrayConfig, WindowCommand,
    WindowState,
};
use pam_desktop_ui::style::{
    self, BackdropBox, Decoration, Gradient, GradientShape, LayerState, RadialExtent, Radii,
    Shadow,
};
use pam_desktop_ui::text::{self, TextBlock, TextMetrics, TextSource};
use pam_desktop_ui::toast::Toasts;
use pam_desktop_ui::wire::{Layout, Mutation, Node, NodeKind, PropKey, PropValue};
use pam_desktop_ui::wiremap::{self, WireMap, WireMapError, WireValue};

include!("copied_5a.rs");

/// The typesetter both sides use: half an em per character, one line unless
/// the width wraps it, fixed f32 arithmetic.
fn fake_measure(block: &TextBlock, width: f32) -> TextMetrics {
    let mut units = 0_u64;
    let mut size = 14.0_f32;
    for (index, run) in block.runs.iter().enumerate() {
        units += run.text.chars().count() as u64;
        if index == 0 {
            size = run.font.size;
        }
    }
    let advance = size * 0.5;
    let total = units as f32 * advance;
    let (mut lines, used) = if !width.is_finite() || total <= width || advance <= 0.0 {
        (1_u32, total)
    } else {
        let per_line = ((width / advance) as u64).max(1);
        (
            units.div_ceil(per_line) as u32,
            per_line as f32 * advance,
        )
    };
    if block.max_lines > 0 && lines > block.max_lines {
        lines = block.max_lines;
    }
    let line_height = if block.line_height > 0.0 {
        block.line_height
    } else {
        size * 1.25
    };
    TextMetrics {
        width: used,
        height: lines as f32 * line_height,
        first_baseline: size,
        line_count: lines,
    }
}

struct World {
    scene: Scene,
    animator: Animator,
    timers: Timers,
    events: Vec<OutEvent>,
    commands: Vec<HostCommand>,
    now: u64,
    viewport: Size,
    reduced: bool,
    toasts: Toasts,
    marquees: Marquees,
    overlay: ErrorOverlay,
    inspector: Inspector,
    observers: Observers,
    rec: Rec,
}

macro_rules! ctx {
    ($w:expr) => {
        Ctx {
            scene: &mut $w.scene,
            animator: &mut $w.animator,
            timers: &mut $w.timers,
            events: &mut $w.events,
            commands: &mut $w.commands,
            now_ms: $w.now,
            viewport: $w.viewport,
            reduced_motion: $w.reduced,
        }
    };
}

impl World {
    fn new() -> Self {
        Self {
            scene: Scene::new(),
            animator: Animator::new(),
            timers: Timers::default(),
            events: Vec::new(),
            commands: Vec::new(),
            now: 1000,
            viewport: Size::new(800.0, 600.0),
            reduced: false,
            toasts: Toasts::default(),
            marquees: Marquees::default(),
            overlay: ErrorOverlay::new(true),
            inspector: Inspector::default(),
            observers: Observers::default(),
            rec: Rec::default(),
        }
    }

    /// Routes the scene's changes to the controllers that watch them.
    fn route_changes(&mut self) {
        let changes = self.scene.take_changes();
        for change in changes {
            let mut ctx = ctx!(self);
            self.marquees.on_change(&mut ctx, change);
            let mut ctx = ctx!(self);
            self.observers.on_change(&mut ctx, change);
        }
    }

    fn host_overlays(&mut self) {
        let mut roots = Vec::new();
        roots.extend_from_slice(self.toasts.roots());
        roots.extend_from_slice(self.overlay.roots());
        roots.extend_from_slice(self.inspector.roots());
        self.scene.set_host_overlays(roots);
    }
}

fn timer_code(timer: Timer) -> (u64, u64) {
    match timer {
        Timer::ToastDismiss => (12, 0),
        Timer::Marquee(id) => (15, id),
        Timer::ErrorRecovery => (11, 0),
        other => panic!("unexpected timer {other:?}"),
    }
}

fn run_case(lines: &[&str], w: &mut W) {
    let mut world = World::new();
    let mut i = 0;
    while i < lines.len() {
        let mut t = T(lines[i].split_whitespace());
        i += 1;
        let op = t.tok();
        match op {
            "viewport" => world.viewport = Size::new(t.f32(), t.f32()),
            "now" => world.now = t.u64(),
            "reduced" => world.reduced = t.u64() == 1,
            "dev" => world.overlay = ErrorOverlay::new(t.u64() == 1),
            "locale" => i18n::set_locale(&t.string()),
            "apply" => {
                let n = t.u64() as usize;
                let batch: Vec<Mutation> = lines[i..i + n]
                    .iter()
                    .map(|line| mutation(&mut T(line.split_whitespace())))
                    .collect();
                i += n;
                world.scene.apply(batch);
                world.route_changes();
            }
            "evaluate" => {
                world.route_changes();
                let mut measure = fake_measure;
                let mut ctx = ctx!(world);
                world.marquees.evaluate(&mut ctx, &mut measure);
                let mut ctx = ctx!(world);
                world.observers.evaluate(&mut ctx);
            }
            "invalidate" => world.observers.invalidate(),
            "tick" => {
                let samples = world.animator.tick(world.now);
                for sample in samples {
                    w.0.push_str("s");
                    match sample.owner {
                        Owner::Toast => {
                            w.u(0);
                            let mut ctx = ctx!(world);
                            let changed =
                                world.toasts.on_sample(&mut ctx, sample.value, sample.finished);
                            w.f(sample.value);
                            w.b(sample.finished);
                            w.b(changed);
                        }
                        Owner::Marquee(id) => {
                            w.u(id);
                            let mut ctx = ctx!(world);
                            world
                                .marquees
                                .on_sample(&mut ctx, id, sample.value, sample.finished);
                            w.f(sample.value);
                            w.b(sample.finished);
                        }
                        other => panic!("unexpected owner {other:?}"),
                    }
                    w.end();
                }
            }
            "timers" => {
                let due = world.timers.take_due(world.now);
                for timer in due {
                    let (code, node) = timer_code(timer);
                    w.0.push_str("t");
                    w.u(code);
                    w.u(node);
                    match timer {
                        Timer::ToastDismiss => {
                            let mut ctx = ctx!(world);
                            let changed = world.toasts.dismiss(&mut ctx);
                            w.b(changed);
                        }
                        Timer::Marquee(id) => {
                            let mut ctx = ctx!(world);
                            world.marquees.on_timer(&mut ctx, id);
                        }
                        _ => {}
                    }
                    w.end();
                }
            }
            "toast" => {
                let request = WireMap::decode(&t.bytes()).expect("request");
                let mut measure = fake_measure;
                let mut ctx = ctx!(world);
                world.toasts.show(&mut ctx, &mut measure, &request);
            }
            "tdismiss" => {
                let mut ctx = ctx!(world);
                let changed = world.toasts.dismiss(&mut ctx);
                w.0.push_str("td");
                w.b(changed);
                w.end();
            }
            "tremove" => {
                let mut ctx = ctx!(world);
                world.toasts.remove(&mut ctx);
            }
            "report" => {
                let raw = t.string();
                w.0.push_str("r");
                match world.overlay.report(&raw) {
                    Some(delay) => {
                        w.b(true);
                        w.u(u64::from(delay));
                    }
                    None => w.b(false),
                }
                w.end();
            }
            "stopped" => world.overlay.worker_stopped(),
            "committed" => {
                let changed = world.overlay.frame_committed();
                w.0.push_str("c");
                w.b(changed);
                w.end();
            }
            "run" => {
                let effect = world.overlay.run(t.u64() as u16);
                w.0.push_str("x");
                match effect {
                    Effect::None => w.u(0),
                    Effect::Reload => w.u(1),
                    Effect::Copy(text) => {
                        w.u(2);
                        w.s(&text);
                    }
                }
                w.end();
            }
            "escape" => {
                let handled = world.overlay.escape();
                w.0.push_str("esc");
                w.b(handled);
                w.end();
            }
            "oreset" => world.overlay.reset(),
            "orebuild" => {
                let dark = t.u64() == 1;
                let mut measure = fake_measure;
                let mut ctx = ctx!(world);
                world.overlay.rebuild(&mut ctx, &mut measure, dark);
            }
            "otoggle" => world.inspector.toggle(),
            "ipointer" => {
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
                let event = PointerEvent {
                    window: 1,
                    phase,
                    position,
                    button,
                    modifiers: Modifiers::default(),
                    click_count: 1,
                    time_ms: world.now,
                };
                let rebuild = world.inspector.pointer(&world.scene, &event);
                w.0.push_str("ip");
                w.b(rebuild);
                w.ou(world.inspector.target());
                w.end();
            }
            "irebuild" => {
                let mut measure = fake_measure;
                let mut ctx = ctx!(world);
                world.inspector.rebuild(&mut ctx, &mut measure);
            }
            "describe" => {
                let id = t.u64();
                for line in describe(&world.scene, id) {
                    w.0.push_str("dl");
                    w.s(&line);
                    w.end();
                }
            }
            "state" => {
                w.0.push_str("st");
                w.b(world.overlay.is_visible());
                w.b(world.overlay.is_blocking());
                w.b(world.inspector.enabled());
                for roots in [
                    world.toasts.roots().to_vec(),
                    world.overlay.roots().to_vec(),
                    world.inspector.roots().to_vec(),
                ] {
                    w.u(roots.len() as u64);
                    for root in roots {
                        w.u(root);
                    }
                }
                w.b(world.animator.is_idle());
                w.ou(world.timers.next_deadline());
                w.end();
            }
            "flush" => {
                world.route_changes();
                world.host_overlays();
                world.scene.flush(&mut world.rec, 1);
                let text = std::mem::take(&mut world.rec.0.0);
                w.0.push_str(&text);
            }
            other => panic!("unknown op {other}"),
        }
        // Events for PHP, in order, after every step.
        for event in world.events.drain(..) {
            w.0.push_str("e");
            w.u(event.node);
            w.u(u64::from(event.kind));
            w.y(&event.payload);
            w.end();
        }
    }
}

fn main() {
    let mut input = String::new();
    std::io::stdin().read_to_string(&mut input).expect("stdin");
    let mut w = W::default();
    let lines: Vec<&str> = input.lines().collect();
    let mut i = 0;
    while i < lines.len() {
        let line = lines[i];
        i += 1;
        if line.is_empty() {
            continue;
        }
        assert!(line.starts_with("case "), "expected a case, got {line}");
        let start = i;
        while lines[i] != "end" {
            i += 1;
        }
        let body = &lines[start..i];
        i += 1;
        w.0.push_str(line);
        w.0.push('\n');
        run_case(body, &mut w);
        w.0.push_str("end\n");
    }
    std::io::stdout().write_all(w.0.as_bytes()).expect("stdout");
}
