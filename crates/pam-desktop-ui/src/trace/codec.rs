//! The value syntax of `.pdt` lines (docs/trace-format.md).
//!
//! Tokens are separated by one space. `{…}` is a struct (fields in
//! declaration order) or an enum variant with data (its name first), `[…]` a
//! list, `"…"` a string, `-` an absent `Option`. Atoms: decimal integers,
//! `1`/`0` booleans, `#xxxxxxxx` f32 and `##xxxxxxxxxxxxxxxx` f64 bit
//! patterns, `%rrggbbaa` colors, `x…` hex bytes, lower-case enum names.

use std::fmt::Write as _;

/// Builds one line.
#[derive(Default)]
pub struct Writer {
    pub(crate) text: String,
}

impl Writer {
    #[must_use]
    pub fn new(head: &str) -> Self {
        Self {
            text: head.to_owned(),
        }
    }

    fn space(&mut self) {
        if !self.text.is_empty() && !self.text.ends_with(['{', '[']) {
            self.text.push(' ');
        }
    }

    pub fn atom(&mut self, atom: &str) {
        self.space();
        self.text.push_str(atom);
    }

    pub fn open(&mut self, bracket: char) {
        self.space();
        self.text.push(bracket);
    }

    pub fn close(&mut self, bracket: char) {
        self.text.push(bracket);
    }

    pub fn string(&mut self, bytes: &[u8]) {
        self.space();
        self.text.push('"');
        let mut rest = bytes;
        while !rest.is_empty() {
            match std::str::from_utf8(rest) {
                Ok(valid) => {
                    escape_into(&mut self.text, valid);
                    break;
                }
                Err(error) => {
                    let (valid, invalid) = rest.split_at(error.valid_up_to());
                    // SAFETY-free: `valid_up_to` bytes are UTF-8.
                    escape_into(&mut self.text, std::str::from_utf8(valid).unwrap_or(""));
                    let bad = error.error_len().unwrap_or(invalid.len());
                    for byte in &invalid[..bad] {
                        let _ = write!(self.text, "\\x{byte:02x}");
                    }
                    rest = &invalid[bad..];
                }
            }
        }
        self.text.push('"');
    }

    pub fn hex(&mut self, bytes: &[u8]) {
        self.space();
        self.text.push('x');
        for byte in bytes {
            let _ = write!(self.text, "{byte:02x}");
        }
    }

    pub fn put<T: Pdt>(&mut self, value: &T) {
        value.put(self);
    }

    #[must_use]
    pub fn finish(self) -> String {
        self.text
    }
}

fn escape_into(out: &mut String, text: &str) {
    for character in text.chars() {
        match character {
            '"' => out.push_str("\\\""),
            '\\' => out.push_str("\\\\"),
            '\n' => out.push_str("\\n"),
            '\t' => out.push_str("\\t"),
            '\r' => out.push_str("\\r"),
            c if (c as u32) < 0x20 || c as u32 == 0x7f => {
                let _ = write!(out, "\\x{:02x}", c as u32);
            }
            c => out.push(c),
        }
    }
}

#[derive(Clone, Debug, PartialEq, Eq)]
enum Token {
    Open(char),
    Close(char),
    Atom(String),
    Str(Vec<u8>),
}

/// Reads the values of one line.
pub struct Reader {
    tokens: Vec<Token>,
    at: usize,
}

pub type Result<T> = std::result::Result<T, String>;

