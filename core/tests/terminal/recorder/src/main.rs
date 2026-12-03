//! Reads terminal parity cases (core/tests/terminal/README.md) and prints the
//! normalized snapshots of the Rust terminal: alacritty_terminal as
//! crates/pam-desktop-ui configures it, the crate's own listener behaviour,
//! and the crate's paint code (copied verbatim by build.rs).
//!
//!   pam-desktop-terminal-recorder <case>...

#![allow(dead_code)]

use std::cell::RefCell;
use std::fmt::Write as _;
use std::rc::Rc;

use alacritty_terminal::Term;
use alacritty_terminal::event::{Event as TermEvent, EventListener, WindowSize};
use alacritty_terminal::grid::{Dimensions, Scroll};
use alacritty_terminal::index::{Column, Line, Point as GridPoint, Side};
use alacritty_terminal::selection::{Selection, SelectionType};
use alacritty_terminal::term::cell::{Cell, Flags};
use alacritty_terminal::term::test::TermSize;
use alacritty_terminal::term::{Config, TermMode};
use alacritty_terminal::vte::ansi::{
    Color as AnsiColor, CursorShape, NamedColor, Processor, Rgb, StdSyncHandler,
};
use pam_desktop_ui::backend::{DrawCommand, Modifiers};
use pam_desktop_ui::color::Color;
use pam_desktop_ui::geometry::{Point, Rect, Size};
use pam_desktop_ui::terminal::{Theme, encode_key, grid_size, parse_palette, paste_bytes};
use pam_desktop_ui::text::{FontSpec, TextAlign};

include!(concat!(env!("OUT_DIR"), "/paint.rs"));

/// The cell the cases paint with: an 8 × 16 font, baseline at 12.
const CELL_W: f32 = 8.0;
const CELL_H: f32 = 16.0;
const BASELINE: f32 = 12.0;

#[derive(Default)]
struct Log {
    lines: Vec<String>,
    cols: usize,
    rows: usize,
}

/// The listener of crates/pam-desktop-ui/src/terminal.rs (`Listener`), with
/// the hub write and the notes recorded as lines.
#[derive(Clone)]
struct Listener {
    log: Rc<RefCell<Log>>,
}

impl EventListener for Listener {
    fn send_event(&self, event: TermEvent) {
        let mut log = self.log.borrow_mut();
        match event {
            TermEvent::PtyWrite(text) => {
                let line = format!("ev write {}", bytes(text.as_bytes()));
                log.lines.push(line);
            }
            TermEvent::Title(title) => {
                let title: String = title.chars().take(256).collect();
                let line = format!("ev title {}", string(&title));
                log.lines.push(line);
            }
            TermEvent::ResetTitle => log.lines.push("ev resettitle".to_owned()),
            TermEvent::Bell => log.lines.push("ev bell".to_owned()),
            TermEvent::TextAreaSizeRequest(format) => {
                let window = WindowSize {
                    num_lines: log.rows as u16,
                    num_cols: log.cols as u16,
                    cell_width: CELL_W as u16,
                    cell_height: CELL_H as u16,
                };
                let line = format!("ev write {}", bytes(format(window).as_bytes()));
                log.lines.push(line);
            }
            TermEvent::ColorRequest(index, format) => {
                let theme = Theme::default();
                let color = match index {
                    256 => Some(theme.foreground),
                    257 => Some(theme.background),
                    258 => Some(theme.cursor),
                    _ => None,
                };
                if let Some(color) = color {
                    let argb = color.to_argb();
                    let rgb = Rgb {
                        r: (argb >> 16) as u8,
                        g: (argb >> 8) as u8,
                        b: argb as u8,
                    };
                    let line = format!("ev write {}", bytes(format(rgb).as_bytes()));
                    log.lines.push(line);
                }
            }
            _ => {}
        }
    }
}

