//! Copies the private paint code of crates/pam-desktop-ui/src/terminal.rs
//! verbatim into OUT_DIR/paint.rs, so the recorder paints exactly what the
//! crate paints (the items are private there).
use std::fs;
use std::path::PathBuf;

const ITEMS: &[&str] = &[
    "fn rgb(",
    "fn dim(",
    "fn indexed(",
    "struct Palette<'a>",
    "impl Palette<'_>",
    "struct Run {",
    "fn flush_run(",
    "struct Look<'a>",
    "fn paint_grid<T>",
];

fn main() {
    let source = PathBuf::from("../../../../crates/pam-desktop-ui/src/terminal.rs");
    println!("cargo:rerun-if-changed={}", source.display());
    let text = fs::read_to_string(&source).expect("terminal.rs");
    let lines: Vec<&str> = text.lines().collect();
    let mut out = String::new();
    for item in ITEMS {
        let start = lines
            .iter()
            .position(|line| line.starts_with(item))
            .unwrap_or_else(|| panic!("item {item} not found"));
        let mut first = start;
        while first > 0 && (lines[first - 1].starts_with("///") || lines[first - 1].starts_with("#[")) {
            first -= 1;
        }
        let end = (start..lines.len())
            .find(|&index| lines[index] == "}")
            .unwrap_or_else(|| panic!("end of {item} not found"));
        for line in &lines[first..=end] {
            out.push_str(line);
            out.push('\n');
        }
        out.push('\n');
    }
    let path = PathBuf::from(std::env::var("OUT_DIR").unwrap()).join("paint.rs");
    fs::write(path, out).unwrap();
}
