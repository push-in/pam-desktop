// Appended to windows_php.rs by build.rs.
use super::*;

fn unhex(text: &str) -> Vec<u8> {
    (0..text.len() / 2)
        .map(|index| u8::from_str_radix(&text[2 * index..2 * index + 2], 16).unwrap())
        .collect()
}

/// "<https only 0|1> <connect ms> <stall ms> <limit> <hex url>": `get` with
/// the agent of `agent()`, its https rule and timeouts made testable.
pub fn download(line: &str) -> String {
    use ureq::tls::{RootCerts, TlsConfig, TlsProvider};
    let parts: Vec<&str> = line.split(' ').collect();
    let connect = std::time::Duration::from_millis(parts[1].parse().unwrap());
    let stall = std::time::Duration::from_millis(parts[2].parse().unwrap());
    let tls = TlsConfig::builder()
        .provider(TlsProvider::Rustls)
        .root_certs(RootCerts::PlatformVerifier)
        .build();
    let agent = ureq::Agent::new_with_config(
        ureq::Agent::config_builder()
            .tls_config(tls)
            .https_only(parts[0] == "1")
            .max_redirects(3)
            .timeout_resolve(Some(connect))
            .timeout_connect(Some(connect))
            .timeout_recv_response(Some(stall))
            .timeout_per_read(Some(stall))
            .user_agent(concat!("pam-desktop/", env!("CARGO_PKG_VERSION")))
            .build(),
    );
    let url = String::from_utf8(unhex(parts[4])).unwrap();
    match get(&agent, &url, parts[3].parse().unwrap(), None) {
        Ok(bytes) => {
            let digest: String = Sha256::digest(&bytes).iter().map(|b| format!("{b:02x}")).collect();
            format!("ok {} {digest}", bytes.len())
        }
        Err(error) => format!("err {error}"),
    }
}
