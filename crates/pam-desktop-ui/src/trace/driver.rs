//! The trace driver: runs the render core on the inputs of a trace, with a
//! scripted backend and no worker process, and writes the resulting trace.
//! Two runs on the same script must write the same bytes; the C core's
//! driver must write them too.

use std::io::Write;
use std::rc::Rc;

use super::backend::{ScriptedBackend, TracingBackend};
use super::{Header, InputKind, Script};
use crate::runtime::{Directories, EventQueue, Inbox, Runtime, RuntimeConfig};
use crate::worker::WorkerCommand;

/// What a drive did.
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct Summary {
    pub drains: u64,
    /// Inputs a drain never asked for (a divergence from the recording).
    pub unconsumed: u64,
}

/// Drives the runtime with `script` (the text of a `.pdt` trace) and writes
/// the trace it produces to `out`.
///
/// # Errors
///
/// When the script does not parse or the runtime cannot start.
pub fn drive(script: &str, out: Box<dyn Write>) -> Result<Summary, String> {
    let header = Header::parse(script)?;
    let parsed = Script::parse(script)?;
    let scratch = std::env::temp_dir().join(format!("pam-trace-driver-{}", std::process::id()));
    let directories = Directories {
        data: scratch.join("data"),
        cache: scratch.join("cache"),
        state: scratch.join("state"),
        assets: header.assets.clone(),
    };
    for directory in [&directories.data, &directories.cache, &directories.state] {
        std::fs::create_dir_all(directory).map_err(|error| error.to_string())?;
    }
    super::start_driving(out, &header, parsed);
    let platform: &'static str = match header.platform.as_str() {
        "macos" => "macos",
        "windows" => "windows",
        _ => "linux",
    };
    let config = RuntimeConfig {
        worker: WorkerCommand {
            program: "pam-trace-worker".into(),
            arguments: Vec::new(),
            entry: "index.php".into(),
            working_directory: None,
            environment: Vec::new(),
        },
        window: header.window.clone(),
        platform,
        development: header.development,
        watch: Vec::new(),
        directories,
        app_version: header.app_version.clone(),
        build_number: header.build_number.clone(),
        launch_url: header.launch_url.clone(),
        single_instance: false,
        modules: Vec::new(),
        http_client: None,
        script: None,
    };
    let events = EventQueue::new();
    let inbox = Inbox::new(|| {});
    let runtime = Runtime::new(
        TracingBackend::new(ScriptedBackend::default()),
        inbox,
        Rc::clone(&events),
        config,
    );
    let mut runtime = match runtime {
        Ok(runtime) => runtime,
        Err(error) => {
            super::finish();
            let _ = std::fs::remove_dir_all(&scratch);
            return Err(error.to_string());
        }
    };
    let mut summary = Summary::default();
    loop {
        let next = super::with_state(|state| {
            state
                .script
                .as_mut()
                .and_then(|script| script.inputs.pop_front())
        })
        .flatten();
        let Some(input) = next else {
            break;
        };
        match input.kind {
            InputKind::Pump { time, events_only } => {
                super::set_clock(time);
                super::with_state(|state| {
                    super::write_line(
                        state,
                        &if events_only {
                            format!("< pump {time} events")
                        } else {
                            format!("< pump {time}")
                        },
                    );
                });
                let outer = crate::runtime::set_events_only(events_only);
                runtime.drain();
                crate::runtime::set_events_only(outer);
                summary.drains += 1;
            }
            InputKind::Capture => super::capture_marker(),
            InputKind::Event(_) | InputKind::Inbox(_) => {
                summary.unconsumed += 1;
                super::comment("divergence: an input no drain asked for");
            }
        }
    }
    drop(runtime);
    super::finish();
    let _ = std::fs::remove_dir_all(&scratch);
    Ok(summary)
}
