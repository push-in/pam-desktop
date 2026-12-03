// Stage 5d sessions: interaction, gestures, scrolling, motion and the
// animator driven like runtime.rs routes them, over one scene. Mirrored by
// tests/parity/controllers.inc.c.
//
// Script lines (between "session" and "endsession"):
//   env <reduced 0|1> <dark 0|1> <viewport w> <viewport h>
//   apply N + N mutation lines        t <now ms>
//   ptr <phase> <x> <y> <button> <shift> <ctrl> <alt> <meta> <clicks>
//   wheel <x> <y> <dx> <dy> <ctrl>    magnify|rotate <x> <y> <phase> <value>
//   key <pressed> <repeat> <S:name> <shift> <ctrl> <alt> <meta>
//   focus <id> <0|1>   scroll <id> <x> <y>   dark <0|1>   tick   wake   flush   out   query

use super::*;
use pam_desktop_ui::animator::{Animator, Owner, Timer, Timers};
use pam_desktop_ui::backend::{
    GesturePhase, KeyEvent, Modifiers, PointerButton, PointerEvent, PointerPhase,
};
use pam_desktop_ui::context::{Ctx, HostCommand, OutEvent};
use pam_desktop_ui::gestures::{Gestures, Outcome};
use pam_desktop_ui::interaction::Interaction;
use pam_desktop_ui::motion::Motion;
use pam_desktop_ui::scrolling::Scrolling;

struct Session {
    scene: Scene,
    animator: Animator,
    timers: Timers,
    events: Vec<OutEvent>,
    commands: Vec<HostCommand>,
    now: u64,
    viewport: Size,
    reduced: bool,
    interaction: Interaction,
    gestures: Gestures,
    scrolling: Scrolling,
    motion: Motion,
}

macro_rules! ctx {
    ($s:expr) => {
        Ctx {
            scene: &mut $s.scene,
            animator: &mut $s.animator,
            timers: &mut $s.timers,
            events: &mut $s.events,
            commands: &mut $s.commands,
            now_ms: $s.now,
            viewport: $s.viewport,
            reduced_motion: $s.reduced,
        }
    };
}

fn owner(w: &mut W, owner: Owner) {
    let (kind, node, detail) = match owner {
        Owner::Navigation(id) => (0, id, 0),
        Owner::ModalBackdrop(id) => (1, id, 0),
        Owner::ModalContent(id) => (2, id, 0),
        Owner::Press(id) => (3, id, 0),
        Owner::Transition(id, p) => (4, id, motion_index(p)),
        Owner::Style(id, slot) => (5, id, u64::from(slot)),
        Owner::Motion(id, slot) => (6, id, u64::from(slot)),
        Owner::Control(id) => (7, id, 0),
        Owner::Scroll(id) => (8, id, 0),
        Owner::Image(id) => (9, id, 0),
        Owner::Toast => (10, 0, 0),
        Owner::SharedFlight => (11, 0, 0),
        Owner::Marquee(id) => (12, id, 0),
        Owner::SheetDrag(id) => (13, id, 0),
        Owner::MediaBar(id) => (14, id, 0),
        Owner::Gesture(id) => (15, id, 0),
        Owner::GesturePose(id) => (16, id, 0),
    };
    w.u(kind);
    w.u(node);
    w.u(detail);
}

fn timer(w: &mut W, timer: Timer) {
    let (kind, node) = match timer {
        Timer::DragScroll => (0, 0),
        Timer::LongPress(id) => (1, id),
        Timer::DeferredPress(id) => (2, id),
        Timer::PressIn(id) => (3, id),
        Timer::InputDebounce(id) => (4, id),
        Timer::ListWindow(id) => (5, id),
        Timer::ScrollRest(id) => (6, id),
        Timer::RefreshFallback(id) => (7, id),
        Timer::MediaProgress(id) => (8, id),
        Timer::MediaRelease(id) => (9, id),
        Timer::WebViewTimeout(id) => (10, id),
        Timer::ErrorRecovery => (11, 0),
        Timer::ToastDismiss => (12, 0),
        Timer::GestureHold => (13, 0),
        Timer::GestureIdle => (14, 0),
        Timer::Marquee(id) => (15, id),
        Timer::Script => (16, 0),
        Timer::TerminalFrame(id) => (17, id),
        Timer::TerminalResize(id) => (18, id),
    };
    w.u(kind);
    w.u(node);
}

