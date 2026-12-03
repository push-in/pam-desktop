//! Rust side of the Terminals controller parity check (stage 5g): runs a
//! `.ctl` script (core/tests/terminal/README.md, "Controller script format") against
//! `pam_desktop_ui::terminal::Terminals` on a test scene and prints what the
//! controller did: events for PHP, host commands (with the draw lists),
//! writes and resizes reaching the hub, notifications, timers. The C driver
//! (core/tests/terminal/controller/driver.c) prints the same for the port.
use std::cell::RefCell;
use std::fmt::Write as _;
use std::sync::{Arc, Mutex};

use pam_desktop_ui::animator::Timer;
use pam_desktop_ui::backend::{
    DrawCommand, KeyEvent, MAIN_WINDOW, Modifiers, PointerButton, PointerEvent, PointerPhase,
};
use pam_desktop_ui::color::Color;
use pam_desktop_ui::context::HostCommand;
use pam_desktop_ui::geometry::Point;
use pam_desktop_ui::modules::terminal::{TerminalChannel, TerminalHub, TerminalInput};
use pam_desktop_ui::terminal::{KeyOutcome, Terminals, paste};
use pam_desktop_ui::testing::Harness;
use pam_desktop_ui::text::{TextAlign, TextBlock, TextMetrics};
use pam_desktop_ui::wire::{Layout, Mutation, Node, NodeKind, PropKey, PropValue};

type Log = Arc<Mutex<String>>;

struct Input {
    channel: String,
    log: Log,
}

impl TerminalInput for Input {
    fn write(&self, bytes: &[u8]) -> bool {
        let _ = writeln!(self.log.lock().unwrap(), "hub write {} {}", self.channel, quoted(bytes));
        true
    }

    fn resize(&self, cols: u16, rows: u16) -> bool {
        let _ = writeln!(self.log.lock().unwrap(), "hub resize {} {cols} {rows}", self.channel);
        true
    }
}

fn quoted(data: &[u8]) -> String {
    let mut out = String::from("\"");
    for &byte in data {
        if (0x20..0x7f).contains(&byte) && byte != b'\\' && byte != b'"' {
            out.push(byte as char);
        } else {
            let _ = write!(out, "\\x{byte:02x}");
        }
    }
    out.push('"');
    out
}

fn hex(value: f32) -> String {
    format!("{:08x}", value.to_bits())
}

fn argb(color: Color) -> String {
    format!("#{:08x}", color.to_argb())
}

fn unescape(text: &str) -> Vec<u8> {
    let source = text.as_bytes();
    let mut out = Vec::with_capacity(source.len());
    let mut index = 0;
    while index < source.len() {
        let byte = source[index];
        if byte != b'\\' || index + 1 >= source.len() {
            out.push(byte);
            index += 1;
            continue;
        }
        let next = source[index + 1];
        index += 2;
        match next {
            b'e' => out.push(0x1b),
            b'n' => out.push(b'\n'),
            b'r' => out.push(b'\r'),
            b't' => out.push(b'\t'),
            b'a' => out.push(0x07),
            b'b' => out.push(0x08),
            b'0' => out.push(0),
            b's' => out.push(b' '),
            b'\\' => out.push(b'\\'),
            b'x' if index + 2 <= source.len() => {
                let digits = std::str::from_utf8(&source[index..index + 2]).unwrap_or("00");
                out.push(u8::from_str_radix(digits, 16).unwrap_or(0));
                index += 2;
            }
            other => {
                out.push(b'\\');
                out.push(other);
            }
        }
    }
    out
}

fn text_arg(text: &str) -> String {
    String::from_utf8_lossy(&unescape(text)).into_owned()
}

fn modifiers(text: &str) -> Modifiers {
    Modifiers {
        shift: text.contains('s'),
        control: text.contains('c'),
        alt: text.contains('a'),
        meta: text.contains('m'),
    }
}

