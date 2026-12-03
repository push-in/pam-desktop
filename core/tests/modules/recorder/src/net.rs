//! The files, http and image modules in the stage 5h parity recorder: a
//! scripted HTTP client and the helper calls. driver.c includes
//! net_commands.inc, the C twin; both print the same lines.

use std::io::Read;
use std::path::{Path, PathBuf};
use std::sync::atomic::{AtomicBool, AtomicUsize, Ordering};
use std::sync::{Arc, Mutex};
use std::time::Duration;

use pam_desktop_ui::modules::fetch::{HttpBody, HttpClient, HttpRequest, HttpResponse, UploadProgress};
use pam_desktop_ui::modules::{Module, files, http, image};
use pam_desktop_ui::wiremap::WireMap;
use sha2_free::sha256_hex;

use super::{State, hex, text_of, unhex};

/// UUIDs are random: both sides print them as `uuuuuuuu-uuuu-…`.
pub fn norm_uuids(bytes: &mut [u8]) {
    let hexdigit = |c: u8| c.is_ascii_digit() || (b'a'..=b'f').contains(&c);
    let mut i = 0;
    while i + 36 <= bytes.len() {
        let matched = (0..36).all(|k| {
            if matches!(k, 8 | 13 | 18 | 23) {
                bytes[i + k] == b'-'
            } else {
                hexdigit(bytes[i + k])
            }
        });
        if matched {
            for k in 0..36 {
                if bytes[i + k] != b'-' {
                    bytes[i + k] = b'u';
                }
            }
            i += 36;
        } else {
            i += 1;
        }
    }
}

pub fn norm_hex(bytes: &[u8]) -> String {
    let mut copy = bytes.to_vec();
    norm_uuids(&mut copy);
    hex(&copy)
}

fn raw_hex(bytes: &[u8]) -> String {
    hex(bytes)[1..].to_owned()
}

mod sha2_free {
    pub fn sha256_hex(bytes: &[u8]) -> String {
        pam_desktop_ui::modules::support::sha256_hex(bytes)
    }
}

// ---- the scripted client -------------------------------------------------------

#[derive(Clone, Copy, PartialEq, Eq)]
enum Mode {
    Ok,
    Fail,
    Hang,
    BodyErr,
    SendHang,
}

#[derive(Clone)]
struct Route {
    url: String,
    mode: Mode,
    status: u16,
    declared: Option<u64>,
    chunk: usize,
    headers: Vec<(String, String)>,
    body: Vec<u8>,
}

#[derive(Default)]
pub struct Fake {
    routes: Mutex<Vec<Route>>,
    log: Mutex<Vec<String>>,
    active: AtomicUsize,
}

pub type SharedFake = Arc<Fake>;

pub fn new_fake() -> SharedFake {
    Arc::new(Fake::default())
}

struct Client(SharedFake);

/// `wait_cancel`: polls the flag for up to five seconds.
fn wait_cancel(cancel: usize) -> bool {
    // SAFETY: the flag outlives the exchange (the module's job holds it).
    let flag = unsafe { &*(cancel as *const AtomicBool) };
    for _ in 0..5000 {
        if flag.load(Ordering::SeqCst) {
            return true;
        }
        std::thread::sleep(Duration::from_millis(1));
    }
    false
}

struct Body {
    bytes: Vec<u8>,
    at: usize,
    chunk: usize,
    mode: Mode,
    cancel: usize,
    fake: SharedFake,
}

impl Read for Body {
    fn read(&mut self, buffer: &mut [u8]) -> std::io::Result<usize> {
        if self.mode == Mode::Hang {
            let text = if wait_cancel(self.cancel) {
                "cancelled"
            } else {
                "hang timeout"
            };
            return Err(std::io::Error::other(text));
        }
        let left = self.bytes.len() - self.at;
        if left == 0 {
            if self.mode == Mode::BodyErr {
                return Err(std::io::Error::other("connection reset"));
            }
            return Ok(0);
        }
        let n = left.min(buffer.len()).min(self.chunk);
        buffer[..n].copy_from_slice(&self.bytes[self.at..self.at + n]);
        self.at += n;
        Ok(n)
    }
}

impl Drop for Body {
    fn drop(&mut self) {
        self.fake.active.fetch_sub(1, Ordering::SeqCst);
    }
}

