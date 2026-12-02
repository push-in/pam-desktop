//! `.pdt` traces of the render core (docs/trace-format.md). Temporary: the
//! harness that proves the C port (stages 3, 5, 6, 8, 9 of
//! docs/rustless-plan.md) and goes away with the Rust code.
//!
//! - Recording (`PAM_DESKTOP_TRACE=<file>` in a backend's `run`): every
//!   `Backend` call (with its answer), every message to the worker, and
//!   every input the runtime consumes (drains, backend events, inbox
//!   batches) in the order the runtime consumed them.
//! - Driving (`driver::drive`): the runtime with a scripted backend and no
//!   worker process; inputs come from a trace instead of the queues, the
//!   clock is the one of the recorded drains, backend answers are the
//!   recorded ones (or a deterministic fake). Its output is a trace again.
//! - Replaying (`replay::apply`): the `Backend` calls of a trace played
//!   into a real backend, for pixel comparisons.
//!
//! The hooks below cost one relaxed atomic load when no trace is active.

pub mod backend;
pub mod codec;
pub mod driver;
pub mod replay;
pub mod types;

use std::cell::{Cell, RefCell};
use std::collections::{HashMap, VecDeque};
use std::io::Write;
use std::sync::atomic::{AtomicBool, Ordering};
use std::time::Instant;

use codec::{Hex, Pdt, Reader, Writer};

use crate::backend::{BackendEvent, WindowConfig};
use crate::runtime::Inbound;
use crate::worker::WorkerMessage;

static ACTIVE: AtomicBool = AtomicBool::new(false);

thread_local! {
    static STATE: RefCell<Option<State>> = const { RefCell::new(None) };
    /// The frozen clock of a trace (milliseconds since the runtime started).
    static CLOCK: Cell<Option<u64>> = const { Cell::new(None) };
}

/// What a trace records about the runtime's configuration.
#[derive(Clone, Debug, PartialEq)]
pub struct Header {
    pub window: WindowConfig,
    pub platform: String,
    pub development: bool,
    pub app_version: String,
    pub build_number: String,
    pub launch_url: Option<String>,
    /// Where `asset://` paths resolve (the backend sees it).
    pub assets: std::path::PathBuf,
}

impl Header {
    #[must_use]
    pub fn of(config: &crate::runtime::RuntimeConfig) -> Self {
        Self {
            window: config.window.clone(),
            platform: config.platform.to_owned(),
            development: config.development,
            app_version: config.app_version.clone(),
            build_number: config.build_number.clone(),
            launch_url: config.launch_url.clone(),
            assets: config.directories.assets.clone(),
        }
    }

    fn lines(&self) -> Vec<String> {
        let line = |name: &str, put: &dyn Fn(&mut Writer)| {
            let mut w = Writer::new(name);
            put(&mut w);
            w.finish()
        };
        vec![
            line("@window", &|w| self.window.put(w)),
            line("@platform", &|w| self.platform.put(w)),
            line("@development", &|w| self.development.put(w)),
            line("@app-version", &|w| self.app_version.put(w)),
            line("@build", &|w| self.build_number.put(w)),
            line("@launch-url", &|w| self.launch_url.put(w)),
            line("@assets", &|w| self.assets.put(w)),
        ]
    }

    /// Reads the `@` lines of a trace (absent ones keep their defaults).
    ///
    /// # Errors
    ///
    /// When a header value does not parse.
    pub fn parse(text: &str) -> Result<Self, String> {
        let mut header = Self {
            window: WindowConfig::default(),
            platform: "linux".into(),
            development: false,
            app_version: String::new(),
            build_number: String::new(),
            launch_url: None,
            assets: std::path::PathBuf::new(),
        };
        for line in text.lines().filter(|line| line.starts_with('@')) {
            let (name, rest) = line.split_once(' ').unwrap_or((line, ""));
            let mut r = Reader::new(rest)?;
            match name {
                "@window" => header.window = r.get()?,
                "@platform" => header.platform = r.get()?,
                "@development" => header.development = r.get()?,
                "@app-version" => header.app_version = r.get()?,
                "@build" => header.build_number = r.get()?,
                "@launch-url" => header.launch_url = r.get()?,
                "@assets" => header.assets = r.get()?,
                _ => {}
            }
        }
        Ok(header)
    }
}

