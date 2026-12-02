//! Replays the backend calls of a `.pdt` trace into the GTK backend and
//! renders the window (docs/trace-format.md). Run under Xvfb:
//!
//!     xvfb-run -a cargo run -p pam-desktop-gtk --example trace_replay -- \
//!         run.pdt replay.png [settle-ms]

#[cfg(target_os = "linux")]
fn main() -> std::process::ExitCode {
    let arguments: Vec<String> = std::env::args().skip(1).collect();
    let (Some(trace), Some(capture)) = (arguments.first(), arguments.get(1)) else {
        eprintln!("usage: trace_replay <trace.pdt> <capture.png> [settle-ms]");
        return std::process::ExitCode::from(64);
    };
    let settle = arguments
        .get(2)
        .and_then(|value| value.parse().ok())
        .unwrap_or(1000);
    pam_desktop_gtk::trace::replay(
        "dev.pam.trace.replay",
        std::path::Path::new(trace),
        std::path::Path::new(capture),
        std::time::Duration::from_millis(settle),
    )
}

#[cfg(not(target_os = "linux"))]
fn main() {}