fn read_request_body(
    body: HttpBody,
    progress: Option<UploadProgress<'_>>,
    cancel: &AtomicBool,
) -> (String, Vec<u8>, Result<(), String>) {
    let text = |error: std::io::Error| error.to_string();
    let (kind, mut reader, length): (&str, Box<dyn Read>, u64) = match body {
        HttpBody::None => ("none", Box::new(std::io::empty()), 0),
        HttpBody::Bytes(bytes) => {
            let length = bytes.len() as u64;
            ("bytes", Box::new(std::io::Cursor::new(bytes)), length)
        }
        HttpBody::File { path, length } => match std::fs::File::open(path) {
            Ok(file) => ("file", Box::new(file), length),
            Err(error) => return (String::from("file"), Vec::new(), Err(text(error))),
        },
        HttpBody::Stream { reader, length } => ("stream", reader, length),
    };
    let mut received = Vec::new();
    let mut buffer = vec![0_u8; 16 * 1024];
    let mut sent = 0_u64;
    while sent < length {
        if cancel.load(Ordering::Relaxed) {
            return (kind.into(), received, Err("cancelled".into()));
        }
        let wanted = usize::try_from(length - sent)
            .unwrap_or(usize::MAX)
            .min(buffer.len());
        let count = match reader.read(&mut buffer[..wanted]) {
            Ok(count) => count,
            Err(error) => return (kind.into(), received, Err(text(error))),
        };
        if count == 0 {
            return (kind.into(), received, Err("request body ended early".into()));
        }
        received.extend_from_slice(&buffer[..count]);
        sent += count as u64;
        if let Some(progress) = progress {
            progress(sent, length);
        }
    }
    (kind.into(), received, Ok(()))
}

impl HttpClient for Client {
    fn send(
        &self,
        request: HttpRequest,
        progress: Option<UploadProgress<'_>>,
        cancel: &AtomicBool,
    ) -> Result<HttpResponse, String> {
        let fake = &self.0;
        fake.active.fetch_add(1, Ordering::SeqCst);
        let mut entry = format!(
            "h {} {} ",
            request.method,
            raw_hex(request.url.as_bytes())
        );
        let mut headers = String::new();
        for (name, value) in &request.headers {
            headers.push_str(&format!("{name}: {value}\n"));
        }
        let mut headers = headers.into_bytes();
        norm_uuids(&mut headers); // the multipart boundary
        entry.push_str(&raw_hex(&headers));
        let connect = request.connect_timeout.as_millis();
        let read = request.read_timeout.as_millis();
        let total = request.total_timeout.map_or(0, |timeout| timeout.as_millis());
        let follow = u8::from(request.follow_redirects);
        let url = request.url.clone();
        let (kind, mut body, outcome) = read_request_body(request.body, progress, cancel);
        norm_uuids(&mut body);
        entry.push_str(&format!(
            " {kind} {connect} {read} {total} {follow} {} ",
            body.len()
        ));
        if body.len() <= 4096 {
            entry.push_str(&raw_hex(&body));
        } else {
            entry.push_str(&format!("sha:{}", sha256_hex(&body)));
        }
        let found = {
            let routes = fake.routes.lock().unwrap();
            let found = routes.iter().rev().find(|route| route.url == url).cloned();
            fake.log.lock().unwrap().push(entry);
            found
        };
        let result = match (outcome, found) {
            (Err(error), _) => Err(error),
            (Ok(()), None) => Err(String::from("no route")),
            (Ok(()), Some(route)) => match route.mode {
                Mode::Fail => Err(String::from_utf8(route.body).unwrap()),
                Mode::SendHang => Err(if wait_cancel(std::ptr::from_ref(cancel) as usize) {
                    String::from("cancelled")
                } else {
                    String::from("hang timeout")
                }),
                _ => {
                    let reader = Body {
                        bytes: route.body,
                        at: 0,
                        chunk: route.chunk.max(1),
                        mode: route.mode,
                        cancel: std::ptr::from_ref(cancel) as usize,
                        fake: Arc::clone(fake),
                    };
                    return Ok(HttpResponse {
                        status: route.status,
                        headers: route.headers,
                        content_length: route.declared,
                        body: Box::new(reader),
                    });
                }
            },
        };
        fake.active.fetch_sub(1, Ordering::SeqCst);
        result
    }
}

pub fn client(fake: &SharedFake) -> Arc<dyn HttpClient> {
    Arc::new(Client(Arc::clone(fake)))
}

