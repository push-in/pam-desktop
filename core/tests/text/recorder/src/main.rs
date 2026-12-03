//! Replays the stage 5e parity cases (core/tests/text/gen_cases.py) against
//! the Rust render core (input_format, inputs, selection, textlayout) and
//! prints one block per case. The C driver (driver.c + harness.c) prints the
//! same format; the outputs must be byte-identical.

use std::fmt::Write as _;
use std::io::{Read, Write as _};
use std::str::SplitWhitespace;

use pam_desktop_ui::animator::{Animator, Timer, Timers};
use pam_desktop_ui::backend::{InputConfig, InputEvent};
use pam_desktop_ui::color::Color;
use pam_desktop_ui::context::{Ctx, HostCommand, OutEvent};
use pam_desktop_ui::geometry::Size;
use pam_desktop_ui::input_format::{Format, system_locale};
use pam_desktop_ui::inputs::Inputs;
use pam_desktop_ui::props::PropMap;
use pam_desktop_ui::scene::Scene;
use pam_desktop_ui::selection::TextSelection;
use pam_desktop_ui::text::{TextBlock, TextMetrics, utf16_len};
use pam_desktop_ui::textlayout::TextLayouts;
use pam_desktop_ui::wire::{Layout, Mutation, Node, NodeKind, PropKey, PropValue};

// ---- output -----------------------------------------------------------------------------

#[derive(Default)]
struct W(String);

impl W {
    fn w(&mut self, word: &str) {
        self.0.push_str(word);
    }
    fn hex(&mut self, bytes: &[u8]) {
        self.0.push(' ');
        if bytes.is_empty() {
            self.0.push('-');
            return;
        }
        for byte in bytes {
            let _ = write!(self.0, "{byte:02x}");
        }
    }
    fn s(&mut self, text: &str) {
        self.hex(text.as_bytes());
    }
    fn u(&mut self, value: u64) {
        let _ = write!(self.0, " {value}");
    }
    fn f(&mut self, value: f32) {
        let _ = write!(self.0, " {:08x}", value.to_bits());
    }
    fn b(&mut self, value: bool) {
        self.0.push_str(if value { " 1" } else { " 0" });
    }
    fn none(&mut self) {
        self.0.push_str(" N");
    }
    fn color(&mut self, color: Option<Color>) {
        match color {
            None => self.none(),
            Some(c) => {
                let argb = (u32::from(c.a) << 24)
                    | (u32::from(c.r) << 16)
                    | (u32::from(c.g) << 8)
                    | u32::from(c.b);
                let _ = write!(self.0, " {argb:08x}");
            }
        }
    }
    fn nl(&mut self) {
        self.0.push('\n');
    }
}

fn config(w: &mut W, c: &InputConfig) {
    w.s(&c.placeholder);
    w.color(c.placeholder_color);
    w.s(&c.font.family);
    w.f(c.font.size);
    w.u(u64::from(c.font.weight));
    w.b(c.font.italic);
    w.s(&c.font.features);
    w.color(c.color);
    w.u(c.align as u64);
    w.u(c.vertical as u64);
    w.f(c.insets.left);
    w.f(c.insets.top);
    w.f(c.insets.right);
    w.f(c.insets.bottom);
    w.f(c.letter_spacing);
    match c.line_height {
        Some(h) => w.f(h),
        None => w.none(),
    }
    w.b(c.antialiased);
    w.b(c.secure);
    w.b(c.editable);
    w.b(c.enabled);
    match c.max_length {
        Some(l) => w.u(u64::from(l)),
        None => w.none(),
    }
    w.u(c.purpose as u64);
    w.u(c.capitalization as u64);
    w.b(c.spellcheck);
    w.color(c.selection_color);
    w.color(c.caret_color);
    w.b(c.caret_hidden);
    w.b(c.context_menu_hidden);
    w.b(c.select_on_focus);
    w.b(c.submit_on_enter);
}

