//! Presenter ops of the parity scene scripts (stage 5c): the same output as
//! `tests/parity/presenters.inc` prints for the C core.

use pam_desktop_ui::animator::{Animator, Owner, Timers};
use pam_desktop_ui::backend::{
    BackdropBoxes, MAIN_WINDOW, Modifiers, NodeId, PointerButton, PointerEvent, PointerPhase,
};
use pam_desktop_ui::context::{Ctx, HostCommand, OutEvent};
use pam_desktop_ui::geometry::{Point, Size};
use pam_desktop_ui::presenter::coverage::Coverage;
use pam_desktop_ui::presenter::header::Headers;
use pam_desktop_ui::presenter::modal::Modals;
use pam_desktop_ui::presenter::navigation::Navigation;
use pam_desktop_ui::presenter::shared::SharedElements;
use pam_desktop_ui::presenter::tabs::Tabs;
use pam_desktop_ui::scene::{Change, Scene};
use pam_desktop_ui::wire::NodeKind;

use crate::{T, W};

pub struct State {
    navigation: Navigation,
    headers: Headers,
    tabs: Tabs,
    modals: Modals,
    coverage: Coverage,
    shared: SharedElements,
    animator: Animator,
    timers: Timers,
    events: Vec<OutEvent>,
    commands: Vec<HostCommand>,
    now: u64,
    viewport: Size,
    reduced: bool,
    dark: bool,
}

impl Default for State {
    fn default() -> Self {
        Self {
            navigation: Navigation::default(),
            headers: Headers::default(),
            tabs: Tabs::default(),
            modals: Modals::default(),
            coverage: Coverage::default(),
            shared: SharedElements::default(),
            animator: Animator::new(),
            timers: Timers::default(),
            events: Vec::new(),
            commands: Vec::new(),
            now: 0,
            viewport: Size::new(400.0, 300.0),
            reduced: false,
            dark: false,
        }
    }
}

/// The index of an owner in the C `pd_owner_kind`.
fn owner_kind(owner: Owner) -> u64 {
    match owner {
        Owner::Navigation(_) => 0,
        Owner::ModalBackdrop(_) => 1,
        Owner::ModalContent(_) => 2,
        Owner::Press(_) => 3,
        Owner::Control(_) => 4,
        Owner::Scroll(_) => 5,
        Owner::Image(_) => 6,
        Owner::SheetDrag(_) => 7,
        Owner::MediaBar(_) => 8,
        Owner::Gesture(_) => 9,
        Owner::GesturePose(_) => 10,
        Owner::Marquee(_) => 11,
        Owner::SharedFlight => 12,
        Owner::Toast => 13,
        Owner::Transition(..) => 14,
        Owner::Motion(..) => 15,
        Owner::Style(..) => 16,
    }
}

macro_rules! ctx {
    ($p:expr, $scene:expr) => {
        Ctx {
            scene: $scene,
            animator: &mut $p.animator,
            timers: &mut $p.timers,
            events: &mut $p.events,
            commands: &mut $p.commands,
            now_ms: $p.now,
            viewport: $p.viewport,
            reduced_motion: $p.reduced,
        }
    };
}

fn roots(p: &State, w: &mut W) {
    let roots = p.shared.roots();
    w.w("roots");
    w.u(roots.len() as u64);
    for id in roots {
        w.u(*id);
    }
}

fn settle(p: &mut State, scene: &mut Scene, w: &mut W) {
    let mut flights_changed = false;
    let mut rounds = 0;
    for _ in 0..8 {
        let changes = scene.take_changes();
        if changes.is_empty() {
            break;
        }
        rounds += 1;
        let mut ctx = ctx!(p, scene);
        for change in changes {
            if let Change::Removed(id, _) = change {
                ctx.animator.forget(id);
            }
            p.navigation.on_change(&mut ctx, change);
            p.headers.on_change(&mut ctx, change);
            p.tabs.on_change(&mut ctx, change);
            p.modals.on_change(&mut ctx, change);
            p.coverage.on_change(&mut ctx, change);
        }
        p.navigation.after_commit(&mut ctx);
        if let Some((outgoing, incoming, pop, duration)) = p.navigation.take_started() {
            flights_changed |= p
                .shared
                .start(&mut ctx, outgoing, incoming, pop, duration);
        }
        p.headers.after_commit(&mut ctx, p.dark);
        p.tabs.after_commit(&mut ctx);
        p.modals.after_commit(&mut ctx);
        p.coverage.invalidate();
    }
    let mut ctx = ctx!(p, scene);
    p.coverage.evaluate(&mut ctx);
    w.u(rounds);
    w.b(flights_changed);
    roots(p, w);
}

