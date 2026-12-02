// Appended to updater.rs by build.rs: reaches the updater's private items.
use std::process::ExitCode;

pub fn json(kind: &str, bytes: &[u8]) -> Result<String, String> {
    match kind {
        "transaction" => serde_json::from_slice::<super::UpdateTransaction>(bytes)
            .map(|value| serde_json::to_string(&value).unwrap())
            .map_err(|error| error.to_string()),
        other => Err(format!("unknown json kind {other}")),
    }
}

pub fn command(name: &str, arguments: &[String]) -> ExitCode {
    eprintln!("unknown command {name}");
    ExitCode::from(64)
}