fn range(w: &mut W, range: Option<(u32, u32)>) {
    match range {
        None => w.none(),
        Some((s, e)) => {
            w.u(u64::from(s));
            w.u(u64::from(e));
        }
    }
}

// ---- input ------------------------------------------------------------------------------

struct T<'a>(SplitWhitespace<'a>);

fn unhex(text: &str) -> Vec<u8> {
    if text == "-" {
        return Vec::new();
    }
    (0..text.len() / 2)
        .map(|i| u8::from_str_radix(&text[2 * i..2 * i + 2], 16).unwrap())
        .collect()
}

impl<'a> T<'a> {
    fn tok(&mut self) -> &'a str {
        self.0.next().expect("token")
    }
    fn u64(&mut self) -> u64 {
        self.tok().parse().unwrap()
    }
    fn f32(&mut self) -> f32 {
        f32::from_bits(u32::from_str_radix(self.tok(), 16).unwrap())
    }
    fn text(&mut self) -> String {
        String::from_utf8(unhex(self.tok())).expect("utf-8")
    }
    fn value(&mut self) -> Option<PropValue> {
        let t = self.tok();
        if t == "N" {
            return None;
        }
        let (tag, rest) = t.split_at(2);
        let rest = if rest.is_empty() { "-" } else { rest };
        Some(match tag {
            "S:" => PropValue::String(String::from_utf8(unhex(rest)).unwrap()),
            "I:" => PropValue::Integer(rest.parse().unwrap()),
            "F:" => PropValue::Float(f64::from_bits(u64::from_str_radix(rest, 16).unwrap())),
            "B:" => PropValue::Boolean(rest == "1"),
            "Y:" => PropValue::Bytes(unhex(rest)),
            _ => panic!("bad value {t}"),
        })
    }
    fn props(&mut self) -> PropMap {
        let count = self.u64();
        let mut map = PropMap::new();
        for _ in 0..count {
            let key = PropKey::try_from(self.u64() as u16).expect("key");
            if let Some(value) = self.value() {
                map.insert(key, value);
            }
        }
        map
    }
    fn format(&mut self) -> Format {
        match self.tok() {
            "P" => Format::Pattern {
                pattern: self.text(),
                slot: char::from_u32(self.u64() as u32).unwrap(),
            },
            "C" => Format::Currency {
                prefix: self.text(),
                suffix: self.text(),
                decimals: self.u64() as u8,
                locale: self.text(),
            },
            "D" => Format::Decimal {
                prefix: self.text(),
                suffix: self.text(),
                minimum_decimals: self.u64() as u8,
                maximum_decimals: self.u64() as u8,
                locale: self.text(),
            },
            _ => Format::None,
        }
    }
}

fn mutation(line: &str) -> Mutation {
    let mut t = T(line.split_whitespace());
    assert_eq!(t.tok(), "m");
    match t.tok() {
        "create" => {
            let id = t.u64();
            let parent = t.u64();
            let index = t.u64() as u32;
            let kind = NodeKind::try_from(t.u64() as u8).expect("kind");
            Mutation::Create(Node {
                id,
                parent,
                index,
                kind,
                properties: t.props(),
            })
        }
        "remove" => Mutation::Remove { id: t.u64() },
        "update" => Mutation::Update {
            id: t.u64(),
            key: PropKey::try_from(t.u64() as u16).unwrap(),
            value: t.value(),
        },
        "move" => Mutation::Move {
            id: t.u64(),
            parent: t.u64(),
            index: t.u64() as u32,
        },
        "layout" => Mutation::Layout {
            id: t.u64(),
            frame: Layout {
                x: t.f32(),
                y: t.f32(),
                width: t.f32(),
                height: t.f32(),
            },
        },
        "root" => Mutation::SetRoot { id: t.u64() },
        other => panic!("bad mutation {other}"),
    }
}

// ---- world ------------------------------------------------------------------------------