fn bytes(data: &[u8]) -> String {
    let mut out = String::with_capacity(data.len() + 2);
    out.push('"');
    for &byte in data {
        if (0x20..0x7f).contains(&byte) && byte != b'\\' && byte != b'"' {
            out.push(byte as char);
        } else {
            let _ = write!(out, "\\x{byte:02x}");
        }
    }
    out.push('"');
    out
}

fn push_char(out: &mut String, c: char) {
    if (' '..='~').contains(&c) && !matches!(c, '\\' | '"' | '[' | ']' | '+') {
        out.push(c);
    } else {
        let _ = write!(out, "\\u{:x};", c as u32);
    }
}

fn string(text: &str) -> String {
    let mut out = String::from("\"");
    for c in text.chars() {
        push_char(&mut out, c);
    }
    out.push('"');
    out
}

fn color(color: AnsiColor) -> String {
    match color {
        AnsiColor::Named(NamedColor::Foreground) => "f".to_owned(),
        AnsiColor::Named(NamedColor::Background) => "b".to_owned(),
        AnsiColor::Named(named) if (named as usize) < 16 => (named as usize).to_string(),
        AnsiColor::Named(named) => format!("n{}", named as usize),
        AnsiColor::Indexed(index) => index.to_string(),
        AnsiColor::Spec(rgb) => format!("#{:02x}{:02x}{:02x}", rgb.r, rgb.g, rgb.b),
    }
}

fn flags(flags: Flags) -> String {
    const LETTERS: &[(Flags, char)] = &[
        (Flags::INVERSE, 'r'),
        (Flags::BOLD, 'b'),
        (Flags::ITALIC, 'i'),
        (Flags::UNDERLINE, 'u'),
        (Flags::WIDE_CHAR, 'W'),
        (Flags::WIDE_CHAR_SPACER, 'w'),
        (Flags::DIM, 'd'),
        (Flags::HIDDEN, 'h'),
        (Flags::STRIKEOUT, 's'),
        (Flags::LEADING_WIDE_CHAR_SPACER, 'l'),
        (Flags::DOUBLE_UNDERLINE, 'U'),
        (Flags::UNDERCURL, 'c'),
        (Flags::DOTTED_UNDERLINE, 'o'),
        (Flags::DASHED_UNDERLINE, 'a'),
    ];
    let mut out = String::new();
    for (flag, letter) in LETTERS {
        if flags.contains(*flag) {
            out.push(*letter);
        }
    }
    if out.is_empty() {
        out.push('-');
    }
    out
}

fn is_blank(cell: &Cell) -> bool {
    cell.c == ' '
        && cell.fg == AnsiColor::Named(NamedColor::Foreground)
        && cell.bg == AnsiColor::Named(NamedColor::Background)
        && (cell.flags - Flags::WRAPLINE).is_empty()
        && cell.zerowidth().is_none_or(<[char]>::is_empty)
}

fn shape(shape: CursorShape) -> &'static str {
    match shape {
        CursorShape::Block => "block",
        CursorShape::Underline => "underline",
        CursorShape::Beam => "beam",
        CursorShape::HollowBlock => "hollow",
        CursorShape::Hidden => "hidden",
    }
}