fn settle(fake: &SharedFake) {
    for _ in 0..20000 {
        if fake.active.load(Ordering::SeqCst) == 0 {
            break;
        }
        std::thread::sleep(Duration::from_millis(1));
    }
    std::thread::sleep(Duration::from_millis(40));
}

pub fn clear(fake: &SharedFake) {
    fake.routes.lock().unwrap().clear();
    fake.log.lock().unwrap().clear();
}

// ---- helpers -------------------------------------------------------------------------

impl State {
    fn sandbox(&self) -> PathBuf {
        files::sandbox_root(&self.case_dir().join("data"))
    }

    fn case_relative(&self, path: &Path) -> String {
        let base = std::fs::canonicalize(self.case_dir()).ok();
        let text = path.to_string_lossy().into_owned();
        match base.and_then(|base| path.strip_prefix(base).ok().map(Path::to_path_buf)) {
            Some(rest) => norm_hex(rest.to_string_lossy().as_bytes()),
            None => norm_hex(text.as_bytes()),
        }
    }

    pub fn net_create(&self, name: &str, argument: Option<&str>) -> Box<dyn Module> {
        let data = self.case_dir().join("data");
        let assets = self.case_dir().join("assets");
        let cache = self.case_dir().join("cache");
        match name {
            "files" => Box::new(files::Files::new(&data, &assets, client(&self.fake))),
            "http" => Box::new(http::Http::new(
                &files::sandbox_root(&data),
                client(&self.fake),
                argument == Some("1"),
            )),
            _ => Box::new(image::ImagePrefetch::new(&cache, client(&self.fake))),
        }
    }

    fn reference(&self, line: &mut String, reference: &files::FileReference) {
        line.push(' ');
        line.push_str(&norm_hex(reference.path.as_bytes()));
        line.push(' ');
        line.push_str(&norm_hex(reference.name.as_bytes()));
        line.push(' ');
        line.push_str(&hex(reference.mime_type.as_bytes()));
        line.push_str(&format!(" {}", reference.size));
    }

