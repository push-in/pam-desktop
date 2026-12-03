//! TEMPORARY (stage 8 of docs/rustless-plan.md): replays the backend calls
//! of a `.pdt` trace into this backend, captures the main window in process
//! (the layer tree rendered into a bitmap, `capture::drawn`), plays an
//! optional input script (`PAM_DESKTOP_CAPTURE_INPUT` steps) and logs every
//! backend event as an `< event …` line. `backends/appkit/replay/main.m`
//! does exactly the same with the C port, so the two runs can be compared
//! on a Mac. Remove with the Rust backend.

use std::collections::HashSet;
use std::fs::File;
use std::io::Write;
use std::path::Path;
use std::process::ExitCode;
use std::rc::Rc;

use objc2::rc::Retained;
use objc2::runtime::AnyObject;
use objc2::{MainThreadMarker, class, msg_send};
use objc2_app_kit::{
    NSApplication, NSApplicationActivationPolicy, NSBitmapImageFileType, NSEvent, NSEventMask,
    NSWindow,
};
use objc2_foundation::{NSDefaultRunLoopMode, NSDictionary};
use pam_desktop_ui::backend::{Backend, BackendEvent, MAIN_WINDOW};
use pam_desktop_ui::runtime::EventQueue;
use pam_desktop_ui::trace::codec::{Pdt, Writer};
use pam_desktop_ui::trace::replay::{Step, apply};

use crate::backend::AppKitBackend;
use crate::capture::{self, Step as Input};
use crate::events::{Events, MainThread};
use crate::window::PamWindow;

struct Log {
    events: Rc<EventQueue>,
    file: Option<File>,
    decoded: HashSet<u64>,
    count: usize,
}

impl Log {
    fn drain(&mut self) {
        for event in self.events.take_all() {
            if let BackendEvent::ImageLoaded { key, .. } | BackendEvent::ImageFailed { key, .. } =
                event
            {
                self.decoded.insert(key);
            }
            self.count += 1;
            if let Some(file) = &mut self.file {
                let mut w = Writer::new("< event");
                event.put(&mut w);
                let _ = writeln!(file, "{}", w.finish());
            }
        }
    }
}

/// Runs the main run loop for `ms` milliseconds, delivering native events.
fn pump_for(application: &NSApplication, log: &mut Log, ms: u32) {
    // SAFETY: `dateWithTimeIntervalSinceNow:` returns an autoreleased NSDate.
    let until: Retained<AnyObject> = unsafe {
        msg_send![class!(NSDate), dateWithTimeIntervalSinceNow: f64::from(ms) / 1000.0]
    };
    loop {
        objc2::rc::autoreleasepool(|_| {
            // SAFETY: the standard event loop step of the main thread.
            let event: Option<Retained<NSEvent>> = unsafe {
                msg_send![application, nextEventMatchingMask: NSEventMask::Any, untilDate: &*until, inMode: NSDefaultRunLoopMode, dequeue: true]
            };
            if let Some(event) = event {
                application.sendEvent(&event);
            }
        });
        log.drain();
        // SAFETY: a plain NSDate getter.
        let left: f64 = unsafe { msg_send![&*until, timeIntervalSinceNow] };
        if left <= 0.0 {
            break;
        }
    }
}

fn awaited_image(line: &str) -> Option<u64> {
    let rest = line
        .strip_prefix("< event image-loaded ")
        .or_else(|| line.strip_prefix("< event image-failed "))?;
    let digits: String = rest.chars().take_while(char::is_ascii_digit).collect();
    digits.parse().ok()
}

fn main_window(application: &NSApplication) -> Option<Retained<NSWindow>> {
    application
        .windows()
        .iter()
        .find(|window| {
            window
                .downcast_ref::<PamWindow>()
                .is_some_and(|window| window.id() == MAIN_WINDOW)
        })
}

/// The PNG of the window's content and its pixel size.
fn capture_png(window: &NSWindow) -> Option<(Vec<u8>, usize, usize)> {
    let content = window.contentView()?;
    let bitmap = capture::drawn(window, &content)?;
    // SAFETY: encodes the bitmap made above.
    let data = unsafe {
        bitmap.representationUsingType_properties(NSBitmapImageFileType::PNG, &NSDictionary::new())
    }?;
    let (width, height) = (bitmap.pixelsWide(), bitmap.pixelsHigh());
    Some((data.to_vec(), width.max(0) as usize, height.max(0) as usize))
}

