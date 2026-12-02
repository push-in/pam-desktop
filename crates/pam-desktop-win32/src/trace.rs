//! TEMPORARY (stage 9 of docs/rustless-plan.md): replays the backend calls
//! of a `.pdt` trace into this backend, captures the main window in process
//! (Direct2D into an offscreen bitmap, then a WIC PNG), plays an optional
//! input script of synthetic window messages and logs every backend event
//! as an `< event …` line. `backends/win32/replay/main.c` does exactly the
//! same with the C port, so the two runs can be compared under Wine or on
//! Windows. Remove with the Rust backend.

use std::collections::HashSet;
use std::fs::File;
use std::io::Write;
use std::path::Path;
use std::process::ExitCode;
use std::rc::Rc;

use pam_desktop_ui::backend::{BackendEvent, MAIN_WINDOW};
use pam_desktop_ui::runtime::EventQueue;
use pam_desktop_ui::trace::codec::{Pdt, Writer};
use pam_desktop_ui::trace::replay::{Step, apply};
use windows::Win32::Foundation::{GENERIC_WRITE, HWND, LPARAM, POINT, WPARAM};
use windows::Win32::Graphics::Gdi::ClientToScreen;
use windows::Win32::Graphics::Imaging::{
    CLSID_WICImagingFactory, GUID_ContainerFormatPng, GUID_WICPixelFormat32bppBGRA,
    IWICImagingFactory, WICBitmapEncoderNoCache,
};
use windows::Win32::System::Com::{CLSCTX_INPROC_SERVER, CoCreateInstance};
use windows::Win32::System::LibraryLoader::GetModuleHandleW;
use windows::Win32::System::Ole::OleUninitialize;
use windows::Win32::UI::Input::KeyboardAndMouse::{MAPVK_VK_TO_VSC, MapVirtualKeyW};
use windows::Win32::UI::WindowsAndMessaging::{
    DispatchMessageW, MSG, MsgWaitForMultipleObjects,
    PM_REMOVE, PeekMessageW, PostMessageW, QS_ALLINPUT, TranslateMessage, WM_CHAR, WM_KEYDOWN,
    WM_KEYUP, WM_LBUTTONDOWN, WM_LBUTTONUP, WM_MBUTTONDOWN, WM_MBUTTONUP, WM_MOUSEHWHEEL,
    WM_MOUSEMOVE, WM_MOUSEWHEEL, WM_QUIT, WM_RBUTTONDOWN, WM_RBUTTONUP,
};
use windows::core::HSTRING;

// MK_LBUTTON, MK_RBUTTON, MK_MBUTTON (WinUser.h).

use crate::app::App;
use crate::backend::Win32Backend;

struct Log {
    events: Rc<EventQueue>,
    file: Option<File>,
    decoded: HashSet<u64>,
    count: usize,
}

impl Log {
    fn drain(&mut self) {
        for event in self.events.take_all() {
            if let BackendEvent::ImageLoaded { key, .. } | BackendEvent::ImageFailed { key, .. } =
                event
            {
                self.decoded.insert(key);
            }
            self.count += 1;
            if let Some(file) = &mut self.file {
                let mut w = Writer::new("< event");
                event.put(&mut w);
                let _ = writeln!(file, "{}", w.finish());
            }
        }
    }
}

fn pump_for(app: &Rc<App>, log: &mut Log, ms: u32) {
    let start = std::time::Instant::now();
    loop {
        let mut message = MSG::default();
        // SAFETY: the standard message loop on this thread's queue.
        unsafe {
            while PeekMessageW(&mut message, None, 0, 0, PM_REMOVE).as_bool() {
                if message.message == WM_QUIT {
                    continue;
                }
                if !crate::window::capture_message(app, &message) {
                    let _ = TranslateMessage(&message);
                    DispatchMessageW(&message);
                }
            }
        }
        log.drain();
        let spent = start.elapsed().as_millis() as u64;
        if spent >= u64::from(ms) {
            break;
        }
        // SAFETY: waits for input on this thread's queue only.
        unsafe {
            MsgWaitForMultipleObjects(None, false, ms - spent as u32, QS_ALLINPUT);
        }
    }
}

fn awaited_image(line: &str) -> Option<u64> {
    let rest = line
        .strip_prefix("< event image-loaded ")
        .or_else(|| line.strip_prefix("< event image-failed "))?;
    let digits: String = rest.chars().take_while(char::is_ascii_digit).collect();
    digits.parse().ok()
}