/// An input of a script, available once `after` outputs were produced.
#[derive(Debug)]
pub(crate) struct Input {
    pub after: u64,
    pub kind: InputKind,
}

#[derive(Debug)]
pub(crate) enum InputKind {
    Pump {
        time: u64,
        events_only: bool,
    },
    /// The rest of an `< event` line.
    Event(String),
    /// The item lines of one inbox batch (without `< `).
    Inbox(Vec<String>),
    Capture,
}

/// A trace being driven: its inputs and the recorded backend answers.
#[derive(Default)]
pub(crate) struct Script {
    pub inputs: VecDeque<Input>,
    pub answers: HashMap<String, VecDeque<String>>,
}

impl Script {
    pub(crate) fn parse(text: &str) -> Result<Self, String> {
        let mut script = Self::default();
        let mut outputs = 0_u64;
        let mut lines = text.lines().peekable();
        while let Some(line) = lines.next() {
            if let Some(output) = line.strip_prefix("> ") {
                outputs += 1;
                if let Some((call, answer)) = output.split_once(" => ") {
                    let method = call.split(' ').next().unwrap_or(call);
                    script
                        .answers
                        .entry(method.to_owned())
                        .or_default()
                        .push_back(answer.to_owned());
                }
                continue;
            }
            let Some(input) = line.strip_prefix("< ") else {
                continue;
            };
            let (name, rest) = input.split_once(' ').unwrap_or((input, ""));
            let kind = match name {
                "pump" => {
                    let mut parts = rest.split(' ');
                    let time = parts
                        .next()
                        .and_then(|time| time.parse().ok())
                        .ok_or_else(|| format!("bad pump line: {line}"))?;
                    InputKind::Pump {
                        time,
                        events_only: parts.next() == Some("events"),
                    }
                }
                "event" => InputKind::Event(rest.to_owned()),
                "inbox" => {
                    let mut items = Vec::new();
                    while let Some(next) = lines.peek() {
                        match next.strip_prefix("< ") {
                            Some(item)
                                if !matches!(
                                    item.split(' ').next(),
                                    Some("pump" | "event" | "inbox" | "capture")
                                ) =>
                            {
                                items.push(item.to_owned());
                                lines.next();
                            }
                            _ => break,
                        }
                    }
                    InputKind::Inbox(items)
                }
                "capture" => InputKind::Capture,
                other => return Err(format!("unknown input {other}: {line}")),
            };
            script.inputs.push_back(Input {
                after: outputs,
                kind,
            });
        }
        Ok(script)
    }
}

struct State {
    out: Box<dyn Write>,
    /// `>` lines written so far.
    outputs: u64,
    /// Inputs come from here instead of the queues (driving).
    script: Option<Script>,
}

fn with_state<T>(call: impl FnOnce(&mut State) -> T) -> Option<T> {
    if !ACTIVE.load(Ordering::Relaxed) {
        return None;
    }
    STATE.with(|slot| slot.borrow_mut().as_mut().map(call))
}

/// Whether this thread records or drives a trace.
#[must_use]
pub fn active() -> bool {
    ACTIVE.load(Ordering::Relaxed) && STATE.with(|slot| slot.borrow().is_some())
}

/// Whether the runtime is driven by a script (no worker process).
#[must_use]
pub fn driving() -> bool {
    with_state(|state| state.script.is_some()).unwrap_or(false)
}

fn begin(out: Box<dyn Write>, header: &Header, script: Option<Script>) {
    let mut state = State {
        out,
        outputs: 0,
        script,
    };
    let _ = writeln!(state.out, "PDT1");
    for line in header.lines() {
        let _ = writeln!(state.out, "{line}");
    }
    STATE.with(|slot| *slot.borrow_mut() = Some(state));
    CLOCK.with(|clock| clock.set(Some(0)));
    ACTIVE.store(true, Ordering::Relaxed);
}

/// Starts recording on this (UI) thread into `out`.
pub fn start_recording(out: Box<dyn Write>, header: &Header) {
    begin(out, header, None);
}