/// The measure every run uses: `M` advances 0.55 em, lines are 1.3 em.
fn fake_measure(block: &TextBlock, max_width: f32, log: &mut String) -> TextMetrics {
    let run = &block.runs[0];
    let count = run.text.chars().count() as f32;
    let _ = writeln!(
        log,
        "measure {} {} {} {} {} {}",
        quoted(run.font.family.as_bytes()),
        hex(run.font.size),
        run.font.weight,
        u8::from(run.font.italic),
        quoted(run.font.features.as_bytes()),
        hex(max_width)
    );
    TextMetrics {
        width: count * run.font.size * 0.55,
        height: run.font.size * 1.3,
        first_baseline: run.font.size * 1.05,
        line_count: 1,
    }
}

fn print_commands(commands: &[HostCommand], out: &mut String) {
    for command in commands {
        match command {
            HostCommand::Focus(id) => {
                let _ = writeln!(out, "cmd focus {}", id.map_or("-".to_owned(), |id| id.to_string()));
            }
            HostCommand::SetDrawing { id, commands } => {
                let _ = writeln!(out, "cmd drawing {id} {}", commands.len());
                for draw in commands {
                    match draw {
                        DrawCommand::Rect { rect, radius, color } => {
                            let _ = writeln!(
                                out,
                                "  rect {} {} {} {} {} {}",
                                hex(rect.x),
                                hex(rect.y),
                                hex(rect.width),
                                hex(rect.height),
                                hex(*radius),
                                argb(*color)
                            );
                        }
                        DrawCommand::Text { text, baseline, font, color, align } => {
                            let _ = writeln!(
                                out,
                                "  text {} {} {} {} {} {} {} {} {} {}",
                                quoted(text.as_bytes()),
                                hex(baseline.x),
                                hex(baseline.y),
                                quoted(font.family.as_bytes()),
                                hex(font.size),
                                font.weight,
                                u8::from(font.italic),
                                quoted(font.features.as_bytes()),
                                argb(*color),
                                u8::from(*align != TextAlign::Start)
                            );
                        }
                        other => {
                            let _ = writeln!(out, "  other {other:?}");
                        }
                    }
                }
            }
            other => {
                let _ = writeln!(out, "cmd other {other:?}");
            }
        }
    }
}

fn number<T: std::str::FromStr + Default>(args: &[&str], index: usize) -> T {
    args.get(index).and_then(|text| text.parse().ok()).unwrap_or_default()
}

fn kind(name: &str) -> NodeKind {
    match name {
        "Terminal" => NodeKind::Terminal,
        "Text" => NodeKind::Text,
        _ => NodeKind::View,
    }
}

