//! The recorder's commands. Input on stdin, one case per line; output on
//! stdout, one line per case, compared byte for byte with the C host's
//! `host/build/recorder` (tests/recorder.c), which takes the same commands.
use std::io::{BufRead, Write};
use std::path::{Path, PathBuf};
use std::process::ExitCode;
use std::time::Duration;

use pam_desktop_ui::modules::{Module, Reply};
use pam_desktop_ui::wiremap::WireMap;

use crate::modules::secure_storage::{SecretStore, SecureStorage, Unavailable};

pub fn hex(bytes: &[u8]) -> String {
    bytes.iter().map(|byte| format!("{byte:02x}")).collect()
}

pub fn unhex(text: &str) -> Vec<u8> {
    (0..text.len() / 2)
        .map(|index| u8::from_str_radix(&text[2 * index..2 * index + 2], 16).unwrap())
        .collect()
}

fn lines() -> Vec<String> {
    std::io::stdin().lock().lines().map(Result::unwrap).collect()
}

/// Secrets as files `<directory>/<account>` (the C recorder uses the same).
struct FileStore(PathBuf);

impl SecretStore for FileStore {
    fn get(&self, account: &str) -> Result<Option<String>, Unavailable> {
        match std::fs::read(self.0.join(account)) {
            Ok(bytes) => String::from_utf8(bytes).map(Some).map_err(|_| Unavailable),
            Err(error) if error.kind() == std::io::ErrorKind::NotFound => Ok(None),
            Err(_) => Err(Unavailable),
        }
    }

    fn set(&self, account: &str, secret: &str) -> Result<(), Unavailable> {
        std::fs::create_dir_all(&self.0).map_err(|_| Unavailable)?;
        std::fs::write(self.0.join(account), secret).map_err(|_| Unavailable)
    }

    fn delete(&self, account: &str) -> Result<(), Unavailable> {
        match std::fs::remove_file(self.0.join(account)) {
            Ok(()) => Ok(()),
            Err(error) if error.kind() == std::io::ErrorKind::NotFound => Ok(()),
            Err(_) => Err(Unavailable),
        }
    }
}

/// `trace <module> <data dir> [application id]`: each line is
/// `<method> <hex payload>`; each answer `<status> <hex payload>`.
fn trace(arguments: &[String]) -> ExitCode {
    let data = Path::new(&arguments[1]);
    let application = arguments.get(2).map_or("dev.pam.recorder", String::as_str);
    let mut module: Box<dyn Module> = match arguments[0].as_str() {
        "sqlite" => Box::new(crate::modules::sqlite::Sqlite::new(data)),
        "secure-file" => Box::new(SecureStorage::with_store(
            data,
            Box::new(FileStore(data.join("keychain"))),
        )),
        "secure-keychain" => Box::new(SecureStorage::new(data, application)),
        other => {
            eprintln!("unknown module {other}");
            return ExitCode::FAILURE;
        }
    };
    let mut out = std::io::stdout().lock();
    for line in lines() {
        let (method, payload) = line.split_once(' ').unwrap_or((&line, ""));
        let (reply, answer) = Reply::channel();
        module.call(method, &unhex(payload), reply);
        match answer.recv_timeout(Duration::from_secs(30)) {
            Ok((status, payload)) => writeln!(out, "{status} {}", hex(&payload)).unwrap(),
            Err(_) => writeln!(out, "none").unwrap(),
        }
    }
    ExitCode::SUCCESS
}

/// `json <kind>`: each line a hex document; `ok <canonical>` or `err <message>`.
fn json(kind: &str) -> ExitCode {
    let mut out = std::io::stdout().lock();
    for line in lines() {
        let bytes = unhex(&line);
        let result = match kind {
            "value" => serde_json::from_slice::<serde_json::Value>(&bytes)
                .map(|value| serde_json::to_string(&value).unwrap())
                .map_err(|error| error.to_string()),
            "release" => serde_json::from_slice::<crate::updater::Release>(&bytes)
                .map(|value| serde_json::to_string(&value).unwrap())
                .map_err(|error| error.to_string()),
            "signed" => serde_json::from_slice::<crate::updater::SignedRelease>(&bytes)
                .map(|value| serde_json::to_string(&value).unwrap())
                .map_err(|error| error.to_string()),
            other => crate::updater::recorder_hooks::json(other, &bytes),
        };
        match result {
            Ok(text) => writeln!(out, "ok {}", hex(text.as_bytes())).unwrap(),
            Err(error) => writeln!(out, "err {error}").unwrap(),
        }
    }
    ExitCode::SUCCESS
}

