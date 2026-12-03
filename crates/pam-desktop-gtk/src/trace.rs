//! `.pdt` traces on GTK (temporary harness of the C port, see
//! docs/trace-format.md):
//!
//! - `PAM_DESKTOP_TRACE=<file.pdt>` records a run (every backend call, the
//!   messages to the worker and the inputs of the runtime);
//!   `PAM_DESKTOP_TRACE_CAPTURE=<file.png>` also renders the window content
//!   `PAM_DESKTOP_TRACE_CAPTURE_AFTER` milliseconds (3000 by default) after
//!   the start, marks the moment in the trace (`< capture`) and quits.
//! - [`replay`] plays the backend calls of a trace into a fresh backend, up
//!   to its capture marker, and renders the same capture: the two PNG files
//!   must be identical.

use std::cell::RefCell;
use std::collections::HashSet;
use std::io::{BufWriter, Write as _};
use std::path::{Path, PathBuf};
use std::process::ExitCode;
use std::rc::Rc;
use std::time::Duration;

use gtk::prelude::*;
use gtk::{gio, glib};
use pam_desktop_ui::backend::{BackendEvent, MAIN_WINDOW};
use pam_desktop_ui::runtime::{EventQueue, RuntimeConfig, Shared};
use pam_desktop_ui::trace::backend::TracingBackend;
use pam_desktop_ui::trace::replay::{Step, apply};

use crate::GtkBackend;

/// Starts recording into `path`; false (with a message) when it cannot.
pub(crate) fn start_recording(path: &Path, config: &RuntimeConfig) -> bool {
    match std::fs::File::create(path) {
        Ok(file) => {
            pam_desktop_ui::trace::start_recording(
                Box::new(BufWriter::with_capacity(1 << 20, file)),
                &pam_desktop_ui::trace::Header::of(config),
            );
            true
        }
        Err(error) => {
            eprintln!(
                "pam-desktop: cannot write the trace {}: {error}",
                path.display()
            );
            false
        }
    }
}

fn capture_after() -> Duration {
    Duration::from_millis(
        std::env::var("PAM_DESKTOP_TRACE_CAPTURE_AFTER")
            .ok()
            .and_then(|value| value.parse().ok())
            .unwrap_or(3000),
    )
}

/// With `PAM_DESKTOP_TRACE_CAPTURE`, renders the window later, marks the
/// trace and quits.
pub(crate) fn schedule_capture(
    application: &gtk::Application,
    shared: &Rc<Shared<TracingBackend<GtkBackend>>>,
) {
    let Some(png) = std::env::var_os("PAM_DESKTOP_TRACE_CAPTURE")
        .filter(|path| !path.is_empty())
        .map(PathBuf::from)
    else {
        return;
    };
    let shared = Rc::downgrade(shared);
    let application = application.clone();
    glib::timeout_add_local_once(capture_after(), move || {
        if let Some(shared) = shared.upgrade() {
            shared.with(|runtime| {
                if let Err(error) = runtime.backend.inner.capture_window(MAIN_WINDOW, &png) {
                    eprintln!("pam-desktop: capture failed: {error}");
                }
                pam_desktop_ui::trace::capture_marker();
            });
        }
        application.quit();
    });
}

struct Replay {
    backend: GtkBackend,
    events: Rc<EventQueue>,
    lines: Vec<String>,
    at: usize,
    /// Images the backend finished decoding (loaded or failed).
    decoded: HashSet<u64>,
    applied: usize,
    failed: bool,
    /// TEMPORARY (stage 6 of docs/rustless-plan.md, event parity of the C
    /// port in backends/gtk): every backend event, as `< event` lines.
    events_log: Option<BufWriter<std::fs::File>>,
}

/// Takes the queued backend events: notes decoded images and, with an
/// events log, writes each one (the order the backend pushed them).
fn take_events(replay: &mut Replay) {
    for event in replay.events.take_all() {
        if let Some(log) = replay.events_log.as_mut() {
            let mut line = pam_desktop_ui::trace::codec::Writer::new("< event");
            line.put(&event);
            let _ = writeln!(log, "{}", line.finish());
        }
        if let BackendEvent::ImageLoaded { key, .. } | BackendEvent::ImageFailed { key, .. } = event
        {
            replay.decoded.insert(key);
        }
    }
}

/// The image key an `< event image-loaded|image-failed` line waits for.
fn awaited_image(line: &str) -> Option<u64> {
    let rest = line
        .strip_prefix("< event image-loaded ")
        .or_else(|| line.strip_prefix("< event image-failed "))?;
    rest.split(' ').next()?.parse().ok()
}