#[derive(Default)]
struct World {
    scene: Scene,
    animator: Animator,
    timers: Timers,
    events: Vec<OutEvent>,
    commands: Vec<HostCommand>,
    inputs: Inputs,
    selection: TextSelection,
    layouts: TextLayouts,
    now_ms: u64,
}

macro_rules! ctx {
    ($w:expr) => {
        Ctx {
            scene: &mut $w.scene,
            animator: &mut $w.animator,
            timers: &mut $w.timers,
            events: &mut $w.events,
            commands: &mut $w.commands,
            now_ms: $w.now_ms,
            viewport: Size::new(800.0, 600.0),
            reduced_motion: false,
        }
    };
}

/// The fake typesetter both sides use (same f32 operations as harness.c).
fn fake_measure(block: &TextBlock, width: f32) -> TextMetrics {
    let mut units: u64 = 0;
    let (mut size, mut spacing) = (14.0_f32, 0.0_f32);
    for (i, run) in block.runs.iter().enumerate() {
        units += u64::from(utf16_len(&run.text));
        if i == 0 {
            size = run.font.size;
            spacing = run.letter_spacing;
        }
    }
    let advance = size * 0.5 + spacing;
    let raw = width / advance;
    let per_line: u64 = if raw.is_finite() && raw >= 1.0 {
        u64::from(raw as u32)
    } else {
        1
    };
    let mut lines = if units == 0 {
        1
    } else {
        (units + per_line - 1) / per_line
    };
    if block.max_lines > 0 && lines > u64::from(block.max_lines) {
        lines = u64::from(block.max_lines);
    }
    let line_height = if block.line_height > 0.0 {
        block.line_height
    } else {
        size * 1.25
    };
    let mut used = (units.min(per_line) as f32) * advance;
    if used > width {
        used = width;
    }
    TextMetrics {
        width: used,
        height: (lines as u32) as f32 * line_height,
        first_baseline: size,
        line_count: lines as u32,
    }
}

impl World {
    fn commit(&mut self) {
        for _ in 0..8 {
            let changes = self.scene.take_changes();
            if changes.is_empty() {
                break;
            }
            let mut ctx = ctx!(self);
            for change in changes {
                self.inputs.on_change(&mut ctx, change);
                self.selection.on_change(&mut ctx, change);
                self.layouts.on_change(&mut ctx, change);
            }
            self.inputs.after_commit(&mut ctx);
            self.inputs.retry_autofocus();
        }
    }

    fn drain(&mut self, w: &mut W) {
        for event in self.events.drain(..) {
            w.w("E");
            w.u(event.node);
            w.u(u64::from(event.kind));
            w.hex(&event.payload);
            w.nl();
        }
        for command in self.commands.drain(..) {
            match command {
                HostCommand::Focus(id) => {
                    w.w("C focus");
                    match id {
                        Some(id) => w.u(id),
                        None => w.none(),
                    }
                }
                HostCommand::InputConfig { id, config: c } => {
                    w.w("C config");
                    w.u(id);
                    config(w, &c);
                }
                HostCommand::InputText {
                    id,
                    text,
                    selection,
                } => {
                    w.w("C text");
                    w.u(id);
                    w.s(&text);
                    range(w, selection);
                }
                HostCommand::InputSelection { id, start, end } => {
                    w.w("C isel");
                    w.u(id);
                    w.u(u64::from(start));
                    w.u(u64::from(end));
                }
                HostCommand::SetTextSelection { id, range: r } => {
                    w.w("C tsel");
                    w.u(id);
                    range(w, r);
                }
                _ => w.w("C other"),
            }
            w.nl();
        }
        w.w("T");
        match self.timers.next_deadline() {
            Some(at) => w.u(at),
            None => w.none(),
        }
        w.nl();
    }
}

fn timer_parts(timer: Timer) -> (u64, u64) {
    match timer {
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
    }
}