fn tick(p: &mut State, scene: &mut Scene, w: &mut W) {
    let samples = p.animator.tick(p.now);
    let mut changed = false;
    let mut ctx = ctx!(p, scene);
    for sample in samples {
        w.w("s");
        w.u(owner_kind(sample.owner));
        w.u(sample.owner.node());
        w.f(sample.value);
        w.b(sample.finished);
        match sample.owner {
            Owner::Navigation(id) => {
                p.navigation
                    .on_sample(&mut ctx, id, sample.value, sample.finished);
                if sample.finished {
                    p.coverage.invalidate();
                }
            }
            Owner::ModalBackdrop(_) | Owner::ModalContent(_) => {
                p.modals
                    .on_sample(&mut ctx, sample.owner, sample.value, sample.finished);
            }
            Owner::SheetDrag(id) => p.modals.on_sheet_sample(&mut ctx, id, sample.value),
            Owner::SharedFlight => {
                changed |= p.shared.on_sample(&mut ctx, sample.value, sample.finished);
            }
            _ => {}
        }
    }
    w.w("changed");
    w.b(changed);
    w.b(p.animator.is_idle());
}

fn state(p: &State, scene: &Scene, w: &mut W) {
    for id in scene.nodes_in_order() {
        let Some(node) = scene.node(id) else {
            continue;
        };
        match node.kind {
            NodeKind::NavigationHost => {
                w.w("nav");
                w.u(id);
                w.ou(p.navigation.active_route(id));
                w.b(p.navigation.is_transitioning(id));
            }
            NodeKind::TabHost => {
                w.w("tab");
                w.u(id);
                w.ou(p.tabs.selected(id).map(u64::from));
            }
            NodeKind::Modal => {
                w.w("modal");
                w.u(id);
                w.b(p.modals.is_presented(id));
            }
            NodeKind::Input => {
                if let Some(host) = p.headers.search_host(id) {
                    w.w("search");
                    w.u(id);
                    w.u(host);
                }
            }
            _ => {}
        }
    }
    w.w("top");
    w.ou(p.modals.top());
    w.b(p.animator.is_idle());
    roots(p, w);
}

/// Returns false for an op that is not a presenter op.
pub fn op(p: &mut State, scene: &mut Scene, op: &str, t: &mut T, w: &mut W) -> bool {
    if !op.starts_with("p_") {
        return false;
    }
    w.0.push_str(op);
    match op {
        "p_env" => {
            p.now = t.u64();
            p.reduced = t.u64() == 1;
            p.dark = t.u64() == 1;
            scene.environment.backdrop_boxes = match t.u64() {
                1 => BackdropBoxes::Topmost,
                2 => BackdropBoxes::All,
                _ => BackdropBoxes::None,
            };
            p.viewport = Size::new(t.f32(), t.f32());
        }
        "p_locale" => pam_desktop_ui::i18n::set_locale(&t.string()),
        "p_settle" => settle(p, scene, w),
        "p_tick" => {
            p.now = t.u64();
            tick(p, scene, w);
        }
        "p_select" => {
            let host: NodeId = t.u64();
            let index = t.u64() as u32;
            let mut ctx = ctx!(p, scene);
            p.tabs.select(&mut ctx, host, index);
            p.coverage.invalidate();
        }
        "p_pointer" => {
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
                window: MAIN_WINDOW,
                phase,
                position,
                button,
                modifiers: Modifiers::default(),
                click_count: 1,
                time_ms: p.now,
            };
            let mut ctx = ctx!(p, scene);
            let result = p.modals.on_pointer(&mut ctx, pointer);
            w.i(match result {
                None => -1,
                Some(false) => 0,
                Some(true) => 1,
            });
        }
        "p_close_top" => {
            let mut ctx = ctx!(p, scene);
            let consumed = p.modals.request_close_top(&mut ctx);
            w.b(consumed);
        }
        "p_backdrop" => {
            let id = t.u64();
            let mut ctx = ctx!(p, scene);
            p.modals.backdrop_pressed(&mut ctx, id);
        }
        "p_scroll" => {
            let id = t.u64();
            let mut ctx = ctx!(p, scene);
            p.modals.on_scroll(&mut ctx, id);
        }
        "p_state" => state(p, scene, w),
        other => panic!("bad presenter op {other}"),
    }
    for event in p.events.drain(..) {
        w.w("ev");
        w.u(event.node);
        w.u(u64::from(event.kind));
        w.y(&event.payload);
    }
    w.end();
    true
}