pub(crate) fn start_driving(out: Box<dyn Write>, header: &Header, script: Script) {
    begin(out, header, Some(script));
}

/// Ends the trace of this thread and flushes it.
pub fn finish() {
    STATE.with(|slot| {
        if let Some(mut state) = slot.borrow_mut().take() {
            let _ = state.out.flush();
        }
    });
    CLOCK.with(|clock| clock.set(None));
}

fn write_line(state: &mut State, line: &str) {
    let _ = state.out.write_all(line.as_bytes());
    let _ = state.out.write_all(b"\n");
}

/// Writes an output line (`> …`).
pub(crate) fn output(line: &str) {
    with_state(|state| {
        state.outputs += 1;
        let _ = state.out.write_all(b"> ");
        write_line(state, line);
    });
}

/// Writes a comment line (`# …`).
pub fn comment(text: &str) {
    with_state(|state| {
        let _ = state.out.write_all(b"# ");
        write_line(state, text);
    });
}

/// Marks the moment a capture of the window was taken (`< capture`).
pub fn capture_marker() {
    with_state(|state| write_line(state, "< capture"));
}

/// The runtime's clock: frozen per drain while tracing.
#[must_use]
pub fn now_ms(started: Instant) -> u64 {
    if ACTIVE.load(Ordering::Relaxed)
        && let Some(now) = CLOCK.with(Cell::get)
    {
        return now;
    }
    u64::try_from(started.elapsed().as_millis()).unwrap_or(u64::MAX)
}

pub(crate) fn set_clock(now: u64) {
    CLOCK.with(|clock| clock.set(Some(now)));
}

/// A drain starts: recording freezes the clock and writes `< pump`.
pub(crate) fn drain_started(started: Instant, events_only: bool) {
    with_state(|state| {
        if state.script.is_some() {
            return;
        }
        let now = u64::try_from(started.elapsed().as_millis()).unwrap_or(u64::MAX);
        set_clock(now);
        let line = if events_only {
            format!("< pump {now} events")
        } else {
            format!("< pump {now}")
        };
        write_line(state, &line);
    });
}

fn event_line(event: &BackendEvent) -> String {
    let mut w = Writer::new("< event");
    event.put(&mut w);
    w.finish()
}

/// The next scripted input of the current drain, if it is available.
fn next_input(state: &mut State, wanted: fn(&InputKind) -> bool) -> Option<InputKind> {
    let outputs = state.outputs;
    let script = state.script.as_mut()?;
    let front = script.inputs.front()?;
    if front.after > outputs || !wanted(&front.kind) {
        return None;
    }
    script.inputs.pop_front().map(|input| input.kind)
}

/// `EventQueue::pop`: records the event, or (driving) takes it from the
/// script instead of the queue.
pub(crate) fn pop_event(real: impl FnOnce() -> Option<BackendEvent>) -> Option<BackendEvent> {
    if !ACTIVE.load(Ordering::Relaxed) {
        return real();
    }
    let driving = driving();
    if !driving {
        let event = real();
        if let Some(event) = &event {
            let line = event_line(event);
            with_state(|state| write_line(state, &line));
        }
        return event;
    }
    // The real queue of a driven runtime stays empty (nothing pushes).
    let _ = real();
    let text = with_state(|state| next_input(state, |kind| matches!(kind, InputKind::Event(_))))
        .flatten()?;
    let InputKind::Event(text) = text else {
        return None;
    };
    let event = Reader::new(&text).and_then(|mut r| BackendEvent::get(&mut r));
    match event {
        Ok(event) => {
            let line = event_line(&event);
            with_state(|state| write_line(state, &line));
            Some(event)
        }
        Err(error) => {
            comment(&format!("unreadable event ({error}): {text}"));
            None
        }
    }
}

/// `EventQueue::is_empty` of a driven runtime.
pub(crate) fn events_pending(real: bool) -> bool {
    with_state(|state| {
        if state.script.is_none() {
            return real;
        }
        let outputs = state.outputs;
        state.script.as_ref().is_some_and(|script| {
            script.inputs.front().is_some_and(|input| {
                input.after <= outputs && matches!(input.kind, InputKind::Event(_))
            })
        })
    })
    .unwrap_or(real)
}