fn run_case(lines: &[&str], w: &mut W) {
    let mut world = World::default();
    let mut i = 0;
    while i < lines.len() {
        let mut t = T(lines[i].split_whitespace());
        i += 1;
        let op = t.tok();
        let mut drain = true;
        match op {
            "ff" | "fe" | "fp" => {
                drain = false;
                let format = t.format();
                w.w(op);
                match op {
                    "ff" => {
                        let value = t.text();
                        w.s(&format.format(&value));
                    }
                    "fp" => {
                        let value = t.text();
                        w.s(&format.value_for_php(&value));
                    }
                    _ => {
                        let previous = t.text();
                        let proposed = t.text();
                        let caret = t.u64() as usize;
                        let (text, caret) = format.edit(&previous, &proposed, caret);
                        w.s(&text);
                        w.u(caret as u64);
                    }
                }
                w.nl();
            }
            "loc" => {
                drain = false;
                w.w("loc");
                w.s(&system_locale());
                w.nl();
            }
            "apply" => {
                drain = false;
                let n = t.u64() as usize;
                let batch: Vec<Mutation> = lines[i..i + n].iter().map(|l| mutation(l)).collect();
                i += n;
                world.scene.apply(batch);
            }
            "commit" => world.commit(),
            "now" => {
                drain = false;
                world.now_ms = t.u64();
            }
            "scale" => {
                drain = false;
                world.scene.environment.font_scale = t.f32();
            }
            "edit" => {
                let id = t.u64();
                let text = t.text();
                let start = t.u64() as u32;
                let end = t.u64() as u32;
                let mut ctx = ctx!(world);
                world.inputs.on_event(
                    &mut ctx,
                    id,
                    InputEvent::Edited {
                        text,
                        selection: (start, end),
                    },
                );
            }
            "selchange" => {
                let id = t.u64();
                let start = t.u64() as u32;
                let end = t.u64() as u32;
                let mut ctx = ctx!(world);
                world
                    .inputs
                    .on_event(&mut ctx, id, InputEvent::SelectionChanged { start, end });
            }
            "key" => {
                let id = t.u64();
                let key = t.text();
                let mut ctx = ctx!(world);
                world
                    .inputs
                    .on_event(&mut ctx, id, InputEvent::KeyPressed { key });
            }
            "submit" => {
                let id = t.u64();
                let mut ctx = ctx!(world);
                world.inputs.on_event(&mut ctx, id, InputEvent::Submitted);
            }
            "csize" => {
                let id = t.u64();
                let size = Size::new(t.f32(), t.f32());
                let mut ctx = ctx!(world);
                world
                    .inputs
                    .on_event(&mut ctx, id, InputEvent::ContentSizeChanged { size });
            }
            "focus" => {
                let id = t.u64();
                let focused = t.u64() != 0;
                let mut ctx = ctx!(world);
                let result = world.inputs.on_focus(&mut ctx, id, focused);
                w.w("focus");
                w.b(result);
                w.nl();
            }
            "tick" => {
                let due = world.timers.take_due(world.now_ms);
                w.w("due");
                for timer in &due {
                    let (kind, node) = timer_parts(*timer);
                    w.u(kind);
                    w.u(node);
                }
                w.nl();
                for timer in due {
                    if let Timer::InputDebounce(id) = timer {
                        let mut ctx = ctx!(world);
                        world.inputs.on_timer(&mut ctx, id);
                    }
                }
            }
            "flush" => {
                let mut ctx = ctx!(world);
                world.inputs.flush_before_press(&mut ctx);
            }
            "settext" => {
                let id = t.u64();
                let text = t.text();
                let mut ctx = ctx!(world);
                world.inputs.set_text(&mut ctx, id, &text);
            }
            "qinput" => {
                drain = false;
                let id = t.u64();
                w.w("qinput");
                w.b(world.inputs.is_focused(id));
                match world.inputs.text(id) {
                    Some(text) => w.s(text),
                    None => w.none(),
                }
                w.nl();
            }
            "pend" => {
                drain = false;
                let id = t.u64();
                w.w("pend");
                w.b(world.timers.is_pending(Timer::InputDebounce(id)));
                w.nl();
            }
            "retry" => {
                drain = false;
                world.inputs.retry_autofocus();
            }
            "starget" => {
                drain = false;
                let id = t.u64();
                w.w("starget");
                match TextSelection::target(&world.scene, id) {
                    Some(target) => w.u(target),
                    None => w.none(),
                }
                w.nl();
            }
            "sbegin" => {
                let id = t.u64();
                let index = t.u64() as u32;
                let clicks = t.u64() as u8;
                let extend = t.u64() != 0;
                let mut ctx = ctx!(world);
                world.selection.begin(&mut ctx, id, index, clicks, extend);
            }
            "sextend" => {
                let index = t.u64() as u32;
                let mut ctx = ctx!(world);
                world.selection.extend(&mut ctx, index);
            }
            "send" => world.selection.end(),
            "sall" => {
                let mut ctx = ctx!(world);
                world.selection.select_all(&mut ctx);
            }
            "sclear" => {
                let mut ctx = ctx!(world);
                world.selection.clear(&mut ctx);
            }
            "squery" => {
                drain = false;
                w.w("squery");
                match world.selection.node() {
                    Some(id) => w.u(id),
                    None => w.none(),
                }
                w.b(world.selection.is_dragging());
                match world.selection.text() {
                    Some(text) => w.s(&text),
                    None => w.none(),
                }
                w.nl();
            }
            "tleval" => {
                let mut measure = |block: &TextBlock, width: f32| fake_measure(block, width);
                let mut ctx = ctx!(world);
                world.layouts.evaluate(&mut ctx, &mut measure);
            }
            "tllistens" => {
                drain = false;
                let id = t.u64();
                let ctx = ctx!(world);
                let listens = TextLayouts::listens(&ctx, id);
                w.w("tllistens");
                w.b(listens);
                w.nl();
            }
            "tldown" => {
                let id = t.u64();
                let index = t.u64() as u32;
                let ctx = ctx!(world);
                let result = world.layouts.press_down(&ctx, id, index);
                w.w("tldown");
                w.b(result);
                w.nl();
            }
            "tlup" => {
                let has = t.u64() != 0;
                let id = t.u64();
                let index = t.u64() as u32;
                let mut ctx = ctx!(world);
                let result = world
                    .layouts
                    .press_up(&mut ctx, has.then_some((id, index)));
                w.w("tlup");
                w.b(result);
                w.nl();
            }
            "tlpressing" => {
                drain = false;
                w.w("tlpressing");
                w.b(world.layouts.is_pressing());
                w.nl();
            }
            other => panic!("bad op {other}"),
        }
        if drain {
            world.drain(w);
        }
    }
}

fn main() {
    let mut input = String::new();
    std::io::stdin().read_to_string(&mut input).unwrap();
    let lines: Vec<&str> = input.lines().filter(|l| !l.is_empty()).collect();
    let mut out = W::default();
    let stdout = std::io::stdout();
    let mut stdout = stdout.lock();
    let mut i = 0;
    while i < lines.len() {
        assert!(lines[i].starts_with("case "), "expected a case at line {}", i + 1);
        let start = i + 1;
        let mut end = start;
        while end < lines.len() && lines[end] != "end" {
            end += 1;
        }
        out.0.push_str(lines[i]);
        out.0.push('\n');
        run_case(&lines[start..end], &mut out);
        out.0.push_str("end\n");
        if out.0.len() > (1 << 20) {
            stdout.write_all(out.0.as_bytes()).unwrap();
            out.0.clear();
        }
        i = end + 1;
    }
    stdout.write_all(out.0.as_bytes()).unwrap();
}
