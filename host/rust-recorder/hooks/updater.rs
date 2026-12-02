// Appended to updater.rs by build.rs: reaches the updater's private items.
use std::ffi::OsString;
use std::io::{BufRead, Write};
use std::path::{Path, PathBuf};
use std::process::ExitCode;

pub fn json(kind: &str, bytes: &[u8]) -> Result<String, String> {
    match kind {
        "transaction" => serde_json::from_slice::<super::UpdateTransaction>(bytes)
            .map(|value| serde_json::to_string(&value).unwrap())
            .map_err(|error| error.to_string()),
        other => Err(format!("unknown json kind {other}")),
    }
}

fn unhex(text: &str) -> Vec<u8> {
    (0..text.len() / 2)
        .map(|index| u8::from_str_radix(&text[2 * index..2 * index + 2], 16).unwrap())
        .collect()
}

fn hex(bytes: &[u8]) -> String {
    bytes.iter().map(|byte| format!("{byte:02x}")).collect()
}

fn outcome(result: Result<String, String>) -> String {
    match result {
        Ok(text) => format!("ok {text}"),
        Err(error) => format!("err {error}"),
    }
}

fn os_args(line: &str) -> Vec<OsString> {
    use std::os::unix::ffi::OsStringExt;
    line.split(' ')
        .filter(|part| !part.is_empty())
        .map(|part| OsString::from_vec(unhex(part)))
        .collect()
}

/// Commands on the updater, the bundle and the runtime installer; one case
/// per stdin line, one answer per stdout line.
pub fn command(name: &str, arguments: &[String]) -> ExitCode {
    let mut out = std::io::stdout().lock();
    for line in std::io::stdin().lock().lines().map(Result::unwrap) {
        let answer = match name {
            // "<a> <b>": compare_versions
            "versions" => {
                let (left, right) = line.split_once(' ').unwrap();
                format!("{:?}", super::compare_versions(left, right) as i8)
            }
            // hex SignedRelease; arguments[0] the public key
            "feed" => outcome(
                serde_json::from_slice::<super::SignedRelease>(&unhex(&line))
                    .map_err(|error| format!("parse {error}"))
                    .and_then(|feed| {
                        super::verify_signed_feed(&feed, &arguments[0]).map(|()| String::new())
                    }),
            ),
            // "<hex Release> <watermark path or ->"; arguments[0] now
            "freshness" => {
                let (release, watermark) = line.split_once(' ').unwrap();
                let release: super::Release = serde_json::from_slice(&unhex(release)).unwrap();
                let watermark = (watermark != "-").then(|| PathBuf::from(watermark));
                let result = super::check_feed_freshness(
                    &release,
                    arguments[0].parse().unwrap(),
                    watermark.as_deref(),
                );
                let seen = watermark
                    .and_then(|path| std::fs::read(path).ok())
                    .map_or_else(|| String::from("-"), |bytes| hex(&bytes));
                format!("{} | {seen}", outcome(result.map(|()| String::new())))
            }
            // "<archive> <destination>"
            "extract" => {
                let (archive, destination) = line.split_once(' ').unwrap();
                std::fs::create_dir_all(destination).unwrap();
                outcome(
                    super::extract_tar_gz(Path::new(archive), Path::new(destination))
                        .map(|()| String::new()),
                )
            }
            // "<archive> <destination> <root>"
            "pam-extract" => {
                let mut parts = line.split(' ');
                let (archive, destination, root) =
                    (parts.next().unwrap(), parts.next().unwrap(), parts.next().unwrap());
                std::fs::create_dir_all(destination).unwrap();
                outcome(
                    crate::runtime_install::extract(Path::new(archive), Path::new(destination), root)
                        .map(|()| String::new()),
                )
            }
            // "<bundle runtime directory>"
            "bundle" => outcome(crate::bundle::verify(Path::new(&line)).map(|manifest| {
                format!(
                    "{} {} {} {} {} {} {}",
                    manifest.application.identifier,
                    manifest.application.version,
                    manifest.project,
                    manifest.entry,
                    manifest.launcher,
                    manifest.runtime.php_binary,
                    manifest.files.len()
                )
            })),
            // space-separated hex arguments
            "apply-options" => outcome(super::ApplyOptions::parse(os_args(&line)).map(|options| {
                format!(
                    "{} {} {} {} {:?}",
                    options.parent_pid,
                    options.bundle.display(),
                    options.archive.display(),
                    options.sha256,
                    options.launcher.as_ref().map(|path| path.display().to_string())
                )
            })),
            // space-separated hex arguments of apply-update
            "apply" => outcome(
                super::ApplyOptions::parse(os_args(&line))
                    .and_then(super::apply)
                    .map(|()| String::new()),
            ),
            // "<pinned identity or -> <release> <now or -> <hex manifest>"
            "authorize" => {
                let mut parts = line.split(' ');
                let pinned = parts.next().unwrap();
                let release = parts.next().unwrap();
                let now = parts.next().unwrap();
                let manifest = unhex(parts.next().unwrap());
                let pins: Vec<&str> = if pinned == "-" {
                    crate::runtime_install::SIGNING_IDENTITIES.to_vec()
                } else {
                    vec![pinned]
                };
                outcome(
                    crate::runtime_install::authorize_manifest(
                        &manifest,
                        &pins,
                        release,
                        crate::runtime_install::Target::current().unwrap(),
                        (now != "-").then(|| now.parse().unwrap()),
                    )
                    .map(|authorization| format!("{} {}", authorization.sha256, authorization.bytes)),
                )
            }
            "release-tag" => format!("{}", crate::runtime_install::valid_release(&line)),
            "set-default" => {
                // "<hex contents> <mime> <hex handler or ->"
                let mut parts = line.split(' ');
                let contents = String::from_utf8(unhex(parts.next().unwrap())).unwrap();
                let mime = parts.next().unwrap();
                let handler = parts.next().unwrap();
                let handler = (handler != "-").then(|| String::from_utf8(unhex(handler)).unwrap());
                hex(crate::dev_links::recorder_hooks::set_default(&contents, mime, handler.as_deref()).as_bytes())
            }
            "exec-arg" => hex(
                crate::dev_links::recorder_hooks::exec_arg(&String::from_utf8(unhex(&line)).unwrap())
                    .as_bytes(),
            ),
            other => {
                eprintln!("unknown command {other}");
                return ExitCode::from(64);
            }
        };
        writeln!(out, "{answer}").unwrap();
    }
    ExitCode::SUCCESS
}