fn modifiers(t: &mut T) -> Modifiers {
    Modifiers {
        shift: t.u64() == 1,
        control: t.u64() == 1,
        alt: t.u64() == 1,
        meta: t.u64() == 1,
    }
}

fn gesture_phase(value: u64) -> GesturePhase {
    match value {
        0 => GesturePhase::Begin,
        1 => GesturePhase::Update,
        2 => GesturePhase::End,
        _ => GesturePhase::Cancel,
    }
}

impl Session {
    /// runtime.rs `settle`, for the controllers of this stage.
    fn settle(&mut self) {
        for _ in 0..8 {
            let changes = self.scene.take_changes();
            if changes.is_empty() {
                break;
            }
            let mut ctx = ctx!(self);
            for change in changes {
                if let Change::Removed(id, _) = change {
                    ctx.animator.forget(id);
                }
                self.interaction.on_change(&mut ctx, change);
                self.motion.on_change(&mut ctx, change);
                self.scrolling.on_change(&mut ctx, change);
                self.gestures.on_change(&mut ctx, change);
            }
            self.motion.after_commit(&mut ctx);
            self.scrolling.after_commit(&mut ctx);
            self.gestures.after_commit(&mut ctx);
        }
    }

    fn pointer(&mut self, pointer: PointerEvent, w: &mut W) {
        let mut ctx = ctx!(self);
        let outcome = self.gestures.on_pointer(&mut ctx, pointer);
        w.w("ptr");
        match outcome {
            Outcome::Ignored => {
                w.u(0);
                let a = self.interaction.on_pointer(&mut ctx, pointer);
                action(w, a);
            }
            Outcome::Recognised => {
                w.u(1);
                let cancel = PointerEvent {
                    phase: PointerPhase::Cancel,
                    ..pointer
                };
                let a = self.interaction.on_pointer(&mut ctx, cancel);
                action(w, a);
            }
            Outcome::Consumed => w.u(2),
        }
        w.end();
    }

    fn key(&mut self, key: &KeyEvent, w: &mut W) {
        w.w("key");
        let mut ctx = ctx!(self);
        if key.pressed
            && !matches!(
                key.key.as_str(),
                "Shift" | "Control" | "Alt" | "Meta" | "AltGraph" | "CapsLock"
            )
        {
            self.interaction.set_keyboard_modality(&mut ctx, true);
        }
        if key.pressed && self.interaction.capture_key(&mut ctx, key) {
            w.w("captured");
            w.end();
            return;
        }
        if key.pressed && !key.repeat && self.scrolling.on_key(&mut ctx, key) {
            w.w("refresh");
            w.end();
            return;
        }
        self.interaction.report_key(&mut ctx, key);
        let a = self.interaction.on_key(&mut ctx, key);
        action(w, a);
        w.end();
    }

    fn tick(&mut self, w: &mut W) {
        let samples = self.animator.tick(self.now);
        w.w("tick");
        let mut ctx = ctx!(self);
        for sample in samples {
            owner(w, sample.owner);
            w.f(sample.value);
            w.b(sample.finished);
            match sample.owner {
                Owner::Press(id) => self.interaction.on_press_sample(&mut ctx, id, sample.value),
                Owner::Scroll(id) => self.scrolling.on_sample(&mut ctx, id, sample.value),
                Owner::Gesture(id) => {
                    self.gestures
                        .on_sample(&mut ctx, id, sample.value, sample.finished)
                }
                Owner::GesturePose(id) => {
                    self.gestures
                        .on_pose_sample(&mut ctx, id, sample.value, sample.finished)
                }
                Owner::Transition(..) | Owner::Motion(..) | Owner::Style(..) => self
                    .motion
                    .on_sample(&mut ctx, sample.owner, sample.value, sample.finished),
                _ => {}
            }
        }
        w.end();
    }