/// `Inbox::take`: records the batch, or (driving) takes it from the script.
pub(crate) fn take_inbox(real: VecDeque<Inbound>) -> VecDeque<Inbound> {
    if !ACTIVE.load(Ordering::Relaxed) {
        return real;
    }
    if !driving() {
        if !real.is_empty() {
            let mut lines = vec![String::from("< inbox")];
            lines.extend(real.iter().map(inbound_line));
            with_state(|state| {
                for line in &lines {
                    write_line(state, line);
                }
            });
        }
        return real;
    }
    // A driven runtime drops what its own threads post: the script has it.
    drop(real);
    let Some(Some(InputKind::Inbox(items))) =
        with_state(|state| next_input(state, |kind| matches!(kind, InputKind::Inbox(_))))
    else {
        return VecDeque::new();
    };
    let mut batch = VecDeque::new();
    let mut lines = vec![String::from("< inbox")];
    for item in items {
        match parse_inbound(&item) {
            Ok(inbound) => {
                lines.push(inbound_line(&inbound));
                batch.push_back(inbound);
            }
            Err(error) => lines.push(format!("# unreadable inbox item ({error}): {item}")),
        }
    }
    with_state(|state| {
        for line in &lines {
            write_line(state, line);
        }
    });
    batch
}

/// A framed host→worker message (`u32 length · u8 type · payload`).
pub(crate) fn worker_message(message: &[u8]) {
    if !ACTIVE.load(Ordering::Relaxed) || message.len() < 5 {
        return;
    }
    let mut w = Writer::new("worker");
    w.put(&message[4]);
    w.hex(&message[5..]);
    output(&w.finish());
}

fn worker_kind_line(w: &mut Writer, message: &WorkerMessage) {
    match message {
        WorkerMessage::Commit(frame) => {
            w.atom("commit");
            w.hex(frame);
        }
        WorkerMessage::Call {
            request,
            module,
            method,
            payload,
        } => {
            w.atom("call");
            request.put(w);
            module.put(w);
            method.put(w);
            w.hex(payload);
        }
        WorkerMessage::CallTyped {
            request,
            operation,
            payload,
        } => {
            w.atom("call-typed");
            request.put(w);
            operation.put(w);
            w.hex(payload);
        }
        WorkerMessage::Error(message) => {
            w.atom("error");
            message.put(w);
        }
        WorkerMessage::Ready => w.atom("ready"),
        WorkerMessage::Idle => w.atom("idle"),
        WorkerMessage::Exited(code) => {
            w.atom("exited");
            code.put(w);
        }
    }
}

/// One inbox item as a line (`< …`).
#[must_use]
pub(crate) fn inbound_line(item: &Inbound) -> String {
    use crate::images::ImageInbound;
    use crate::media::MediaInbound;
    let mut w = Writer::new("<");
    match item {
        Inbound::Worker(generation, message) => {
            w.atom("worker");
            generation.put(&mut w);
            worker_kind_line(&mut w, message);
        }
        Inbound::ModuleResult {
            generation,
            request,
            status,
            payload,
        } => {
            w.atom("result");
            generation.put(&mut w);
            request.put(&mut w);
            status.put(&mut w);
            w.hex(payload);
        }
        Inbound::Reload => w.atom("reload"),
        Inbound::ContextMenuAction { node, id } => {
            w.atom("context-menu");
            node.put(&mut w);
            id.put(&mut w);
        }
        Inbound::OpenUrl(url) => {
            w.atom("open-url");
            url.put(&mut w);
        }
        Inbound::Image(ImageInbound::Progress { key, loaded, total }) => {
            w.atom("image-progress");
            key.put(&mut w);
            loaded.put(&mut w);
            total.put(&mut w);
        }
        Inbound::Image(ImageInbound::Fetched { key, result }) => {
            w.atom("image-fetched");
            key.put(&mut w);
            match result {
                Ok(source) => {
                    w.atom("ok");
                    source.put(&mut w);
                }
                Err(message) => {
                    w.atom("err");
                    message.put(&mut w);
                }
            }
        }
        Inbound::Media(MediaInbound::Progress {
            node,
            ticket,
            loaded,
            total,
        }) => {
            w.atom("media-progress");
            node.put(&mut w);
            ticket.put(&mut w);
            loaded.put(&mut w);
            total.put(&mut w);
        }
        Inbound::Media(MediaInbound::Stored {
            node,
            ticket,
            result,
        }) => {
            w.atom("media-stored");
            node.put(&mut w);
            ticket.put(&mut w);
            match result {
                Ok((path, size)) => {
                    w.atom("ok");
                    path.put(&mut w);
                    size.put(&mut w);
                }
                Err(message) => {
                    w.atom("err");
                    message.put(&mut w);
                }
            }
        }
        Inbound::Terminal(id) => {
            w.atom("terminal");
            id.put(&mut w);
        }
    }
    w.finish()
}