/// `trace_replay <trace.pdt> <capture.png> [settle-ms] [input-script|-] [events.pdt]`.
#[must_use]
pub fn replay(
    trace: &Path,
    capture_path: &Path,
    settle_ms: u32,
    input_script: Option<&Path>,
    events_out: Option<&Path>,
) -> ExitCode {
    let Ok(text) = std::fs::read_to_string(trace) else {
        eprintln!("pam-desktop replay: cannot read {}", trace.display());
        return ExitCode::FAILURE;
    };
    let Some(mtm) = MainThreadMarker::new() else {
        eprintln!("pam-desktop replay: not on the main thread");
        return ExitCode::FAILURE;
    };
    let file = match events_out.map(File::create) {
        Some(Ok(file)) => Some(file),
        Some(Err(error)) => {
            eprintln!("pam-desktop replay: cannot write the events: {error}");
            return ExitCode::FAILURE;
        }
        None => None,
    };
    let queue = EventQueue::new();
    let mut log = Log {
        events: Rc::clone(&queue),
        file,
        decoded: HashSet::new(),
        count: 0,
    };
    let application = NSApplication::sharedApplication(mtm);
    application.setActivationPolicy(NSApplicationActivationPolicy::Regular);
    // SAFETY: once, before the first event is processed.
    #[allow(unused_unsafe)]
    unsafe {
        application.finishLaunching()
    };
    let events = Events::new(Rc::clone(&queue), MainThread::new());
    Events::set_current(Some(&events));
    let mut backend = AppKitBackend::new(mtm, Rc::clone(&events));
    let (mut applied, mut failed, mut waited) = (0_usize, false, 0_u32);
    for (number, line) in text.lines().enumerate() {
        if let Some(key) = awaited_image(line) {
            log.drain();
            while !log.decoded.contains(&key) && waited < 10_000 {
                pump_for(&application, &mut log, 5);
                waited += 5;
            }
        }
        let step = objc2::rc::autoreleasepool(|_| apply(&mut backend, line));
        match step {
            Ok(Step::Applied) => applied += 1,
            Ok(Step::Skipped) => {}
            Ok(Step::Capture) => break,
            Err(error) => {
                eprintln!("pam-desktop replay: line {}: {error}", number + 1);
                failed = true;
                break;
            }
        }
    }
    pump_for(&application, &mut log, settle_ms);
    let window = main_window(&application);
    let captured = window.as_deref().and_then(capture_png);
    let (width, height) = captured
        .as_ref()
        .map_or((0, 0), |(_, width, height)| (*width, *height));
    let ok = match &captured {
        Some((png, ..)) => match std::fs::write(capture_path, png) {
            Ok(()) => true,
            Err(_) => {
                eprintln!("pam-desktop replay: capture failed");
                false
            }
        },
        None => {
            eprintln!("pam-desktop replay: capture failed");
            false
        }
    };
    log.drain();
    if let Some(file) = &mut log.file {
        let _ = writeln!(file, "# capture {width}x{height}");
    }
    if let Some(script) = input_script {
        match (std::fs::read_to_string(script), &window) {
            (Ok(script), Some(_)) => {
                let steps = capture::parse_input(&script);
                let slept: f64 = steps
                    .iter()
                    .map(|step| match step {
                        Input::Sleep(seconds) => *seconds,
                        _ => 0.0,
                    })
                    .sum();
                capture::replay(mtm, steps, 0, 60);
                pump_for(&application, &mut log, (slept * 1000.0).ceil() as u32);
                pump_for(&application, &mut log, 50);
            }
            _ => {
                eprintln!("pam-desktop replay: no input script or no window");
                failed = true;
            }
        }
    }
    eprintln!(
        "pam-desktop replay: {applied} backend calls applied, {} events",
        log.count
    );
    backend.quit();
    pump_for(&application, &mut log, 20);
    drop(backend);
    crate::events::discard_deferred();
    log.drain();
    Events::set_current(None);
    if ok && !failed {
        ExitCode::SUCCESS
    } else {
        ExitCode::FAILURE
    }
}
