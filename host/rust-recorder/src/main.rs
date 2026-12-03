#![allow(dead_code, unused_imports, unused_variables, unused_mut, clippy::all)]

mod bundle { include!(concat!(env!("OUT_DIR"), "/bundle.rs")); }
mod pe { include!(concat!(env!("OUT_DIR"), "/pe.rs")); }
mod console { include!(concat!(env!("OUT_DIR"), "/console.rs")); }
mod dev_links { include!(concat!(env!("OUT_DIR"), "/dev_links.rs")); }
mod http_client { include!(concat!(env!("OUT_DIR"), "/http_client.rs")); }
mod manifest { include!(concat!(env!("OUT_DIR"), "/manifest.rs")); }
mod paths { include!(concat!(env!("OUT_DIR"), "/paths.rs")); }
mod runtime_install { include!(concat!(env!("OUT_DIR"), "/runtime_install.rs")); }
mod updater { include!(concat!(env!("OUT_DIR"), "/updater.rs")); }
mod windows_php { include!(concat!(env!("OUT_DIR"), "/windows_php.rs")); }
mod modules {
    pub mod secure_storage { include!(concat!(env!("OUT_DIR"), "/modules_secure_storage.rs")); }
    pub mod sqlite { include!(concat!(env!("OUT_DIR"), "/modules_sqlite.rs")); }
    pub mod updates { include!(concat!(env!("OUT_DIR"), "/modules_updates.rs")); }
    pub mod websocket { include!(concat!(env!("OUT_DIR"), "/modules_websocket.rs")); }
}

mod record;

fn main() -> std::process::ExitCode {
    record::main()
}
