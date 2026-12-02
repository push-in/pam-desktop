//! Runs the render core on the inputs of a `.pdt` trace and writes the trace
//! it produces (docs/trace-format.md):
//!
//!     cargo run -p pam-desktop-ui --example trace_driver -- in.pdt [out.pdt]
//!
//! Two runs on the same input write the same bytes; the C core's driver
//! must write them too.

use std::io::Write;

fn main() -> std::process::ExitCode {
    let arguments: Vec<String> = std::env::args().skip(1).collect();
    let Some(input) = arguments.first() else {
        eprintln!("usage: trace_driver <in.pdt> [out.pdt]");
        return std::process::ExitCode::from(64);
    };
    let script = match std::fs::read_to_string(input) {
        Ok(script) => script,
        Err(error) => {
            eprintln!("trace_driver: {input}: {error}");
            return std::process::ExitCode::from(66);
        }
    };
    let out: Box<dyn Write> = match arguments.get(1) {
        Some(path) => match std::fs::File::create(path) {
            Ok(file) => Box::new(std::io::BufWriter::with_capacity(1 << 20, file)),
            Err(error) => {
                eprintln!("trace_driver: {path}: {error}");
                return std::process::ExitCode::from(73);
            }
        },
        None => Box::new(std::io::BufWriter::new(std::io::stdout())),
    };
    match pam_desktop_ui::trace::driver::drive(&script, out) {
        Ok(summary) => {
            eprintln!(
                "trace_driver: {} drains, {} unconsumed inputs",
                summary.drains, summary.unconsumed
            );
            if summary.unconsumed > 0 {
                std::process::ExitCode::FAILURE
            } else {
                std::process::ExitCode::SUCCESS
            }
        }
        Err(error) => {
            eprintln!("trace_driver: {error}");
            std::process::ExitCode::FAILURE
        }
    }
}