fn snapshot<T>(term: &Term<T>, out: &mut String) {
    let grid = term.grid();
    let cols = term.columns();
    let rows = term.screen_lines();
    let history = grid.history_size();
    let _ = writeln!(
        out,
        "snap {cols}x{rows} history={history} offset={}",
        grid.display_offset()
    );
    let cursor = &grid.cursor;
    let style = term.cursor_style();
    let _ = writeln!(
        out,
        "cursor {} {} wrap={} shape={} blink={}",
        cursor.point.line.0,
        cursor.point.column.0,
        u8::from(cursor.input_needs_wrap),
        shape(style.shape),
        u8::from(style.blinking)
    );
    let _ = writeln!(out, "mode {:08x}", term.mode().bits());
    let mut colors = String::new();
    for index in 0..alacritty_terminal::term::color::COUNT {
        if let Some(rgb) = term.colors()[index] {
            let _ = write!(colors, " {index}=#{:02x}{:02x}{:02x}", rgb.r, rgb.g, rgb.b);
        }
    }
    if !colors.is_empty() {
        let _ = writeln!(out, "colors{colors}");
    }
    for line in -(history as i32)..rows as i32 {
        let row = &grid[Line(line)];
        let wrapped = row[Column(cols - 1)].flags.contains(Flags::WRAPLINE);
        let mut end = cols;
        while end > 0 && is_blank(&row[Column(end - 1)]) {
            end -= 1;
        }
        let mut text = String::new();
        let mut attr = String::from("f b -");
        for column in 0..end {
            let cell = &row[Column(column)];
            let key = format!(
                "{} {} {}",
                color(cell.fg),
                color(cell.bg),
                flags(cell.flags - Flags::WRAPLINE)
            );
            if key != attr {
                let _ = write!(text, "[{key}]");
                attr = key;
            }
            push_char(&mut text, cell.c);
            if let Some(extra) = cell.zerowidth() {
                for c in extra {
                    text.push('+');
                    push_char(&mut text, *c);
                }
            }
        }
        let _ = writeln!(out, "l {line}{}: {text}", if wrapped { " w" } else { "" });
    }
    match term.selection.as_ref().and_then(|selection| selection.to_range(term)) {
        Some(range) => {
            let text = term.selection_to_string().unwrap_or_default();
            let _ = writeln!(
                out,
                "sel {} {} {} {} block={} {}",
                range.start.line.0,
                range.start.column.0,
                range.end.line.0,
                range.end.column.0,
                u8::from(range.is_block),
                string(&text)
            );
        }
        None => {
            let _ = writeln!(out, "sel none");
        }
    }
}

fn hex(value: f32) -> String {
    format!("{:08x}", value.to_bits())
}

fn argb(color: Color) -> String {
    format!("#{:08x}", color.to_argb())
}

fn print_commands(commands: &[DrawCommand], out: &mut String) {
    for command in commands {
        match command {
            DrawCommand::Rect {
                rect,
                radius,
                color,
            } => {
                let _ = writeln!(
                    out,
                    "rect {} {} {} {} {} {}",
                    hex(rect.x),
                    hex(rect.y),
                    hex(rect.width),
                    hex(rect.height),
                    hex(*radius),
                    argb(*color)
                );
            }
            DrawCommand::Text {
                text,
                baseline,
                font,
                color,
                align,
            } => {
                let align = match align {
                    TextAlign::Start => "start",
                    TextAlign::Center => "center",
                    TextAlign::End => "end",
                    TextAlign::Justify => "justify",
                };
                let _ = writeln!(
                    out,
                    "text {} {} {} {} {} {} {} {} {} {}",
                    string(text),
                    hex(baseline.x),
                    hex(baseline.y),
                    string(&font.family),
                    hex(font.size),
                    font.weight,
                    u8::from(font.italic),
                    string(&font.features),
                    argb(*color),
                    align
                );
            }
            other => {
                let _ = writeln!(out, "other {other:?}");
            }
        }
    }
}

/// Unescapes a case argument: \e \n \r \t \a \b \0 \\ \xHH \s (space).
fn unescape(text: &str) -> Vec<u8> {
    let source = text.as_bytes();
    let mut out = Vec::with_capacity(source.len());
    let mut index = 0;
    while index < source.len() {
        let byte = source[index];
        if byte != b'\\' || index + 1 >= source.len() {
            out.push(byte);
            index += 1;
            continue;
        }
        let next = source[index + 1];
        index += 2;
        match next {
            b'e' => out.push(0x1b),
            b'n' => out.push(b'\n'),
            b'r' => out.push(b'\r'),
            b't' => out.push(b'\t'),
            b'a' => out.push(0x07),
            b'b' => out.push(0x08),
            b'0' => out.push(0),
            b's' => out.push(b' '),
            b'\\' => out.push(b'\\'),
            b'x' if index + 2 <= source.len() => {
                let digits = std::str::from_utf8(&source[index..index + 2]).unwrap_or("00");
                out.push(u8::from_str_radix(digits, 16).unwrap_or(0));
                index += 2;
            }
            other => {
                out.push(b'\\');
                out.push(other);
            }
        }
    }
    out
}