impl Reader {
    /// Tokenizes `text`.
    ///
    /// # Errors
    ///
    /// On an unterminated string or a bad escape.
    pub fn new(text: &str) -> Result<Self> {
        let bytes = text.as_bytes();
        let mut tokens = Vec::new();
        let mut i = 0;
        while i < bytes.len() {
            match bytes[i] {
                b' ' => i += 1,
                b'{' | b'[' => {
                    tokens.push(Token::Open(bytes[i] as char));
                    i += 1;
                }
                b'}' | b']' => {
                    tokens.push(Token::Close(bytes[i] as char));
                    i += 1;
                }
                b'"' => {
                    i += 1;
                    let mut value = Vec::new();
                    loop {
                        let Some(&byte) = bytes.get(i) else {
                            return Err("unterminated string".into());
                        };
                        i += 1;
                        match byte {
                            b'"' => break,
                            b'\\' => {
                                let Some(&escape) = bytes.get(i) else {
                                    return Err("bad escape".into());
                                };
                                i += 1;
                                match escape {
                                    b'"' => value.push(b'"'),
                                    b'\\' => value.push(b'\\'),
                                    b'n' => value.push(b'\n'),
                                    b't' => value.push(b'\t'),
                                    b'r' => value.push(b'\r'),
                                    b'x' => {
                                        let digits = text
                                            .get(i..i + 2)
                                            .ok_or_else(|| String::from("bad \\x escape"))?;
                                        value.push(
                                            u8::from_str_radix(digits, 16)
                                                .map_err(|_| String::from("bad \\x escape"))?,
                                        );
                                        i += 2;
                                    }
                                    other => return Err(format!("bad escape \\{}", other as char)),
                                }
                            }
                            other => value.push(other),
                        }
                    }
                    tokens.push(Token::Str(value));
                }
                _ => {
                    let start = i;
                    while i < bytes.len() && !matches!(bytes[i], b' ' | b'{' | b'}' | b'[' | b']') {
                        i += 1;
                    }
                    tokens.push(Token::Atom(text[start..i].to_owned()));
                }
            }
        }
        Ok(Self { tokens, at: 0 })
    }

    fn next(&mut self) -> Result<Token> {
        let token = self
            .tokens
            .get(self.at)
            .cloned()
            .ok_or_else(|| String::from("unexpected end of line"))?;
        self.at += 1;
        Ok(token)
    }

    #[must_use]
    pub fn at_end(&self) -> bool {
        self.at >= self.tokens.len()
    }

    /// Whether the next token is the atom `-` (an absent value).
    #[must_use]
    pub fn peek_none(&self) -> bool {
        matches!(self.tokens.get(self.at), Some(Token::Atom(atom)) if atom == "-")
    }

    #[must_use]
    pub fn peek_atom(&self) -> Option<&str> {
        match self.tokens.get(self.at) {
            Some(Token::Atom(atom)) => Some(atom),
            _ => None,
        }
    }

    /// # Errors
    ///
    /// When the next token is not an atom.
    pub fn atom(&mut self) -> Result<String> {
        match self.next()? {
            Token::Atom(atom) => Ok(atom),
            other => Err(format!("expected an atom, found {other:?}")),
        }
    }

    /// # Errors
    ///
    /// When the next token is not a string.
    pub fn string(&mut self) -> Result<Vec<u8>> {
        match self.next()? {
            Token::Str(value) => Ok(value),
            other => Err(format!("expected a string, found {other:?}")),
        }
    }

    /// # Errors
    ///
    /// When the next token is not `bracket`.
    pub fn open(&mut self, bracket: char) -> Result<()> {
        match self.next()? {
            Token::Open(found) if found == bracket => Ok(()),
            other => Err(format!("expected {bracket}, found {other:?}")),
        }
    }

    /// # Errors
    ///
    /// When the next token is not `bracket`.
    pub fn close(&mut self, bracket: char) -> Result<()> {
        match self.next()? {
            Token::Close(found) if found == bracket => Ok(()),
            other => Err(format!("expected {bracket}, found {other:?}")),
        }
    }

    /// Whether the next token closes a group.
    #[must_use]
    pub fn at_close(&self) -> bool {
        matches!(self.tokens.get(self.at), Some(Token::Close(_)))
    }

    /// # Errors
    ///
    /// When the next token is not hex bytes.
    pub fn hex(&mut self) -> Result<Vec<u8>> {
        let atom = self.atom()?;
        let digits = atom
            .strip_prefix('x')
            .ok_or_else(|| format!("expected hex bytes, found {atom}"))?;
        if digits.len() % 2 != 0 {
            return Err(format!("odd hex length in {atom}"));
        }
        (0..digits.len())
            .step_by(2)
            .map(|i| u8::from_str_radix(&digits[i..i + 2], 16).map_err(|e| e.to_string()))
            .collect()
    }