/// Applies lines until the capture marker; waits (on the main loop) where
/// the live run waited for an image to decode. True when done.
fn advance(replay: &mut Replay) -> bool {
    take_events(replay);
    while replay.at < replay.lines.len() {
        let line = &replay.lines[replay.at];
        if let Some(key) = awaited_image(line)
            && !replay.decoded.contains(&key)
        {
            return false;
        }
        match apply(&mut replay.backend, line) {
            Ok(Step::Applied) => replay.applied += 1,
            Ok(Step::Skipped) => {}
            Ok(Step::Capture) => return true,
            Err(error) => {
                eprintln!("pam-desktop replay: line {}: {error}", replay.at + 1);
                replay.failed = true;
                return true;
            }
        }
        replay.at += 1;
    }
    true
}

/// Plays the backend calls of `trace` into a new GTK backend, then renders
/// the main window to `capture` after `settle` and quits. With `events_log`,
/// writes every backend event there (TEMPORARY, stage 6 parity proof).
#[must_use]
pub fn replay(
    application_id: &str,
    trace: &Path,
    capture: &Path,
    settle: Duration,
    events_log: Option<&Path>,
) -> ExitCode {
    crate::backend::skip_gl_without_gpu();
    crate::backend::skip_a11y_without_bus();
    let text = match std::fs::read_to_string(trace) {
        Ok(text) => text,
        Err(error) => {
            eprintln!("pam-desktop replay: {}: {error}", trace.display());
            return ExitCode::FAILURE;
        }
    };
    let lines: Vec<String> = text.lines().map(str::to_owned).collect();
    let events_log = match events_log.map(std::fs::File::create).transpose() {
        Ok(file) => RefCell::new(file.map(BufWriter::new)),
        Err(error) => {
            eprintln!("pam-desktop replay: events log: {error}");
            return ExitCode::FAILURE;
        }
    };
    let application =
        gtk::Application::new(Some(application_id), gio::ApplicationFlags::NON_UNIQUE);
    let lines = RefCell::new(Some(lines));
    let outcome = Rc::new(RefCell::new(None::<bool>));
    let capture = capture.to_path_buf();
    let result = Rc::clone(&outcome);
    let keep: Rc<RefCell<Option<Rc<RefCell<Replay>>>>> = Rc::new(RefCell::new(None));
    let kept = Rc::clone(&keep);
    application.connect_activate(move |application| {
        let Some(lines) = lines.borrow_mut().take() else {
            return;
        };
        crate::backend::prepare_display();
        let events = EventQueue::new();
        let backend = GtkBackend::new(application.clone(), Rc::clone(&events));
        let replay = Rc::new(RefCell::new(Replay {
            backend,
            events,
            lines,
            at: 0,
            decoded: HashSet::new(),
            applied: 0,
            failed: false,
            events_log: events_log.borrow_mut().take(),
        }));
        *kept.borrow_mut() = Some(Rc::clone(&replay));
        let application = application.clone();
        let capture = capture.clone();
        let result = Rc::clone(&result);
        let step = Rc::new(RefCell::new(None::<Box<dyn Fn()>>));
        let again = Rc::downgrade(&step);
        *step.borrow_mut() = Some(Box::new(move || {
            let done = advance(&mut replay.borrow_mut());
            if !done {
                // An image is still decoding: look again soon.
                let again = again.clone();
                glib::timeout_add_local_once(Duration::from_millis(5), move || {
                    if let Some(step) = again.upgrade()
                        && let Some(step) = step.borrow().as_ref()
                    {
                        step();
                    }
                });
                return;
            }
            let replay = Rc::clone(&replay);
            let application = application.clone();
            let capture = capture.clone();
            let result = Rc::clone(&result);
            glib::timeout_add_local_once(settle, move || {
                let mut replay = replay.borrow_mut();
                take_events(&mut replay);
                let captured = replay.backend.capture_window(MAIN_WINDOW, &capture);
                if let Err(error) = &captured {
                    eprintln!("pam-desktop replay: capture failed: {error}");
                }
                eprintln!(
                    "pam-desktop replay: {} backend calls applied",
                    replay.applied
                );
                *result.borrow_mut() = Some(captured.is_ok() && !replay.failed);
                application.quit();
            });
        }));
        if let Some(step) = step.borrow().as_ref() {
            step();
        }
        // The closure keeps itself alive through the main loop's sources.
        std::mem::forget(step);
    });
    application.run_with_args::<&str>(&[]);
    if let Some(replay) = keep.borrow_mut().take() {
        let mut replay = replay.borrow_mut();
        take_events(&mut replay);
        if let Some(log) = replay.events_log.as_mut() {
            let _ = log.flush();
        }
    }
    if outcome.borrow().unwrap_or(false) {
        ExitCode::SUCCESS
    } else {
        ExitCode::FAILURE
    }
}