fn side(text: &str) -> Side {
    if text.starts_with('r') || text.starts_with('R') {
        Side::Right
    } else {
        Side::Left
    }
}

fn modifiers(text: &str) -> Modifiers {
    Modifiers {
        shift: text.contains('s'),
        control: text.contains('c'),
        alt: text.contains('a'),
        meta: text.contains('m'),
    }
}

struct Session {
    log: Rc<RefCell<Log>>,
    term: Option<Term<Listener>>,
    parser: Processor<StdSyncHandler>,
    focused: bool,
}

impl Session {
    fn flush(&self, out: &mut String) {
        for line in self.log.borrow_mut().lines.drain(..) {
            out.push_str(&line);
            out.push('\n');
        }
    }

    fn feed(&mut self, data: &[u8], chunk: usize, out: &mut String) {
        let Some(term) = self.term.as_mut() else {
            return;
        };
        for piece in data.chunks(chunk.max(1)) {
            self.parser.advance(term, piece);
        }
        self.flush(out);
    }
}

fn run(path: &std::path::Path, out: &mut String) {
    let text = std::fs::read_to_string(path).unwrap_or_else(|error| panic!("{path:?}: {error}"));
    let directory = path.parent().unwrap_or(std::path::Path::new("."));
    let log = Rc::new(RefCell::new(Log::default()));
    let mut session = Session {
        log: Rc::clone(&log),
        term: None,
        parser: Processor::new(),
        focused: false,
    };
    for raw in text.lines() {
        let line = raw.trim_end_matches('\r');
        if line.is_empty() || line.starts_with('#') {
            continue;
        }
        let (op, rest) = line.split_once(' ').unwrap_or((line, ""));
        let args: Vec<&str> = rest.split_whitespace().collect();
        let number = |index: usize| -> usize { args.get(index).and_then(|a| a.parse().ok()).unwrap_or(0) };
        let _ = writeln!(out, "> {line}");
        match op {
            "term" => {
                let (cols, rows, scrollback) = (number(0), number(1), number(2));
                {
                    let mut log = log.borrow_mut();
                    log.cols = cols;
                    log.rows = rows;
                    log.lines.clear();
                }
                let config = Config {
                    scrolling_history: scrollback,
                    ..Config::default()
                };
                let listener = Listener {
                    log: Rc::clone(&log),
                };
                session.term = Some(Term::new(config, &TermSize::new(cols, rows), listener));
                session.parser = Processor::new();
                session.focused = false;
            }
            "feed" => session.feed(&unescape(rest), usize::MAX, out),
            "feedfile" => {
                let data = std::fs::read(directory.join(args[0])).expect("feedfile");
                let chunk = if args.len() > 1 { number(1) } else { usize::MAX };
                session.feed(&data, chunk, out);
            }
            "resize" => {
                let (cols, rows) = (number(0), number(1));
                {
                    let mut log = log.borrow_mut();
                    log.cols = cols;
                    log.rows = rows;
                }
                if let Some(term) = session.term.as_mut() {
                    term.resize(TermSize::new(cols, rows));
                }
                session.flush(out);
            }
            "scroll" => {
                if let Some(term) = session.term.as_mut() {
                    let scroll = match args.first().copied() {
                        Some("top") => Scroll::Top,
                        Some("bottom") => Scroll::Bottom,
                        Some("pageup") => Scroll::PageUp,
                        Some("pagedown") => Scroll::PageDown,
                        _ => Scroll::Delta(args.get(1).and_then(|a| a.parse().ok()).unwrap_or(0)),
                    };
                    term.scroll_display(scroll);
                }
                session.flush(out);
            }
            "select" => {
                if let Some(term) = session.term.as_mut() {
                    let ty = match args[0] {
                        "semantic" => SelectionType::Semantic,
                        "lines" => SelectionType::Lines,
                        "block" => SelectionType::Block,
                        _ => SelectionType::Simple,
                    };
                    let line: i32 = args[1].parse().unwrap_or(0);
                    let point = GridPoint::new(Line(line), Column(number(2)));
                    term.selection = Some(Selection::new(ty, point, side(args[3])));
                }
            }
            "update" => {
                if let Some(term) = session.term.as_mut() {
                    let line: i32 = args[0].parse().unwrap_or(0);
                    let point = GridPoint::new(Line(line), Column(number(1)));
                    if let Some(selection) = term.selection.as_mut() {
                        selection.update(point, side(args[2]));
                    }
                }
            }
            "clearsel" => {
                if let Some(term) = session.term.as_mut() {
                    term.selection = None;
                }
            }
            "focus" => session.focused = number(0) != 0,
            "snap" => {
                if let Some(term) = session.term.as_ref() {
                    snapshot(term, out);
                }
            }
            "paint" => {
                if let Some(term) = session.term.as_ref() {
                    let theme = Theme::default();
                    let font = FontSpec {
                        family: String::from("mono"),
                        size: 13.0,
                        weight: 400,
                        italic: false,
                        features: String::from("\"liga\" 0, \"calt\" 0"),
                    };
                    let look = Look {
                        origin: Point::new(4.0, 2.0),
                        theme: &theme,
                        font: &font,
                        cell: Size::new(CELL_W, CELL_H),
                        baseline: BASELINE,
                        focused: session.focused,
                    };
                    let mut commands = Vec::new();
                    paint_grid(term, &look, &mut commands);
                    print_commands(&commands, out);
                }
            }
            "key" => {
                let modifiers = modifiers(args.get(1).copied().unwrap_or("-"));
                let application = number(2) != 0;
                let name = if args[0] == "space" { " " } else { args[0] };
                match encode_key(name, modifiers, application) {
                    Some(data) => {
                        let _ = writeln!(out, "keybytes {}", bytes(&data));
                    }
                    None => {
                        let _ = writeln!(out, "keybytes none");
                    }
                }
            }
            "paste" => {
                let (flag, text) = rest.split_once(' ').unwrap_or((rest, ""));
                let data = unescape(text);
                let text = String::from_utf8_lossy(&data);
                let _ = writeln!(out, "pastebytes {}", bytes(&paste_bytes(&text, flag == "1")));
            }
            "gridsize" => {
                let float = |index: usize| -> f32 { args[index].parse().unwrap_or(0.0) };
                let (cols, rows) =
                    grid_size(Size::new(float(0), float(1)), Size::new(float(2), float(3)));
                let _ = writeln!(out, "grid {cols} {rows}");
            }
            "palette" => {
                let palette = parse_palette(rest);
                let list: Vec<String> = palette.iter().map(|color| argb(*color)).collect();
                let _ = writeln!(out, "palette {}", list.join(" "));
            }
            "widths" => {
                // Ranges of unicode-width 0.2 `char::width` (None as 'n').
                use unicode_width::UnicodeWidthChar;
                let mut last: Option<(u32, String)> = None;
                for code in 0..=0x10FFFFu32 {
                    let Some(c) = char::from_u32(code) else { continue };
                    let width = c.width().map_or("n".to_owned(), |w| w.to_string());
                    if last.as_ref().is_none_or(|(_, w)| *w != width) {
                        let _ = writeln!(out, "w {code:x} {width}");
                        last = Some((code, width));
                    }
                }
            }
            other => panic!("unknown op {other}"),
        }
    }
}

fn main() {
    let mut out = String::new();
    for path in std::env::args().skip(1) {
        let _ = writeln!(out, "case {path}");
        run(std::path::Path::new(&path), &mut out);
    }
    use std::io::Write as _;
    std::io::stdout().write_all(out.as_bytes()).unwrap();
}
