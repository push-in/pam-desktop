//! Copies the host's sources into OUT_DIR without their inner attributes
//! (so they can be `include!`d as modules) and appends the recorder's hook
//! module to the ones that have one, giving it access to private items.
use std::path::Path;

const SOURCES: &[&str] = &[
    "bundle", "console", "pe", "dev_links", "http_client", "manifest", "paths", "runtime_install",
    "updater", "windows_php", "modules/secure_storage", "modules/sqlite", "modules/updates",
    "modules/websocket",
];

fn main() {
    let manifest = Path::new(env!("CARGO_MANIFEST_DIR"));
    let host = manifest.join("../../crates/pam-desktop-host/src");
    let out = std::env::var("OUT_DIR").unwrap();
    for name in SOURCES {
        let source = host.join(format!("{name}.rs"));
        println!("cargo:rerun-if-changed={}", source.display());
        let text = std::fs::read_to_string(&source).unwrap();
        let mut kept: String = text
            .lines()
            .filter(|line| !line.trim_start().starts_with("//!") && !line.starts_with("#!["))
            .map(|line| format!("{line}\n"))
            .collect();
        let flat = name.replace('/', "_");
        let hook = manifest.join(format!("hooks/{flat}.rs"));
        println!("cargo:rerun-if-changed={}", hook.display());
        if hook.is_file() {
            kept.push_str(&format!(
                "\npub mod recorder_hooks {{ include!({:?}); }}\n",
                hook.canonicalize().unwrap().display().to_string()
            ));
        }
        std::fs::write(Path::new(&out).join(format!("{flat}.rs")), kept).unwrap();
    }
}
