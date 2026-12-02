//! The trace driver reproduces recorded runs (docs/trace-format.md).
//!
//! `counter-clicks.pdt` was recorded live on GTK under Xvfb (examples/counter,
//! three clicks on Increment); `counter-clicks.proxy.pdt` is the channel
//! proxy's capture of the same run.

use std::cell::RefCell;
use std::io::Write;
use std::rc::Rc;

use pam_desktop_ui::trace::driver::drive;

#[derive(Clone, Default)]
struct Buffer(Rc<RefCell<Vec<u8>>>);

impl Write for Buffer {
    fn write(&mut self, bytes: &[u8]) -> std::io::Result<usize> {
        self.0.borrow_mut().extend_from_slice(bytes);
        Ok(bytes.len())
    }

    fn flush(&mut self) -> std::io::Result<()> {
        Ok(())
    }
}

fn run(script: &str) -> String {
    let buffer = Buffer::default();
    let summary = drive(script, Box::new(buffer.clone())).expect("the script drives");
    assert_eq!(summary.unconsumed, 0, "inputs no drain asked for");
    String::from_utf8(buffer.0.take()).expect("a trace is UTF-8")
}

#[test]
fn reproduces_a_live_recording() {
    let live = include_str!("traces/counter-clicks.pdt");
    let driven = run(live);
    if driven != live {
        let line = live
            .lines()
            .zip(driven.lines())
            .position(|(a, b)| a != b)
            .map_or_else(|| live.lines().count().min(driven.lines().count()), |at| at);
        panic!(
            "first divergence at line {}:\n  live:   {:?}\n  driven: {:?}",
            line + 1,
            live.lines().nth(line),
            driven.lines().nth(line)
        );
    }
}

#[test]
fn drives_a_proxy_capture_deterministically() {
    let proxy = include_str!("traces/counter-clicks.proxy.pdt");
    let first = run(proxy);
    assert_eq!(first, run(proxy));
    // Three clicks: four frames of the counter (0, 1, 2, 3).
    assert!(first.matches("\"Count: ").count() >= 4, "{first}");
}