/// `floats`: each line the hex bits of a double; serde_json's text.
fn floats() -> ExitCode {
    let mut out = std::io::stdout().lock();
    for line in lines() {
        let value = f64::from_bits(u64::from_str_radix(&line, 16).unwrap());
        writeln!(out, "{}", serde_json::to_string(&value).unwrap()).unwrap();
    }
    ExitCode::SUCCESS
}

/// `wiremap`: each line a hex payload; `ok <re-encoded>` or `err <message>`.
fn wiremap() -> ExitCode {
    let mut out = std::io::stdout().lock();
    for line in lines() {
        match WireMap::decode(&unhex(&line)) {
            Ok(map) => {
                let mut view = String::new();
                for key in ["a", "b", "flag", "n", "x"] {
                    view.push_str(&format!(
                        " {key}={:?}/{:?}/{:?}",
                        map.text(key),
                        map.integer(key),
                        map.boolean(key)
                    ));
                }
                writeln!(out, "ok {}{view}", hex(&map.encode())).unwrap()
            }
            Err(error) => writeln!(out, "err {error}").unwrap(),
        }
    }
    ExitCode::SUCCESS
}

/// `ws`: each line `<url> [<hex text>]`: opens it (development mode), sends
/// the text once open, and reports the answers and events until it fails,
/// closes or three events were seen.
fn ws() -> ExitCode {
    let mut out = std::io::stdout().lock();
    for line in lines() {
        let (url, text) = line.split_once(' ').map_or((line.as_str(), None), |(u, t)| (u, Some(t)));
        let mut module = crate::modules::websocket::WebSockets::new(true);
        let call = |module: &mut crate::modules::websocket::WebSockets, method: &str, map: WireMap| {
            let (reply, answer) = Reply::channel();
            module.call(method, &map.encode(), reply);
            answer.recv_timeout(Duration::from_secs(20)).ok()
        };
        let mut row = Vec::new();
        let Some((status, payload)) = call(&mut module, "open", WireMap::new().with("url", url)) else {
            writeln!(out, "none").unwrap();
            continue;
        };
        if status != 1 {
            writeln!(out, "open {status} {}", String::from_utf8_lossy(&payload)).unwrap();
            continue;
        }
        let id = WireMap::decode(&payload).unwrap().text("id").unwrap().to_owned();
        for _ in 0..3 {
            match call(&mut module, "next", WireMap::new().with("id", id.as_str())) {
                Some((1, payload)) => {
                    let event = WireMap::decode(&payload).unwrap();
                    let kind = event.integer("kind").unwrap_or(0);
                    row.push(format!("{kind}:{}", event.text("text").unwrap_or("")));
                    if kind == 1 {
                        if let Some(text) = text {
                            let text = String::from_utf8(unhex(text)).unwrap();
                            let sent = call(&mut module, "send", WireMap::new().with("id", id.as_str()).with("text", text));
                            row.push(format!("send:{}", sent.map_or(0, |(status, _)| status)));
                        }
                    }
                    if kind >= 3 {
                        break;
                    }
                }
                Some((status, payload)) => {
                    row.push(format!("next {status} {}", String::from_utf8_lossy(&payload)));
                    break;
                }
                None => {
                    row.push(String::from("timeout"));
                    break;
                }
            }
        }
        let _ = call(&mut module, "close", WireMap::new().with("id", id.as_str()));
        writeln!(out, "ok {}", row.join(" | ")).unwrap();
    }
    ExitCode::SUCCESS
}

pub fn main() -> ExitCode {
    let arguments: Vec<String> = std::env::args().skip(1).collect();
    match arguments.first().map(String::as_str) {
        Some("trace") => trace(&arguments[1..]),
        Some("json") => json(&arguments[1]),
        Some("floats") => floats(),
        Some("wiremap") => wiremap(),
        Some("ws") => ws(),
        Some(other) => crate::updater::recorder_hooks::command(other, &arguments[1..]),
        None => {
            eprintln!("usage: pam-host-recorder <command> ...");
            ExitCode::from(64)
        }
    }
}
