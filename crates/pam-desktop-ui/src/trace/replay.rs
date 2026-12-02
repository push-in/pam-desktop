//! Plays the `Backend` calls of a trace (`>` lines) into a backend: the
//! replay mode that backends are compared with (same calls, same pixels).
//! Answers are ignored; completions of dialogs are dropped.

use super::codec::{Reader, Result};
use crate::backend::Backend;

/// What a line of a trace asks the replay to do.
#[derive(Debug, PartialEq, Eq)]
pub enum Step {
    /// A backend call was applied.
    Applied,
    /// A line that is not a backend call (inputs, worker messages, comments).
    Skipped,
    /// The live run captured its window here.
    Capture,
}

/// Applies one line of a trace to `backend`.
///
/// # Errors
///
/// When a backend call line does not parse.
pub fn apply<B: Backend>(backend: &mut B, line: &str) -> Result<Step> {
    if line == "< capture" {
        return Ok(Step::Capture);
    }
    let Some(call) = line.strip_prefix("> ") else {
        return Ok(Step::Skipped);
    };
    let call = call.split_once(" => ").map_or(call, |(call, _)| call);
    let (method, rest) = call.split_once(' ').unwrap_or((call, ""));
    let mut r = Reader::new(rest)?;
    let r = &mut r;
    match method {
        "worker" => return Ok(Step::Skipped),
        "set_asset_root" => {
            let root: std::path::PathBuf = r.get()?;
            backend.set_asset_root(&root);
        }
        "open_window" => backend.open_window(r.get()?, &r.get()?),
        "close_window" => backend.close_window(r.get()?),
        "window_metrics" => {
            let _ = backend.window_metrics(r.get()?);
        }
        "set_window_root" => backend.set_window_root(r.get()?, r.get()?),
        "set_window_overlays" => {
            let window = r.get()?;
            let overlays: Vec<u64> = r.get()?;
            backend.set_window_overlays(window, &overlays);
        }
        "create_view" => backend.create_view(r.get()?, r.get()?),
        "destroy_view" => backend.destroy_view(r.get()?),
        "set_children" => {
            let parent = r.get()?;
            let children: Vec<u64> = r.get()?;
            backend.set_children(parent, &children);
        }
        "set_frame" => backend.set_frame(r.get()?, r.get()?),
        "set_decoration" => backend.set_decoration(r.get()?, &r.get()?),
        "set_layer" => backend.set_layer(r.get()?, &r.get()?),
        "set_text" => {
            let id = r.get()?;
            let text: Option<crate::backend::TextContent> = r.get()?;
            backend.set_text(id, text.as_ref());
        }
        "set_text_geometry" => backend.set_text_geometry(r.get()?, r.get()?),
        "set_focusable" => backend.set_focusable(r.get()?, r.get()?),
        "set_key_capture" => {
            let id = r.get()?;
            let keys: String = r.get()?;
            backend.set_key_capture(id, &keys);
        }
        "set_text_input" => backend.set_text_input(r.get()?, r.get()?),
        "set_pointer_events" => backend.set_pointer_events(r.get()?, r.get()?, r.get()?),
        "set_accessibility" => {
            let id = r.get()?;
            let accessibility: Option<crate::accessibility::Accessibility> = r.get()?;
            backend.set_accessibility(id, accessibility.as_ref());
        }
        "focus" => backend.focus(r.get()?),
        "set_input_config" => backend.set_input_config(r.get()?, &r.get()?),
        "set_input_text" => {
            let id = r.get()?;
            let text: String = r.get()?;
            backend.set_input_text(id, &text, r.get()?);
        }
        "set_input_selection" => backend.set_input_selection(r.get()?, r.get()?, r.get()?),
        "load_image" => backend.load_image(r.get()?, r.get()?, r.get()?),
        "release_image" => backend.release_image(r.get()?),
        "set_image" => {
            let id = r.get()?;
            let image: Option<crate::backend::ImageContent> = r.get()?;
            backend.set_image(id, image.as_ref());
        }
        "text_index_at" => {
            let _ = backend.text_index_at(r.get()?, r.get()?);
        }
        "set_text_selection" => backend.set_text_selection(r.get()?, r.get()?),
        "begin_text_drag" => {
            let window = r.get()?;
            let source = r.get()?;
            let text: String = r.get()?;
            backend.begin_text_drag(window, source, &text);
        }
        "announce" => {
            let message: String = r.get()?;
            let _ = backend.announce(&message, r.get()?);
        }
        "print_document" => backend.print_document(r.get()?, r.get()?, Box::new(|_| {})),
        "share" => {
            let _ = backend.share(r.get()?, &r.get()?);
        }
        "set_content_protection" => {
            let _ = backend.set_content_protection(r.get()?);
        }
        "screen_reader_active" => {
            let _ = backend.screen_reader_active();
        }
        "composites_backdrop_boxes" => {
            let _ = backend.composites_backdrop_boxes();
        }
        "set_media" => backend.set_media(r.get()?, &r.get()?),
        "media_position" => {
            let _ = backend.media_position(r.get()?);
        }
        "set_web_view" => backend.set_web_view(r.get()?, &r.get()?),
        "set_drawing" => {
            let id = r.get()?;
            let commands: Vec<crate::backend::DrawCommand> = r.get()?;
            backend.set_drawing(id, &commands);
        }
        "set_scroll_content" => backend.set_scroll_content(r.get()?, r.get()?),
        "set_scroll_config" => backend.set_scroll_config(r.get()?, &r.get()?),
        "scroll_to" => backend.scroll_to(r.get()?, r.get()?, r.get()?),
        "measure_text" => {
            let block = r.get()?;
            let _ = backend.measure_text(&block, r.get()?);
        }
        "text_control_metrics" => {
            let _ = backend.text_control_metrics(&r.get()?);
        }
        // Frames and wakes would only feed a runtime; a replay has none.
        "request_frame" | "schedule_wake" => return Ok(Step::Skipped),
        "clipboard_set_text" => {
            let text: String = r.get()?;
            backend.clipboard_set_text(&text);
        }
        // Dialogs and the clipboard read are not replayed: they would block
        // on a person (their outcome is in the trace's inputs).
        "clipboard_text" | "show_alert" | "popup_menu" | "pick_files" => return Ok(Step::Skipped),
        "set_appearance" => backend.set_appearance(r.get()?),
        "set_menu_bar" => {
            let menu: Vec<crate::shell::MenuNode> = r.get()?;
            backend.set_menu_bar(&menu);
        }
        "set_tray" => {
            let tray: Option<crate::shell::TrayConfig> = r.get()?;
            backend.set_tray(tray.as_ref());
        }
        "notify" => backend.notify(&r.get()?),
        "window_command" => backend.window_command(r.get()?, &r.get()?),
        "window_state" => {
            let _ = backend.window_state(r.get()?);
        }
        "set_shortcuts" => {
            let shortcuts: Vec<crate::shell::Shortcut> = r.get()?;
            backend.set_shortcuts(&shortcuts);
        }
        "set_cursor" => backend.set_cursor(r.get()?, r.get()?),
        "set_tooltip" => {
            let id = r.get()?;
            let text: Option<String> = r.get()?;
            backend.set_tooltip(id, text.as_deref());
        }
        "begin_window_drag" => backend.begin_window_drag(r.get()?),
        // The replay decides when to quit (after its capture).
        "quit" => return Ok(Step::Skipped),
        other => return Err(format!("unknown backend call {other}")),
    }
    if !r.at_end() {
        return Err(format!("trailing values in: {line}"));
    }
    Ok(Step::Applied)
}

/// Applies every backend call of `trace` up to its `< capture` marker (or
/// its end). Answers how many calls were applied.
///
/// # Errors
///
/// On the first line that does not parse.
pub fn apply_until_capture<B: Backend>(backend: &mut B, trace: &str) -> Result<usize> {
    let mut applied = 0;
    for (number, line) in trace.lines().enumerate() {
        match apply(backend, line).map_err(|error| format!("line {}: {error}", number + 1))? {
            Step::Applied => applied += 1,
            Step::Skipped => {}
            Step::Capture => break,
        }
    }
    Ok(applied)
}
