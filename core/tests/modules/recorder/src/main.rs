//! Replays the stage 5h parity cases (core/tests/modules/gen_cases.py)
//! against the Rust render core: module requests and their responses, the
//! i18n catalogs, and the helpers the modules share. driver.c prints the
//! same lines for the C core; the outputs must be identical.
//!
//! Usage: recorder <work directory> < cases

use std::collections::BTreeMap;
use std::fmt::Write as _;
use std::io::{BufRead, Write as _};
use std::path::{Path, PathBuf};
use std::sync::mpsc::{Receiver, RecvTimeoutError, TryRecvError};
use std::time::Duration;

use pam_desktop_ui::i18n::{self, Text};
use pam_desktop_ui::modules::channel::WatchChannel;
use pam_desktop_ui::modules::{self, Module, ModuleResult, Reply, support, system};
use pam_desktop_ui::shell::MenuRole;
use pam_desktop_ui::wiremap::WireMap;

mod net;

const TEXTS: [Text; 34] = [
    Text::Ok,
    Text::Search,
    Text::OpenLink,
    Text::Copy,
    Text::CopyText,
    Text::CopyFile,
    Text::CopyFiles,
    Text::SendByEmail,
    Text::OpenWith,
    Text::ShowInFolder,
    Text::ErrorTitle,
    Text::ErrorMessage,
    Text::TryAgain,
    Text::About,
    Text::AboutApp,
    Text::Hide,
    Text::HideApp,
    Text::HideOthers,
    Text::ShowAll,
    Text::Quit,
    Text::QuitApp,
    Text::Undo,
    Text::Redo,
    Text::Cut,
    Text::Paste,
    Text::SelectAll,
    Text::Minimize,
    Text::Zoom,
    Text::EnterFullScreen,
    Text::Close,
    Text::Window,
    Text::Edit,
    Text::Services,
    Text::Settings,
];

const ROLES: [MenuRole; 16] = [
    MenuRole::Quit,
    MenuRole::About,
    MenuRole::Preferences,
    MenuRole::Undo,
    MenuRole::Redo,
    MenuRole::Cut,
    MenuRole::Copy,
    MenuRole::Paste,
    MenuRole::SelectAll,
    MenuRole::Minimize,
    MenuRole::Zoom,
    MenuRole::ToggleFullScreen,
    MenuRole::CloseWindow,
    MenuRole::Hide,
    MenuRole::HideOthers,
    MenuRole::ShowAll,
];

fn hex(bytes: &[u8]) -> String {
    let mut text = String::from("x");
    for byte in bytes {
        let _ = write!(text, "{byte:02x}");
    }
    text
}

fn unhex(token: &str) -> Vec<u8> {
    let digits = token.strip_prefix('x').unwrap_or(token).as_bytes();
    digits
        .chunks(2)
        .map(|pair| u8::from_str_radix(std::str::from_utf8(pair).unwrap(), 16).unwrap())
        .collect()
}

fn text_of(token: &str) -> String {
    String::from_utf8(unhex(token)).unwrap()
}

struct State {
    work: PathBuf,
    out: String,
    modules: BTreeMap<String, Box<dyn Module>>,
    linking: Option<system::Linking>,
    outstanding: BTreeMap<u64, Receiver<ModuleResult>>,
    watch: Option<WatchChannel<WireMap>>,
    fake: net::SharedFake,
}

impl State {
    fn case_dir(&self) -> PathBuf {
        self.work.join("c")
    }

    fn line(&mut self, line: &str) {
        self.out.push_str(line);
        self.out.push('\n');
    }

    fn reply(&mut self, id: u64) -> Reply {
        let (reply, receiver) = Reply::channel();
        self.outstanding.insert(id, receiver);
        reply
    }

    /// Prints every answer available now, by request id.
    fn drain(&mut self, wait_for: Option<(u64, u64)>) {
        let mut answers = BTreeMap::new();
        if let Some((id, ms)) = wait_for
            && let Some(receiver) = self.outstanding.get(&id)
        {
            match receiver.recv_timeout(Duration::from_millis(ms)) {
                Ok(answer) => {
                    answers.insert(id, answer);
                    self.outstanding.remove(&id);
                }
                Err(RecvTimeoutError::Disconnected) => {
                    self.outstanding.remove(&id);
                }
                Err(RecvTimeoutError::Timeout) => {}
            }
        }
        let ids: Vec<u64> = self.outstanding.keys().copied().collect();
        for id in ids {
            match self.outstanding[&id].try_recv() {
                Ok(answer) => {
                    answers.insert(id, answer);
                    self.outstanding.remove(&id);
                }
                // A dropped reply never answers: C cannot tell it apart
                // from one still parked, so nothing is printed.
                Err(TryRecvError::Disconnected) => {
                    self.outstanding.remove(&id);
                }
                Err(TryRecvError::Empty) => {}
            }
        }
        for (id, (status, payload)) in answers {
            let line = format!("a {id} {status} {}", net::norm_hex(&payload));
            self.line(&line);
        }
    }