    pub fn get<T: Pdt>(&mut self) -> Result<T> {
        T::get(self)
    }
}

/// A value with a `.pdt` text form.
pub trait Pdt: Sized {
    fn put(&self, w: &mut Writer);
    /// # Errors
    ///
    /// When the tokens do not spell a value of this type.
    fn get(r: &mut Reader) -> Result<Self>;
}

macro_rules! pdt_integer {
    ($($t:ty),*) => {$(
        impl Pdt for $t {
            fn put(&self, w: &mut Writer) {
                w.atom(&self.to_string());
            }
            fn get(r: &mut Reader) -> Result<Self> {
                let atom = r.atom()?;
                atom.parse().map_err(|_| format!("bad {} {atom}", stringify!($t)))
            }
        }
    )*};
}
pdt_integer!(u8, u16, u32, u64, usize, i32, i64);

impl Pdt for bool {
    fn put(&self, w: &mut Writer) {
        w.atom(if *self { "1" } else { "0" });
    }
    fn get(r: &mut Reader) -> Result<Self> {
        match r.atom()?.as_str() {
            "1" => Ok(true),
            "0" => Ok(false),
            other => Err(format!("bad bool {other}")),
        }
    }
}

impl Pdt for f32 {
    fn put(&self, w: &mut Writer) {
        w.atom(&format!("#{:08x}", self.to_bits()));
    }
    fn get(r: &mut Reader) -> Result<Self> {
        let atom = r.atom()?;
        atom.strip_prefix('#')
            .filter(|digits| digits.len() == 8)
            .and_then(|digits| u32::from_str_radix(digits, 16).ok())
            .map(f32::from_bits)
            .ok_or_else(|| format!("bad f32 {atom}"))
    }
}

impl Pdt for f64 {
    fn put(&self, w: &mut Writer) {
        w.atom(&format!("##{:016x}", self.to_bits()));
    }
    fn get(r: &mut Reader) -> Result<Self> {
        let atom = r.atom()?;
        atom.strip_prefix("##")
            .filter(|digits| digits.len() == 16)
            .and_then(|digits| u64::from_str_radix(digits, 16).ok())
            .map(f64::from_bits)
            .ok_or_else(|| format!("bad f64 {atom}"))
    }
}

impl Pdt for String {
    fn put(&self, w: &mut Writer) {
        w.string(self.as_bytes());
    }
    fn get(r: &mut Reader) -> Result<Self> {
        String::from_utf8(r.string()?).map_err(|_| String::from("string is not UTF-8"))
    }
}

impl Pdt for std::path::PathBuf {
    fn put(&self, w: &mut Writer) {
        w.string(self.as_os_str().as_encoded_bytes());
    }
    fn get(r: &mut Reader) -> Result<Self> {
        let bytes = r.string()?;
        #[cfg(unix)]
        {
            use std::os::unix::ffi::OsStringExt;
            Ok(std::ffi::OsString::from_vec(bytes).into())
        }
        #[cfg(not(unix))]
        {
            String::from_utf8(bytes)
                .map(Into::into)
                .map_err(|_| String::from("path is not UTF-8"))
        }
    }
}

impl<T: Pdt> Pdt for Option<T> {
    fn put(&self, w: &mut Writer) {
        match self {
            Some(value) => value.put(w),
            None => w.atom("-"),
        }
    }
    fn get(r: &mut Reader) -> Result<Self> {
        if r.peek_none() {
            r.atom()?;
            Ok(None)
        } else {
            T::get(r).map(Some)
        }
    }
}