fn main() {
    let path = std::env::args().nth(1).expect("usage: terminals <script.ctl>");
    let script = std::fs::read_to_string(&path).expect("script");
    let log: Log = Arc::new(Mutex::new(String::new()));
    let hub: &'static TerminalHub = Box::leak(Box::new(TerminalHub::new()));
    let notified: Arc<Mutex<Vec<u64>>> = Arc::new(Mutex::new(Vec::new()));
    let notify_log = Arc::clone(&log);
    let notify_list = Arc::clone(&notified);
    let mut terminals = Terminals::new(
        hub,
        Arc::new(move |id| {
            let _ = writeln!(notify_log.lock().unwrap(), "notify {id}");
            notify_list.lock().unwrap().push(id);
        }),
    );
    let mut harness = Harness::with_tree(&[]);
    let mut channels: Vec<(String, Arc<TerminalChannel>)> = Vec::new();
    let mut pending: Vec<Mutation> = Vec::new();
    let mut siblings: std::collections::HashMap<u64, u32> = std::collections::HashMap::new();
    let measure_log = RefCell::new(String::new());
    let mut out = String::new();
    let mut focused: Option<u64> = None;

    for line in script.lines() {
        let line = line.trim_end_matches('\r');
        if line.is_empty() || line.starts_with('#') {
            continue;
        }
        let _ = writeln!(out, "> {line}");
        let (op, rest) = line.split_once(' ').unwrap_or((line, ""));
        let args: Vec<&str> = rest.split_whitespace().collect();
        let events_before = harness.events.len();
        harness.commands.clear();
        let mut measure = |block: &TextBlock, max_width: f32| {
            fake_measure(block, max_width, &mut measure_log.borrow_mut())
        };
        match op {
            "root" => pending.push(Mutation::SetRoot { id: number(&args, 0) }),
            "create" => {
                let id: u64 = number(&args, 0);
                let parent: u64 = number(&args, 1);
                let index = siblings.entry(parent).or_insert(0);
                pending.push(Mutation::Create(Node {
                    id,
                    parent,
                    index: *index,
                    kind: kind(args.get(2).copied().unwrap_or("View")),
                    properties: Default::default(),
                }));
                *index += 1;
            }
            "prop" => {
                let id: u64 = number(&args, 0);
                let key = PropKey::try_from(number::<u16>(&args, 1)).expect("key");
                let value = match args.get(2).copied().unwrap_or("-") {
                    "i" => Some(PropValue::Integer(number(&args, 3))),
                    "f" => Some(PropValue::Float(number(&args, 3))),
                    "b" => Some(PropValue::Boolean(number::<u8>(&args, 3) != 0)),
                    "s" => {
                        let text = rest.splitn(4, ' ').nth(3).unwrap_or("");
                        Some(PropValue::String(text_arg(text)))
                    }
                    _ => None,
                };
                pending.push(Mutation::Update { id, key, value });
            }
            "layout" => pending.push(Mutation::Layout {
                id: number(&args, 0),
                frame: Layout {
                    x: number(&args, 1),
                    y: number(&args, 2),
                    width: number(&args, 3),
                    height: number(&args, 4),
                },
            }),
            "remove" => pending.push(Mutation::Remove { id: number(&args, 0) }),
            "scale" => harness.scene.environment.scale = number(&args, 0),
            "settle" => {
                harness.scene.apply(std::mem::take(&mut pending));
                harness.settle(|ctx, change| terminals.on_change(ctx, change));
                terminals.evaluate(&mut harness.ctx(), &mut measure);
            }
            "evaluate" => terminals.evaluate(&mut harness.ctx(), &mut measure),
            "register" => {
                let channel = args.first().copied().unwrap_or("").to_owned();
                let input = Arc::new(Input {
                    channel: channel.clone(),
                    log: Arc::clone(&log),
                });
                match hub.register(&channel, input) {
                    Some(handle) => channels.push((channel, handle)),
                    None => out.push_str("= refused\n"),
                }
            }
            "output" => {
                let channel = args.first().copied().unwrap_or("");
                let data = unescape(rest.split_once(' ').map_or("", |(_, data)| data));
                if let Some((_, handle)) = channels.iter().find(|(name, _)| name == channel) {
                    let delivered = handle.output(&data);
                    let _ = writeln!(log.lock().unwrap(), "= delivered {}", u8::from(delivered));
                }
            }
            "exit" => {
                let channel = args.first().copied().unwrap_or("");
                let status = args.get(1).and_then(|text| text.parse::<i64>().ok());
                hub.unregister(channel, status);
                channels.retain(|(name, _)| name != channel);
            }
            "deliver" => {
                let ids = std::mem::take(&mut *notified.lock().unwrap());
                for id in ids {
                    terminals.on_output(&mut harness.ctx(), id);
                }
            }
            "time" => {
                harness.now_ms = number(&args, 0);
                let now = harness.now_ms;
                for timer in harness.timers.take_due(now) {
                    let _ = writeln!(out, "fire {timer:?}");
                    terminals.on_timer(&mut harness.ctx(), timer);
                }
            }
            "focus" => {
                let id: u64 = number(&args, 0);
                let on = number::<u8>(&args, 1) != 0;
                focused = if on { Some(id) } else { None };
                terminals.on_focus(&mut harness.ctx(), id, on);
            }
            "pointer" => {
                let phase = match args.first().copied().unwrap_or("") {
                    "down" => PointerPhase::Down,
                    "up" => PointerPhase::Up,
                    "move" => PointerPhase::Move,
                    "cancel" => PointerPhase::Cancel,
                    _ => PointerPhase::Leave,
                };
                let button = match number::<u8>(&args, 3) {
                    1 => PointerButton::Secondary,
                    2 => PointerButton::Middle,
                    _ => PointerButton::Primary,
                };
                let pointer = PointerEvent {
                    window: MAIN_WINDOW,
                    phase,
                    position: Point::new(number(&args, 1), number(&args, 2)),
                    button,
                    modifiers: Modifiers::default(),
                    click_count: number(&args, 4),
                    time_ms: harness.now_ms,
                };
                let used = terminals.on_pointer(&mut harness.ctx(), pointer);
                let _ = writeln!(out, "= {}", u8::from(used));
            }
            "wheel" => {
                let used = terminals.on_wheel(
                    &mut harness.ctx(),
                    Point::new(number(&args, 0), number(&args, 1)),
                    Point::new(number(&args, 2), number(&args, 3)),
                );
                let _ = writeln!(out, "= {}", u8::from(used));
            }
            "key" => {
                let name = text_arg(args.first().copied().unwrap_or(""));
                let key = KeyEvent {
                    window: MAIN_WINDOW,
                    pressed: number::<u8>(&args, 2) != 0,
                    key: name,
                    modifiers: modifiers(args.get(1).copied().unwrap_or("-")),
                    repeat: false,
                };
                let target = if args.get(3).copied() == Some("-") { None } else { focused };
                match terminals.on_key(&mut harness.ctx(), target, &key) {
                    KeyOutcome::Ignored => out.push_str("= ignored\n"),
                    KeyOutcome::Handled => out.push_str("= handled\n"),
                    KeyOutcome::Copy(text) => {
                        let _ = writeln!(out, "= copy {}", quoted(text.as_bytes()));
                    }
                    KeyOutcome::Paste { channel, bracketed } => {
                        let _ = writeln!(out, "= paste {channel} {}", u8::from(bracketed));
                    }
                }
            }
            "text" => {
                let id: u64 = number(&args, 0);
                let text = text_arg(rest.split_once(' ').map_or("", |(_, text)| text));
                terminals.on_text(&mut harness.ctx(), id, &text);
            }
            "paste" => {
                let channel = args.first().copied().unwrap_or("");
                let bracketed = number::<u8>(&args, 1) != 0;
                let text = text_arg(rest.splitn(3, ' ').nth(2).unwrap_or(""));
                paste(hub, channel, &text, bracketed);
            }
            "grid" => {
                let id: u64 = number(&args, 0);
                match terminals.grid(id) {
                    Some((cols, rows)) => {
                        let _ = writeln!(out, "= grid {cols} {rows}");
                    }
                    None => out.push_str("= grid -\n"),
                }
            }
            _ => {
                let _ = writeln!(out, "? unknown op");
            }
        }
        out.push_str(&std::mem::take(&mut *measure_log.borrow_mut()));
        out.push_str(&std::mem::take(&mut *log.lock().unwrap()));
        for event in &harness.events[events_before..] {
            let mut payload = String::new();
            for byte in &event.payload {
                let _ = write!(payload, "{byte:02x}");
            }
            let _ = writeln!(out, "ev {} {} x{payload}", event.node, event.kind);
        }
        print_commands(&harness.commands, &mut out);
        let ids: Vec<u64> = harness.scene.nodes().map(|node| node.id).collect();
        let mut timers = Vec::new();
        for id in ids {
            for timer in [Timer::TerminalFrame(id), Timer::TerminalResize(id)] {
                if harness.timers.is_pending(timer) {
                    timers.push(format!("{timer:?}"));
                }
            }
        }
        timers.sort();
        let _ = writeln!(
            out,
            "timers [{}] next {}",
            timers.join(" "),
            harness.timers.next_deadline().map_or("-".to_owned(), |at| at.to_string())
        );
    }
    print!("{out}");
}