    fn reset_case(&mut self) {
        self.modules.clear();
        self.linking = None;
        self.watch = None;
        self.outstanding.clear();
        net::clear(&self.fake);
        let _ = std::fs::remove_dir_all(self.case_dir());
        std::fs::create_dir_all(self.case_dir()).unwrap();
    }

    fn create(&mut self, name: &str, argument: Option<&str>) {
        let data = self.case_dir().join("data");
        let cache = self.case_dir().join("cache");
        let module: Box<dyn Module> = match name {
            "timers" => Box::new(modules::timers::Timers::new()),
            "storage" => Box::new(modules::storage::Storage::new(&data)),
            "device" => Box::new(system::Device::default()),
            "permissions" => Box::new(system::Permissions),
            "linking" => {
                let initial = argument.filter(|a| *a != "-").map(text_of);
                let linking = system::Linking::new(initial);
                self.linking = Some(linking.clone());
                Box::new(linking)
            }
            "cache" => Box::new(system::Cache::new(&cache)),
            "background" => Box::new(system::Background::default()),
            "toast" => Box::new(system::Toast),
            "files" | "http" | "image" => self.net_create(name, argument),
            other => panic!("unknown module {other}"),
        };
        self.modules.insert(name.to_owned(), module);
    }

    fn i18n(&mut self, tag: &str) {
        i18n::set_locale(tag);
        let mut line = String::from("i");
        for text in TEXTS {
            line.push(' ');
            line.push_str(&hex(i18n::text(text).as_bytes()));
        }
        let apps: [Option<&str>; 4] = [None, Some(""), Some("Caixa \u{c7}"), Some("{app}")];
        for role in ROLES {
            for app in apps {
                line.push(' ');
                line.push_str(&hex(i18n::menu_role(role, app).as_bytes()));
            }
        }
        for label in ["", " ", "\u{2003}\t", "Mine", " x "] {
            for role in [None, Some(MenuRole::Paste), Some(MenuRole::Quit)] {
                line.push(' ');
                line.push_str(&hex(i18n::menu_label(label, role, Some("Caja")).as_bytes()));
            }
        }
        for text in [Text::AboutApp, Text::QuitApp, Text::HideApp, Text::Ok] {
            line.push(' ');
            line.push_str(&hex(i18n::text_with_app(text, "A{app}B").as_bytes()));
        }
        self.line(&line);
    }

    fn tree(&mut self) {
        let mut files = Vec::new();
        let mut stack = vec![self.case_dir()];
        while let Some(directory) = stack.pop() {
            let Ok(entries) = std::fs::read_dir(&directory) else {
                continue;
            };
            for entry in entries.filter_map(Result::ok) {
                let path = entry.path();
                let Ok(metadata) = entry.metadata() else {
                    continue;
                };
                if metadata.is_dir() {
                    stack.push(path);
                } else {
                    let relative = path
                        .strip_prefix(self.case_dir())
                        .unwrap()
                        .to_string_lossy()
                        .into_owned();
                    // Sorted as printed: UUIDs normalized first.
                    let mut bytes = relative.into_bytes();
                    net::norm_uuids(&mut bytes);
                    files.push((String::from_utf8_lossy(&bytes).into_owned(), metadata.len()));
                }
            }
        }
        files.sort();
        for (path, size) in files {
            let line = format!("t {} {size}", net::norm_hex(path.as_bytes()));
            self.line(&line);
        }
    }