impl<T: Pdt> Pdt for Vec<T> {
    fn put(&self, w: &mut Writer) {
        w.open('[');
        for value in self {
            value.put(w);
        }
        w.close(']');
    }
    fn get(r: &mut Reader) -> Result<Self> {
        r.open('[')?;
        let mut values = Vec::new();
        while !r.at_close() {
            values.push(T::get(r)?);
        }
        r.close(']')?;
        Ok(values)
    }
}

impl<T: Pdt + Copy + Default, const N: usize> Pdt for [T; N] {
    fn put(&self, w: &mut Writer) {
        w.open('[');
        for value in self {
            value.put(w);
        }
        w.close(']');
    }
    fn get(r: &mut Reader) -> Result<Self> {
        r.open('[')?;
        let mut values = [T::default(); N];
        for value in &mut values {
            *value = T::get(r)?;
        }
        r.close(']')?;
        Ok(values)
    }
}

impl<A: Pdt, B: Pdt> Pdt for (A, B) {
    fn put(&self, w: &mut Writer) {
        w.open('{');
        self.0.put(w);
        self.1.put(w);
        w.close('}');
    }
    fn get(r: &mut Reader) -> Result<Self> {
        r.open('{')?;
        let value = (A::get(r)?, B::get(r)?);
        r.close('}')?;
        Ok(value)
    }
}

impl<A: Pdt, B: Pdt, C: Pdt> Pdt for (A, B, C) {
    fn put(&self, w: &mut Writer) {
        w.open('{');
        self.0.put(w);
        self.1.put(w);
        self.2.put(w);
        w.close('}');
    }
    fn get(r: &mut Reader) -> Result<Self> {
        r.open('{')?;
        let value = (A::get(r)?, B::get(r)?, C::get(r)?);
        r.close('}')?;
        Ok(value)
    }
}

impl Pdt for std::ops::Range<usize> {
    fn put(&self, w: &mut Writer) {
        w.open('{');
        self.start.put(w);
        self.end.put(w);
        w.close('}');
    }
    fn get(r: &mut Reader) -> Result<Self> {
        r.open('{')?;
        let value = usize::get(r)?..usize::get(r)?;
        r.close('}')?;
        Ok(value)
    }
}

/// Bytes as hex (`x…`).
#[derive(Clone, Debug, Default, PartialEq, Eq)]
pub struct Hex(pub Vec<u8>);

impl Pdt for Hex {
    fn put(&self, w: &mut Writer) {
        w.hex(&self.0);
    }
    fn get(r: &mut Reader) -> Result<Self> {
        r.hex().map(Hex)
    }
}

/// `impl Pdt` for a struct with public fields, written in the given order.
#[macro_export]
#[doc(hidden)]
macro_rules! pdt_struct {
    ($t:path { $($field:ident),* $(,)? }) => {
        impl $crate::trace::codec::Pdt for $t {
            fn put(&self, w: &mut $crate::trace::codec::Writer) {
                w.open('{');
                $( $crate::trace::codec::Pdt::put(&self.$field, w); )*
                w.close('}');
            }
            fn get(r: &mut $crate::trace::codec::Reader) -> $crate::trace::codec::Result<Self> {
                r.open('{')?;
                let value = Self { $( $field: $crate::trace::codec::Pdt::get(r)?, )* };
                r.close('}')?;
                Ok(value)
            }
        }
    };
}

/// `impl Pdt` for a field-less enum, each variant spelled by its name.
#[macro_export]
#[doc(hidden)]
macro_rules! pdt_enum {
    ($t:path { $($variant:ident = $name:literal),* $(,)? }) => {
        impl $crate::trace::codec::Pdt for $t {
            fn put(&self, w: &mut $crate::trace::codec::Writer) {
                type E = $t;
                w.atom(match self { $( E::$variant => $name, )* });
            }
            fn get(r: &mut $crate::trace::codec::Reader) -> $crate::trace::codec::Result<Self> {
                type E = $t;
                let atom = r.atom()?;
                match atom.as_str() {
                    $( $name => Ok(E::$variant), )*
                    other => Err(format!("bad {} {other}", stringify!($t))),
                }
            }
        }
    };
}