    /// The commands of net_commands.inc; false when `words` is none of them.
    pub fn net_command(&mut self, words: &[&str]) -> bool {
        match words[0] {
            "route" => {
                let mode = match words[2] {
                    "fail" => Mode::Fail,
                    "hang" => Mode::Hang,
                    "bodyerr" => Mode::BodyErr,
                    "sendhang" => Mode::SendHang,
                    _ => Mode::Ok,
                };
                let headers = text_of(words[6])
                    .split('\n')
                    .filter_map(|line| {
                        line.split_once(':')
                            .map(|(name, value)| (name.to_owned(), value.to_owned()))
                    })
                    .collect();
                let route = Route {
                    url: text_of(words[1]),
                    mode,
                    status: words[3].parse().unwrap(),
                    declared: (words[4] != "-").then(|| words[4].parse().unwrap()),
                    chunk: words[5].parse().unwrap(),
                    headers,
                    body: unhex(words[7]),
                };
                self.fake.routes.lock().unwrap().push(route);
            }
            "settle" => {
                settle(&self.fake);
                self.drain(None);
            }
            "awaitactive" => {
                for _ in 0..2000 {
                    if self.fake.active.load(Ordering::SeqCst) > 0 {
                        break;
                    }
                    std::thread::sleep(Duration::from_millis(1));
                }
                std::thread::sleep(Duration::from_millis(5));
            }
            "log" => {
                settle(&self.fake);
                let mut log = std::mem::take(&mut *self.fake.log.lock().unwrap());
                log.sort();
                for entry in log {
                    self.line(&entry);
                }
                self.drain(None);
            }
            "url" => {
                let line = match http::parse_url(&text_of(words[1])) {
                    None => String::from("u -"),
                    Some(url) => format!(
                        "u {} {} {} {} {} {}",
                        hex(url.scheme.as_bytes()),
                        hex(url.host.as_bytes()),
                        url.port.map_or(String::from("-"), |port| port.to_string()),
                        u8::from(url.credentials),
                        u8::from(url.is_loopback()),
                        hex(url.origin().as_bytes())
                    ),
                };
                self.line(&line);
            }
            "mime" => {
                let line = format!("m {}", hex(files::mime_for_name(&text_of(words[1])).as_bytes()));
                self.line(&line);
            }
            "exts" => {
                let mut line = String::from("x");
                for extension in files::extensions_for_mime(&text_of(words[1])) {
                    line.push(' ');
                    line.push_str(extension);
                }
                self.line(&line);
            }
            "resolve" | "uri" => {
                let text = text_of(words[1]);
                let root = self.sandbox();
                let line = if words[0] == "uri" {
                    match files::resolve_uri(&root, &text) {
                        Some(path) => format!("r {}", self.case_relative(&path)),
                        None => String::from("r -"),
                    }
                } else {
                    match files::resolve(&root, &text) {
                        Ok(path) => format!("r {}", self.case_relative(&path)),
                        Err(error) => format!("r! {}", hex(error.as_bytes())),
                    }
                };
                self.line(&line);
            }
            "pick" | "importsel" => {
                let payload = unhex(words[1]);
                let line = match pam_desktop_ui::modules::request_map(&payload) {
                    Err(error) => format!("p! {}", hex(error.to_string().as_bytes())),
                    Ok(request) => match files::pick_request(&request) {
                        Err(error) => format!("p! {}", hex(error.as_bytes())),
                        Ok(pick) if words[0] == "pick" => {
                            let kind = match pick.kind {
                                files::PickKind::Image => "image",
                                files::PickKind::Video => "video",
                                files::PickKind::Audio => "audio",
                                files::PickKind::Any => "any",
                                files::PickKind::Media => "media",
                            };
                            let mut line = format!(
                                "p {kind} {} {} {} {}",
                                pick.mime_type
                                    .as_deref()
                                    .map_or(String::from("-"), |mime| hex(mime.as_bytes())),
                                pick.maximum_bytes,
                                pick.limit,
                                pick.selection_bytes()
                            );
                            for extension in pick.extensions() {
                                line.push(' ');
                                line.push_str(extension);
                            }
                            line
                        }
                        Ok(pick) => {
                            let sources: Vec<PathBuf> = words[2..]
                                .iter()
                                .map(|word| self.case_dir().join(text_of(word)))
                                .collect();
                            match files::import_selection(&self.sandbox(), &sources, &pick) {
                                Ok(items) => {
                                    let mut line = format!("s {}", items.len());
                                    for item in &items {
                                        self.reference(&mut line, item);
                                    }
                                    line
                                }
                                Err(error) => format!("s! {}", hex(error.as_bytes())),
                            }
                        }
                    },
                };
                self.line(&line);
            }
            "import" => {
                let maximum: u64 = words[1].parse().unwrap();
                let source = self.case_dir().join(text_of(words[2]));
                let line = match files::import_picked(&self.sandbox(), &source, maximum) {
                    Ok(reference) => {
                        let mut line = String::from("i");
                        self.reference(&mut line, &reference);
                        line
                    }
                    Err(error) => format!("i! {}", hex(error.as_bytes())),
                };
                self.line(&line);
            }
            "imghdr" => {
                let mut line = String::from("g");
                for (name, value) in image::parse_request_headers(&text_of(words[1])) {
                    line.push_str(&format!(" {}:{}", hex(name.as_bytes()), hex(value.as_bytes())));
                }
                self.line(&line);
            }
            "fetch" => {
                let url = text_of(words[1]);
                let key = text_of(words[2]);
                let headers = image::parse_request_headers(&text_of(words[3]));
                let root = image::cache_root(&self.case_dir().join("cache"));
                let never = AtomicBool::new(false);
                let mut progress = (0_u64, 0_u64, 0_u64);
                let client = client(&self.fake);
                let outcome = image::fetch_to_cache_reporting(
                    client.as_ref(),
                    &root,
                    &url,
                    &key,
                    &headers,
                    &never,
                    &mut |received, total| {
                        progress.0 += 1;
                        progress.1 = received;
                        progress.2 = total;
                    },
                );
                let line = match outcome {
                    Ok(path) => format!(
                        "c {} {} {} {}",
                        self.case_relative(&path),
                        progress.0,
                        progress.1,
                        progress.2
                    ),
                    Err(error) => format!("c! {}", hex(error.as_bytes())),
                };
                self.line(&line);
            }
            "symlink" => {
                let target = text_of(words[1]);
                let link = self.case_dir().join(text_of(words[2]));
                std::fs::create_dir_all(link.parent().unwrap()).unwrap();
                let _ = std::os::unix::fs::symlink(target, link);
            }
            "mkdir" => {
                std::fs::create_dir_all(self.case_dir().join(text_of(words[1]))).unwrap();
            }
            _ => return false,
        }
        true
    }
}

#[allow(dead_code)]
fn unused(_: WireMap) {}