fn write_png(path: &Path, pixels: &[u8], width: u32, height: u32) -> windows::core::Result<()> {
    // SAFETY: WIC calls on objects created here.
    unsafe {
        let factory: IWICImagingFactory =
            CoCreateInstance(&CLSID_WICImagingFactory, None, CLSCTX_INPROC_SERVER)?;
        let stream = factory.CreateStream()?;
        stream.InitializeFromFilename(&HSTRING::from(path), GENERIC_WRITE.0)?;
        let encoder = factory.CreateEncoder(&GUID_ContainerFormatPng, std::ptr::null())?;
        encoder.Initialize(&stream, WICBitmapEncoderNoCache)?;
        let mut frame = None;
        encoder.CreateNewFrame(&mut frame, std::ptr::null_mut())?;
        let frame = frame.ok_or_else(windows::core::Error::empty)?;
        frame.Initialize(None)?;
        frame.SetSize(width, height)?;
        let mut format = GUID_WICPixelFormat32bppBGRA;
        frame.SetPixelFormat(&mut format)?;
        if format != GUID_WICPixelFormat32bppBGRA {
            return Err(windows::core::Error::empty());
        }
        frame.WritePixels(height, width * 4, pixels)?;
        frame.Commit()?;
        encoder.Commit()
    }
}

fn make_lparam(x: i32, y: i32) -> LPARAM {
    LPARAM(((y as u16 as u32) << 16 | (x as u16 as u32)) as isize)
}

/// One step of the input script (see backends/win32/replay/main.c).
fn input_step(app: &Rc<App>, log: &mut Log, hwnd: HWND, scale: f32, line: &str) -> bool {
    let words: Vec<&str> = line.split_whitespace().collect();
    let Some(&verb) = words.first() else {
        return true;
    };
    if verb.starts_with('#') {
        return true;
    }
    let post = |message: u32, wparam: usize, lparam: LPARAM| {
        // SAFETY: posting to our own window.
        unsafe {
            let _ = PostMessageW(Some(hwnd), message, WPARAM(wparam), lparam);
        }
    };
    match verb {
        "wait" => {
            let Some(ms) = words.get(1).and_then(|value| value.parse().ok()) else {
                return false;
            };
            pump_for(app, log, ms);
            return true;
        }
        "char" => {
            let Some(text) = words.get(1) else {
                return false;
            };
            for unit in text.encode_utf16() {
                post(WM_CHAR, usize::from(unit), LPARAM(1));
            }
        }
        "key" => {
            let Some(vk) = words.get(1).and_then(|value| u32::from_str_radix(value, 16).ok())
            else {
                return false;
            };
            // SAFETY: a pure table lookup.
            let scan = unsafe { MapVirtualKeyW(vk, MAPVK_VK_TO_VSC) };
            post(WM_KEYDOWN, vk as usize, LPARAM((1 | (scan << 16)) as isize));
            post(
                WM_KEYUP,
                vk as usize,
                LPARAM((1 | (scan << 16) | (1 << 30) | (1 << 31)) as isize),
            );
        }
        _ => {
            let (Some(x), Some(y)) = (
                words.get(1).and_then(|value| value.parse::<f32>().ok()),
                words.get(2).and_then(|value| value.parse::<f32>().ok()),
            ) else {
                return false;
            };
            let (x, y) = ((x * scale).round() as i32, (y * scale).round() as i32);
            match verb {
                "move" => post(WM_MOUSEMOVE, 0, make_lparam(x, y)),
                "down" | "up" => {
                    let down = verb == "down";
                    let (message, keys) = match words.get(3).copied() {
                        Some("secondary") => (
                            if down { WM_RBUTTONDOWN } else { WM_RBUTTONUP },
                            0x0002,
                        ),
                        Some("middle") => (
                            if down { WM_MBUTTONDOWN } else { WM_MBUTTONUP },
                            0x0010,
                        ),
                        _ => (
                            if down { WM_LBUTTONDOWN } else { WM_LBUTTONUP },
                            0x0001,
                        ),
                    };
                    post(
                        message,
                        if down { keys as usize } else { 0 },
                        make_lparam(x, y),
                    );
                }
                "wheel" => {
                    let Some(delta) = words.get(3).and_then(|value| value.parse::<i16>().ok())
                    else {
                        return false;
                    };
                    let mut screen = POINT { x, y };
                    // SAFETY: converting a point of our own window.
                    unsafe {
                        let _ = ClientToScreen(hwnd, &mut screen);
                    }
                    let horizontal = words.get(4) == Some(&"horizontal");
                    post(
                        if horizontal {
                            WM_MOUSEHWHEEL
                        } else {
                            WM_MOUSEWHEEL
                        },
                        (delta as u16 as usize) << 16,
                        make_lparam(screen.x, screen.y),
                    );
                }
                _ => return false,
            }
        }
    }
    pump_for(app, log, 0);
    true
}