    fn wake(&mut self, w: &mut W) {
        let due = self.timers.take_due(self.now);
        w.w("wake");
        let mut ctx = ctx!(self);
        for t in due {
            timer(w, t);
            match t {
                Timer::GestureIdle => self.gestures.on_idle(&mut ctx),
                Timer::GestureHold => {
                    let held = self.gestures.on_hold(&mut ctx);
                    w.b(held);
                    if held {
                        let cancel = PointerEvent {
                            window: 0,
                            phase: PointerPhase::Cancel,
                            position: Point::ZERO,
                            button: PointerButton::Primary,
                            modifiers: Modifiers::default(),
                            click_count: 1,
                            time_ms: ctx.now_ms,
                        };
                        let a = self.interaction.on_pointer(&mut ctx, cancel);
                        action(w, a);
                    }
                }
                Timer::ScrollRest(_) | Timer::ListWindow(_) | Timer::RefreshFallback(_) => {
                    self.scrolling.on_timer(&mut ctx, t)
                }
                _ => self.interaction.on_timer(&mut ctx, t),
            }
        }
        w.end();
    }

    /// Events, host commands (fed back like a backend would), timers and focus.
    fn out(&mut self, w: &mut W) {
        w.w("events");
        for event in std::mem::take(&mut self.events) {
            w.u(event.node);
            w.u(u64::from(event.kind));
            w.y(&event.payload);
        }
        w.end();
        w.w("commands");
        let commands = std::mem::take(&mut self.commands);
        for command in &commands {
            match command {
                HostCommand::Focus(id) => {
                    w.w("focus");
                    w.ou(*id);
                }
                HostCommand::ScrollTo {
                    id,
                    offset,
                    animated,
                } => {
                    w.w("scrollto");
                    w.u(*id);
                    w.point(*offset);
                    w.b(*animated);
                }
                HostCommand::BeginWindowDrag => w.w("windowdrag"),
                _ => w.w("other"),
            }
        }
        w.end();
        for command in commands {
            let mut ctx = ctx!(self);
            match command {
                HostCommand::Focus(Some(id)) => self.interaction.on_focus(&mut ctx, id, true),
                HostCommand::Focus(None) => {
                    if let Some(id) = self.interaction.focused() {
                        self.interaction.on_focus(&mut ctx, id, false);
                    }
                }
                HostCommand::ScrollTo { id, offset, .. } => {
                    if ctx.scene.node(id).is_some() {
                        self.scrolling.on_scroll(&mut ctx, id, offset);
                    }
                }
                _ => {}
            }
        }
        self.settle();
        w.w("timers");
        w.ou(self.timers.next_deadline());
        let mut ids: Vec<NodeId> = self.scene.nodes().map(|node| node.id).collect();
        ids.sort_unstable();
        for id in ids {
            for t in [
                Timer::LongPress(id),
                Timer::DeferredPress(id),
                Timer::PressIn(id),
                Timer::ListWindow(id),
                Timer::ScrollRest(id),
                Timer::RefreshFallback(id),
            ] {
                if self.timers.is_pending(t) {
                    timer(w, t);
                }
            }
        }
        w.b(self.timers.is_pending(Timer::GestureHold));
        w.b(self.timers.is_pending(Timer::GestureIdle));
        w.b(self.animator.is_idle());
        w.ou(self.interaction.focused());
        w.end();
    }
}