fn parse_inbound(text: &str) -> Result<Inbound, String> {
    use crate::images::ImageInbound;
    use crate::media::MediaInbound;
    let mut r = Reader::new(text)?;
    let name = r.atom()?;
    let result = |r: &mut Reader| -> Result<bool, String> {
        match r.atom()?.as_str() {
            "ok" => Ok(true),
            "err" => Ok(false),
            other => Err(format!("bad result {other}")),
        }
    };
    Ok(match name.as_str() {
        "worker" => {
            let generation = r.get()?;
            let kind = r.atom()?;
            let message = match kind.as_str() {
                "commit" => WorkerMessage::Commit(r.hex()?),
                "call" => WorkerMessage::Call {
                    request: r.get()?,
                    module: r.get()?,
                    method: r.get()?,
                    payload: r.hex()?,
                },
                "call-typed" => WorkerMessage::CallTyped {
                    request: r.get()?,
                    operation: r.get()?,
                    payload: r.hex()?,
                },
                "error" => WorkerMessage::Error(r.get()?),
                "ready" => WorkerMessage::Ready,
                "idle" => WorkerMessage::Idle,
                "exited" => WorkerMessage::Exited(r.get()?),
                other => return Err(format!("bad worker message {other}")),
            };
            Inbound::Worker(generation, message)
        }
        "result" => Inbound::ModuleResult {
            generation: r.get()?,
            request: r.get()?,
            status: r.get()?,
            payload: r.hex()?,
        },
        "reload" => Inbound::Reload,
        "context-menu" => Inbound::ContextMenuAction {
            node: r.get()?,
            id: r.get()?,
        },
        "open-url" => Inbound::OpenUrl(r.get()?),
        "image-progress" => Inbound::Image(ImageInbound::Progress {
            key: r.get()?,
            loaded: r.get()?,
            total: r.get()?,
        }),
        "image-fetched" => {
            let key = r.get()?;
            let result = if result(&mut r)? {
                Ok(r.get()?)
            } else {
                Err(r.get()?)
            };
            Inbound::Image(ImageInbound::Fetched { key, result })
        }
        "media-progress" => Inbound::Media(MediaInbound::Progress {
            node: r.get()?,
            ticket: r.get()?,
            loaded: r.get()?,
            total: r.get()?,
        }),
        "media-stored" => {
            let node = r.get()?;
            let ticket = r.get()?;
            let result = if result(&mut r)? {
                Ok((r.get()?, r.get()?))
            } else {
                Err(r.get()?)
            };
            Inbound::Media(MediaInbound::Stored {
                node,
                ticket,
                result,
            })
        }
        "terminal" => Inbound::Terminal(r.get()?),
        other => return Err(format!("unknown inbox item {other}")),
    })
}

/// Takes the next recorded answer of `method`, if the script has one.
pub(crate) fn recorded_answer<T: Pdt>(method: &str) -> Option<T> {
    let text = with_state(|state| {
        state
            .script
            .as_mut()
            .and_then(|script| script.answers.get_mut(method))
            .and_then(VecDeque::pop_front)
    })
    .flatten()?;
    let mut r = Reader::new(&text).ok()?;
    r.get().ok()
}

/// Bytes as `x…` for callers outside this module.
#[must_use]
pub fn hex(bytes: &[u8]) -> String {
    let mut w = Writer::default();
    Hex(bytes.to_vec()).put(&mut w);
    w.finish()
}
