//! Compiles the C implementation (`pixels/` at the repository root).

fn main() {
    let root = std::path::Path::new(env!("CARGO_MANIFEST_DIR")).join("../../pixels");
    let source = root.join("src/pixels.c");
    let include = root.join("include");
    println!("cargo:rerun-if-changed={}", source.display());
    println!(
        "cargo:rerun-if-changed={}",
        include.join("pam_desktop_pixels.h").display()
    );
    let mut build = cc::Build::new();
    build
        .file(&source)
        .include(&include)
        .std("c11")
        // Every per-pixel loop runs optimised, also in development builds.
        .opt_level(3)
        .warnings(true);
    // Floats round exactly like Rust: no FMA contraction, no fast math.
    if build.get_compiler().is_like_msvc() && !build.get_compiler().is_like_clang_cl() {
        build.flag("/fp:precise");
    } else {
        build.flag_if_supported("-ffp-contract=off");
        build.flag_if_supported("-fno-fast-math");
    }
    build.compile("pam_desktop_pixels");
}
