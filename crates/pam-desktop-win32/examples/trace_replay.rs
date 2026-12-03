//! TEMPORARY (stage 9 of docs/rustless-plan.md): replays a `.pdt` trace into
//! the Win32 backend, the twin of backends/win32/replay/main.c.
//!
//!     trace_replay <trace.pdt> <capture.png> [settle-ms] [input-script|-] [events.pdt]

#[cfg(target_os = "windows")]
fn main() -> std::process::ExitCode {
    let arguments: Vec<String> = std::env::args().skip(1).collect();
    let (Some(trace), Some(capture)) = (arguments.first(), arguments.get(1)) else {
        eprintln!(
            "usage: trace_replay <trace.pdt> <capture.png> [settle-ms] [input-script|-] [events.pdt]"
        );
        return std::process::ExitCode::from(64);
    };
    let settle = arguments
        .get(2)
        .and_then(|value| value.parse().ok())
        .unwrap_or(1000);
    let script = arguments
        .get(3)
        .filter(|value| value.as_str() != "-")
        .map(std::path::Path::new);
    let events = arguments.get(4).map(std::path::Path::new);
    pam_desktop_win32::trace::replay(
        "dev.pam.trace.replay",
        std::path::Path::new(trace),
        std::path::Path::new(capture),
        settle,
        script,
        events,
    )
}

#[cfg(not(target_os = "windows"))]
fn main() {}