/// `trace_replay <trace.pdt> <capture.png> [settle-ms] [input-script|-] [events.pdt]`.
#[must_use]
pub fn replay(
    application_id: &str,
    trace: &Path,
    capture: &Path,
    settle_ms: u32,
    input_script: Option<&Path>,
    events_out: Option<&Path>,
) -> ExitCode {
    let Ok(text) = std::fs::read_to_string(trace) else {
        eprintln!("pam-desktop replay: cannot read {}", trace.display());
        return ExitCode::FAILURE;
    };
    crate::backend::prepare_process(application_id);
    // The pointer out of the way (the bottom-right pixel of the screen): a
    // window opening under it gets a mouse move at an unpredictable time.
    // SAFETY: plain Win32 calls without pointers.
    unsafe {
        use windows::Win32::UI::WindowsAndMessaging::{
            GetSystemMetrics, SM_CXVIRTUALSCREEN, SM_CYVIRTUALSCREEN, SM_XVIRTUALSCREEN,
            SM_YVIRTUALSCREEN, SetCursorPos,
        };
        let _ = SetCursorPos(
            GetSystemMetrics(SM_XVIRTUALSCREEN) + GetSystemMetrics(SM_CXVIRTUALSCREEN) - 1,
            GetSystemMetrics(SM_YVIRTUALSCREEN) + GetSystemMetrics(SM_CYVIRTUALSCREEN) - 1,
        );
    }
    let events = EventQueue::new();
    let file = match events_out.map(File::create) {
        Some(Ok(file)) => Some(file),
        Some(Err(error)) => {
            eprintln!("pam-desktop replay: cannot write the events: {error}");
            return ExitCode::FAILURE;
        }
        None => None,
    };
    let mut log = Log {
        events: Rc::clone(&events),
        file,
        decoded: HashSet::new(),
        count: 0,
    };
    // SAFETY: the module handle of this process.
    let instance = unsafe { GetModuleHandleW(None) }
        .map(Into::into)
        .unwrap_or_default();
    let app = match App::install(instance, application_id, Rc::clone(&events)) {
        Ok(app) => app,
        Err(error) => {
            eprintln!(
                "pam-desktop replay: could not start the Windows backend: {}",
                error.message()
            );
            return ExitCode::FAILURE;
        }
    };
    crate::window::register_class(&app);
    let mut backend = Win32Backend::new(Rc::clone(&app));
    let (mut applied, mut failed, mut waited) = (0_usize, false, 0_u32);
    for (number, line) in text.lines().enumerate() {
        if let Some(key) = awaited_image(line) {
            log.drain();
            while !log.decoded.contains(&key) && waited < 10_000 {
                pump_for(&app, &mut log, 5);
                waited += 5;
            }
        }
        match apply(&mut backend, line) {
            Ok(Step::Applied) => {
                applied += 1;
                app.pump();
            }
            Ok(Step::Skipped) => {}
            Ok(Step::Capture) => break,
            Err(error) => {
                eprintln!("pam-desktop replay: line {}: {error}", number + 1);
                failed = true;
                break;
            }
        }
    }
    pump_for(&app, &mut log, settle_ms);
    let captured = app
        .with_state(|state| crate::render::capture_window(state, MAIN_WINDOW))
        .flatten();
    let (width, height) = captured
        .as_ref()
        .map_or((0, 0), |(_, width, height)| (*width, *height));
    let mut ok = match &captured {
        Some((pixels, width, height)) => match write_png(capture, pixels, *width, *height) {
            Ok(()) => true,
            Err(error) => {
                eprintln!(
                    "pam-desktop replay: cannot write {}: {}",
                    capture.display(),
                    error.message()
                );
                false
            }
        },
        None => {
            eprintln!("pam-desktop replay: capture failed");
            false
        }
    };
    log.drain();
    if let Some(file) = &mut log.file {
        let _ = writeln!(file, "# capture {width}x{height}");
    }
    if let Some(script) = input_script {
        let window = app
            .with_state(|state| {
                state
                    .scene
                    .windows
                    .get(&MAIN_WINDOW)
                    .map(|entry| (entry.hwnd, entry.scale()))
            })
            .flatten();
        match (std::fs::read_to_string(script), window) {
            (Ok(script), Some((hwnd, scale))) => {
                for (number, line) in script.lines().enumerate() {
                    if !input_step(&app, &mut log, hwnd, scale, line) {
                        eprintln!("pam-desktop replay: input line {} is malformed", number + 1);
                        failed = true;
                        break;
                    }
                }
                pump_for(&app, &mut log, 50);
            }
            _ => {
                eprintln!("pam-desktop replay: no input script or no window");
                failed = true;
            }
        }
    }
    eprintln!(
        "pam-desktop replay: {applied} backend calls applied, {} events",
        log.count
    );
    app.quitting.set(true);
    crate::window::close_all(&app);
    pump_for(&app, &mut log, 20);
    app.uninstall();
    drop(backend);
    drop(app);
    // SAFETY: balances OleInitialize in prepare_process.
    unsafe { OleUninitialize() };
    ok &= !failed;
    if ok {
        ExitCode::SUCCESS
    } else {
        ExitCode::FAILURE
    }
}