pub fn session(lines: &[&str], w: &mut W) {
    let mut s = Session {
        scene: Scene::new(),
        animator: Animator::new(),
        timers: Timers::default(),
        events: Vec::new(),
        commands: Vec::new(),
        now: 0,
        viewport: Size::new(800.0, 600.0),
        reduced: false,
        interaction: Interaction::new(false),
        gestures: Gestures::default(),
        scrolling: Scrolling::default(),
        motion: Motion::default(),
    };
    let mut rec = Rec::default();
    let echo = std::env::var_os("PD_ECHO").is_some();
    let mut i = 0;
    while i < lines.len() {
        if echo && !lines[i].starts_with("m ") {
            w.0.push_str("# ");
            w.0.push_str(lines[i]);
            w.0.push('\n');
        }
        let mut t = T(lines[i].split_whitespace());
        i += 1;
        match t.tok() {
            "env" => {
                s.reduced = t.u64() == 1;
                s.interaction = Interaction::new(t.u64() == 1);
                s.viewport = Size::new(t.f32(), t.f32());
            }
            "apply" => {
                let n = t.u64() as usize;
                let batch: Vec<Mutation> = lines[i..i + n]
                    .iter()
                    .map(|line| mutation(&mut T(line.split_whitespace())))
                    .collect();
                i += n;
                s.scene.apply(batch);
                s.settle();
            }
            "t" => s.now = t.u64(),
            "dark" => {
                s.interaction.dark = t.u64() == 1;
                let mut ctx = ctx!(s);
                s.interaction.refresh_defaults(&mut ctx);
                s.settle();
            }
            "ptr" => {
                let phase = match t.u64() {
                    0 => PointerPhase::Down,
                    1 => PointerPhase::Up,
                    2 => PointerPhase::Move,
                    3 => PointerPhase::Cancel,
                    _ => PointerPhase::Leave,
                };
                let position = Point::new(t.f32(), t.f32());
                let button = match t.u64() {
                    0 => PointerButton::Primary,
                    1 => PointerButton::Secondary,
                    _ => PointerButton::Middle,
                };
                let modifiers = modifiers(&mut t);
                let click_count = t.u64() as u8;
                let pointer = PointerEvent {
                    window: 0,
                    phase,
                    position,
                    button,
                    modifiers,
                    click_count,
                    time_ms: s.now,
                };
                s.pointer(pointer, w);
                s.settle();
            }
            "wheel" => {
                let position = Point::new(t.f32(), t.f32());
                let delta = Point::new(t.f32(), t.f32());
                let control = t.u64() == 1;
                let mut ctx = ctx!(s);
                let taken = if control {
                    s.gestures.on_wheel_zoom(&mut ctx, position, delta.y)
                } else {
                    s.scrolling.on_wheel(&mut ctx, position, delta)
                };
                w.w("wheel");
                w.b(taken);
                w.end();
                s.settle();
            }
            op @ ("magnify" | "rotate") => {
                let position = Point::new(t.f32(), t.f32());
                let phase = gesture_phase(t.u64());
                let value = t.f32();
                let mut ctx = ctx!(s);
                if op == "magnify" {
                    s.gestures.on_magnify(&mut ctx, position, phase, value);
                } else {
                    s.gestures.on_rotate(&mut ctx, position, phase, value);
                }
                s.settle();
            }
            "key" => {
                let pressed = t.u64() == 1;
                let repeat = t.u64() == 1;
                let key = t.string();
                let modifiers = modifiers(&mut t);
                let event = KeyEvent {
                    window: 0,
                    pressed,
                    key,
                    modifiers,
                    repeat,
                };
                s.key(&event, w);
                s.settle();
            }
            "focus" => {
                let id = t.u64();
                let focused = t.u64() == 1;
                let mut ctx = ctx!(s);
                s.interaction.on_focus(&mut ctx, id, focused);
                s.settle();
            }
            "scroll" => {
                let id = t.u64();
                let offset = Point::new(t.f32(), t.f32());
                let mut ctx = ctx!(s);
                s.scrolling.on_scroll(&mut ctx, id, offset);
                s.settle();
            }
            "tick" => {
                s.tick(w);
                s.settle();
            }
            "wake" => {
                s.wake(w);
                s.settle();
            }
            "flush" => {
                let mut ctx = ctx!(s);
                s.interaction.flush(&mut ctx);
                s.gestures.flush(&mut ctx);
                s.scrolling.flush(&mut ctx);
                s.scene.flush(&mut rec, 0);
            }
            "out" => s.out(w),
            "query" => query(w, &s.scene),
            other => panic!("bad session op {other}"),
        }
        if !rec.0 .0.is_empty() {
            w.0.push_str(&rec.0 .0);
            rec.0 .0.clear();
        }
    }
}