    fn command(&mut self, words: &[&str]) {
        match words[0] {
            "case" => {
                self.reset_case();
                let line = format!("case {}", words[1]);
                self.line(&line);
            }
            "end" => {
                self.drain(None);
                self.modules.clear();
                self.linking = None;
                self.watch = None;
                self.outstanding.clear();
                self.line("end");
            }
            "new" => self.create(words[1], words.get(2).copied()),
            "call" => {
                let id: u64 = words[1].parse().unwrap();
                let method = text_of(words[3]);
                let payload = unhex(words[4]);
                let wait: u64 = words[5].parse().unwrap();
                let reply = self.reply(id);
                match self.modules.get_mut(words[2]) {
                    Some(module) => module.call(&method, &payload, reply),
                    None => panic!("no module {}", words[2]),
                }
                self.drain(Some((id, wait)));
            }
            "reset" => {
                if let Some(module) = self.modules.get_mut(words[1]) {
                    module.reset();
                }
                self.drain(None);
            }
            "drop" => {
                self.modules.remove(words[1]);
                if words[1] == "linking" {
                    self.linking = None;
                }
                self.drain(None);
            }
            "deliver" => {
                if let Some(linking) = &self.linking {
                    linking.deliver(&text_of(words[1]));
                }
                self.drain(None);
            }
            "sleep" => {
                std::thread::sleep(Duration::from_millis(words[1].parse().unwrap()));
                self.drain(None);
            }
            "write" => {
                let path = self.case_dir().join(text_of(words[1]));
                std::fs::create_dir_all(path.parent().unwrap()).unwrap();
                let size: usize = words[2].parse().unwrap();
                std::fs::write(path, vec![0_u8; size]).unwrap();
            }
            "writefile" => {
                let path = self.case_dir().join(text_of(words[1]));
                std::fs::create_dir_all(path.parent().unwrap()).unwrap();
                std::fs::write(path, unhex(words[2])).unwrap();
            }
            "file" => {
                let path = self.case_dir().join(text_of(words[1]));
                let line = match std::fs::read(path) {
                    Ok(bytes) => format!("f {}", hex(&bytes)),
                    Err(_) => String::from("f -"),
                };
                self.line(&line);
            }
            "tree" => self.tree(),
            "i18n" => self.i18n(&text_of(words[1])),
            "setenv" => {
                // SAFETY: the recorder is single threaded while it changes
                // the environment (no module thread reads it).
                unsafe {
                    if words[2] == "-" {
                        std::env::remove_var(words[1]);
                    } else {
                        std::env::set_var(words[1], text_of(words[2]));
                    }
                }
            }
            "locale" => {
                let line = format!("l {}", hex(system::locale_tag().as_bytes()));
                self.line(&line);
            }
            "tz" => {
                let line = format!("z {}", hex(system::time_zone().as_bytes()));
                self.line(&line);
            }
            "canopen" => {
                let line = format!("o {}", u8::from(system::can_open_url(&text_of(words[1]))));
                self.line(&line);
            }
            "sha" => {
                let line = format!("h {}", support::sha256_hex(&unhex(words[1])));
                self.line(&line);
            }
            "reqmap" => {
                let line = match modules::request_map(&unhex(words[1])) {
                    Ok(map) => format!("q ok {}", hex(&map.encode())),
                    Err(error) => format!("q err {}", hex(error.as_bytes())),
                };
                self.line(&line);
            }
            "required" => {
                let line = match modules::request_map(&unhex(words[1])) {
                    Ok(map) => match support::required_text(&map, &text_of(words[2])) {
                        Ok(text) => format!("r ok {}", hex(text.as_bytes())),
                        Err(error) => format!("r err {}", hex(error.as_bytes())),
                    },
                    Err(_) => String::from("r bad"),
                };
                self.line(&line);
            }
            "wnew" => self.watch = Some(WatchChannel::new()),
            "woffer" | "wfinish" => {
                let value = WireMap::decode(&unhex(words[1])).unwrap();
                if let Some(watch) = &self.watch {
                    if words[0] == "woffer" {
                        watch.offer(value);
                    } else {
                        watch.finish(value);
                    }
                }
                self.drain(None);
            }
            "wnext" => {
                let id: u64 = words[1].parse().unwrap();
                let reply = self.reply(id);
                if let Some(watch) = &self.watch {
                    watch.next_reply(reply);
                }
                self.drain(None);
            }
            "wclose" => {
                if let Some(watch) = &self.watch {
                    watch.close();
                }
                self.drain(None);
            }
            "wclosed" => {
                let closed = self.watch.as_ref().is_none_or(WatchChannel::is_closed);
                let line = format!("w {}", u8::from(closed));
                self.line(&line);
            }
            "wdrop" => {
                self.watch = None;
                self.drain(None);
            }
            other => {
                if !self.net_command(words) {
                    panic!("unknown command {other}")
                }
            }
        }
    }
}

fn main() {
    let work = PathBuf::from(std::env::args().nth(1).expect("usage: recorder <work directory>"));
    std::fs::create_dir_all(&work).unwrap();
    let mut state = State {
        work,
        out: String::new(),
        modules: BTreeMap::new(),
        linking: None,
        outstanding: BTreeMap::new(),
        watch: None,
        fake: net::new_fake(),
    };
    let stdin = std::io::stdin();
    let mut stdout = std::io::stdout().lock();
    for line in stdin.lock().lines() {
        let line = line.unwrap();
        let words: Vec<&str> = line.split_whitespace().collect();
        if words.is_empty() {
            continue;
        }
        state.command(&words);
        if state.out.len() > 1 << 16 {
            stdout.write_all(state.out.as_bytes()).unwrap();
            state.out.clear();
        }
    }
    stdout.write_all(state.out.as_bytes()).unwrap();
    let _ = Path::new("");
}
