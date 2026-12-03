//! Replays the parity cases of `core/tests/parity` (gen_cases.py) against
//! the Rust render core and prints one serialized result per case. The C
//! driver (driver.c) prints the same format; the outputs must be identical.

mod controllers;

use std::fmt::Write as _;
use std::io::{Read, Write as _};
use std::str::SplitWhitespace;

use pam_desktop_ui::accessibility::{Accessibility, Action as A11yAction};
use pam_desktop_ui::animator::MotionProperty;
use pam_desktop_ui::backend::{
    AlertConfig, Backend, ImageContent, ImageKey, ImageSource, InputConfig, NodeId, ScrollConfig,
    TextContent, TextGeometry, ViewClass, WindowConfig, WindowId, WindowMetrics,
};
use pam_desktop_ui::color::Color;
use pam_desktop_ui::frame_dump;
use pam_desktop_ui::geometry::{Affine, Insets, Point, Rect, Size};
use pam_desktop_ui::props::{PropMap, Props};
use pam_desktop_ui::scene::{
    Action, Change, Dirty, IdMap, LayerOverride, LayerSlot, MotionValues, Scene, StyleLayer,
    StyleValue, TRANSITION_STYLES,
};
use pam_desktop_ui::shell::{
    Cursor, FileDialogConfig, MenuNode, NotificationConfig, Shortcut, TrayConfig, WindowCommand,
    WindowState,
};
use pam_desktop_ui::style::{
    self, BackdropBox, Decoration, Gradient, GradientShape, LayerState, RadialExtent, Radii,
    Shadow,
};
use pam_desktop_ui::text::{self, TextBlock, TextMetrics, TextSource};
use pam_desktop_ui::wire::{Layout, Mutation, Node, NodeKind, PropKey, PropValue};
use pam_desktop_ui::wiremap::{self, WireMap, WireMapError, WireValue};

mod presenters;
mod media;

// ---- output -----------------------------------------------------------------------------

#[derive(Default)]
struct W(String);

impl W {
    fn w(&mut self, word: &str) {
        self.0.push(' ');
        self.0.push_str(word);
    }
    // NaN sign and payload are unspecified in Rust (and differ with operand
    // order), so every NaN prints as `nan`; NaN-ness itself is compared.
    fn f(&mut self, value: f32) {
        if value.is_nan() {
            self.0.push_str(" nan");
        } else {
            let _ = write!(self.0, " {:08x}", value.to_bits());
        }
    }
    fn d(&mut self, value: f64) {
        if value.is_nan() {
            self.0.push_str(" nan");
        } else {
            let _ = write!(self.0, " {:016x}", value.to_bits());
        }
    }
    fn u(&mut self, value: u64) {
        let _ = write!(self.0, " {value}");
    }
    fn i(&mut self, value: i64) {
        let _ = write!(self.0, " {value}");
    }
    fn b(&mut self, value: bool) {
        self.0.push_str(if value { " 1" } else { " 0" });
    }
    fn s(&mut self, text: &str) {
        self.0.push_str(" s");
        for byte in text.as_bytes() {
            let _ = write!(self.0, "{byte:02x}");
        }
    }
    fn y(&mut self, data: &[u8]) {
        self.0.push_str(" y");
        for byte in data {
            let _ = write!(self.0, "{byte:02x}");
        }
    }
    fn c(&mut self, c: Color) {
        let _ = write!(self.0, " #{:02x}{:02x}{:02x}{:02x}", c.r, c.g, c.b, c.a);
    }
    fn none(&mut self) {
        self.0.push_str(" -");
    }
    fn oc(&mut self, c: Option<Color>) {
        match c {
            Some(c) => self.c(c),
            None => self.none(),
        }
    }
    fn of(&mut self, value: Option<f32>) {
        match value {
            Some(v) => self.f(v),
            None => self.none(),
        }
    }
    fn ou(&mut self, value: Option<u64>) {
        match value {
            Some(v) => self.u(v),
            None => self.none(),
        }
    }
    fn rect(&mut self, r: Rect) {
        self.f(r.x);
        self.f(r.y);
        self.f(r.width);
        self.f(r.height);
    }
    fn point(&mut self, p: Point) {
        self.f(p.x);
        self.f(p.y);
    }
    fn size(&mut self, s: Size) {
        self.f(s.width);
        self.f(s.height);
    }
    fn insets(&mut self, i: Insets) {
        self.f(i.left);
        self.f(i.top);
        self.f(i.right);
        self.f(i.bottom);
    }
    fn affine(&mut self, t: &Affine) {
        for v in [t.a, t.b, t.c, t.d, t.tx, t.ty] {
            self.f(v);
        }
    }
    fn radii(&mut self, r: Radii) {
        self.f(r.top_left);
        self.f(r.top_right);
        self.f(r.bottom_right);
        self.f(r.bottom_left);
    }
    fn end(&mut self) {
        self.0.push('\n');
    }
}

fn shadow(w: &mut W, s: &Shadow) {
    w.point(s.offset);
    w.f(s.blur);
    w.f(s.spread);
    w.c(s.color);
    w.b(s.inset);
}

fn gradient(w: &mut W, g: &Gradient) {
    match g.shape {
        GradientShape::Linear { angle } => {
            w.u(0);
            w.f(angle);
        }
        GradientShape::LinearPoints { start, end } => {
            w.u(1);
            w.point(start);
            w.point(end);
        }
        GradientShape::Radial {
            center,
            circle,
            extent,
        } => {
            w.u(2);
            w.point(center);
            w.b(circle);
            match extent {
                RadialExtent::ClosestSide => w.u(0),
                RadialExtent::ClosestCorner => w.u(1),
                RadialExtent::FarthestSide => w.u(2),
                RadialExtent::FarthestCorner => w.u(3),
                RadialExtent::Explicit {
                    horizontal,
                    vertical,
                } => {
                    w.u(4);
                    w.f(horizontal.0);
                    w.b(horizontal.1);
                    w.f(vertical.0);
                    w.b(vertical.1);
                }
            }
        }
        GradientShape::Conic { center, angle } => {
            w.u(3);
            w.point(center);
            w.f(angle);
        }
    }
    w.u(g.stops.len() as u64);
    for stop in &g.stops {
        w.c(stop.color);
        w.f(stop.offset);
    }
    w.b(g.repeating);
}

fn decoration(w: &mut W, d: &Decoration) {
    w.c(d.background);
    w.u(d.gradients.len() as u64);
    for g in &d.gradients {
        gradient(w, g);
    }
    w.radii(d.radii);
    for v in d.border.widths {
        w.f(v);
    }
    for c in d.border.colors {
        w.c(c);
    }
    w.u(d.border.style as u64);
    match &d.border_gradient {
        Some(g) => gradient(w, g),
        None => w.none(),
    }
    w.u(d.shadows.len() as u64);
    for s in &d.shadows {
        shadow(w, s);
    }
    w.b(d.clip);
    w.f(d.blur);
    match &d.color_matrix {
        Some(m) => {
            for v in m {
                w.f(*v);
            }
        }
        None => w.none(),
    }
    w.f(d.backdrop_blur);
    w.u(d.backdrop_boxes.len() as u64);
    for b in &d.backdrop_boxes {
        backdrop_box(w, b);
    }
    w.b(d.fill_composited);
}

fn backdrop_box(w: &mut W, b: &BackdropBox) {
    w.rect(b.rect);
    w.radii(b.radii);
    match &b.shadow {
        Some(s) => shadow(w, s),
        None => w.none(),
    }
    w.oc(b.fill);
    match b.clip {
        Some(r) => w.rect(r),
        None => w.none(),
    }
}

fn text_block(w: &mut W, b: &TextBlock) {
    w.u(b.runs.len() as u64);
    for r in &b.runs {
        w.s(&r.text);
        w.s(&r.font.family);
        w.f(r.font.size);
        w.u(u64::from(r.font.weight));
        w.b(r.font.italic);
        w.s(&r.font.features);
        w.oc(r.color);
        w.oc(r.background);
        w.b(r.underline);
        w.b(r.strikethrough);
        w.f(r.letter_spacing);
        w.ou(r.press.map(u64::from));
    }
    w.u(b.boxes.len() as u64);
    for x in &b.boxes {
        w.u(x.runs.start as u64);
        w.u(x.runs.end as u64);
        for v in x.padding {
            w.f(v);
        }
        for v in x.border {
            w.f(v);
        }
        w.oc(x.border_color);
        w.f(x.radius);
        w.oc(x.background);
        w.f(x.line_height);
        w.b(x.inline_block);
    }
    w.u(b.wrap as u64);
    w.b(b.hyphens);
    w.u(b.align as u64);
    w.u(u64::from(b.max_lines));
    w.u(b.ellipsize as u64);
    w.f(b.line_height);
    match &b.shadow {
        Some(s) => {
            w.point(s.offset);
            w.f(s.radius);
            w.c(s.color);
        }
        None => w.none(),
    }
    w.b(b.selectable);
    w.b(b.antialiased);
}

fn accessibility(w: &mut W, a: Option<&Accessibility>) {
    let Some(a) = a else {
        w.none();
        return;
    };
    w.u(a.role as u64);
    w.b(a.hidden);
    w.b(a.hide_descendants);
    w.s(&a.label);
    w.s(&a.hint);
    w.s(&a.identifier);
    w.s(&a.value_text);
    match a.range {
        Some((x, y, z)) => {
            w.f(x);
            w.f(y);
            w.f(z);
        }
        None => w.none(),
    }
    w.ou(a.checked.map(|c| c as u64));
    w.ou(a.selected.map(u64::from));
    w.ou(a.expanded.map(u64::from));
    w.b(a.disabled);
    w.b(a.busy);
    w.u(a.live as u64);
    w.u(a.actions.len() as u64);
    for A11yAction { name, label } in &a.actions {
        w.s(name);
        w.s(label);
    }
}

fn prop_value(w: &mut W, v: Option<&PropValue>) {
    match v {
        None => w.none(),
        Some(PropValue::String(s)) => {
            w.w("S");
            w.s(s);
        }
        Some(PropValue::Integer(i)) => {
            w.w("I");
            w.i(*i);
        }
        Some(PropValue::Float(f)) => {
            w.w("F");
            w.d(*f);
        }
        Some(PropValue::Boolean(b)) => {
            w.w("B");
            w.b(*b);
        }
        Some(PropValue::Bytes(b)) => {
            w.w("Y");
            w.y(b);
        }
    }
}

fn propmap(w: &mut W, map: &PropMap) {
    w.u(map.len() as u64);
    for (key, value) in map {
        w.u(u64::from(*key as u16));
        prop_value(w, Some(value));
    }
}

// ---- input ------------------------------------------------------------------------------

fn unhex(text: &str) -> Vec<u8> {
    (0..text.len() / 2)
        .map(|i| u8::from_str_radix(&text[2 * i..2 * i + 2], 16).unwrap())
        .collect()
}

struct T<'a>(SplitWhitespace<'a>);

impl<'a> T<'a> {
    fn tok(&mut self) -> &'a str {
        self.0.next().expect("token")
    }
    fn u64(&mut self) -> u64 {
        self.tok().parse().unwrap()
    }
    fn i64(&mut self) -> i64 {
        self.tok().parse().unwrap()
    }
    fn f32(&mut self) -> f32 {
        let t = self.tok();
        f32::from_bits(u32::from_str_radix(&t[1..], 16).unwrap())
    }
    fn of32(&mut self) -> Option<f32> {
        let t = self.tok();
        (t != "-").then(|| f32::from_bits(u32::from_str_radix(&t[1..], 16).unwrap()))
    }
    fn string(&mut self) -> String {
        let t = self.tok();
        assert!(t.starts_with("S:"));
        String::from_utf8(unhex(&t[2..])).unwrap()
    }
    fn bytes(&mut self) -> Vec<u8> {
        let t = self.tok();
        assert!(t.starts_with("Y:"));
        unhex(&t[2..])
    }
    fn value(&mut self) -> Option<PropValue> {
        let t = self.tok();
        if t == "N" {
            return None;
        }
        let (tag, rest) = t.split_at(2);
        Some(match tag {
            "S:" => PropValue::String(String::from_utf8(unhex(rest)).unwrap()),
            "I:" => PropValue::Integer(rest.parse().unwrap()),
            "F:" => PropValue::Float(f64::from_bits(u64::from_str_radix(rest, 16).unwrap())),
            "B:" => PropValue::Boolean(rest == "1"),
            "Y:" => PropValue::Bytes(unhex(rest)),
            _ => panic!("bad value {t}"),
        })
    }
    fn props(&mut self) -> PropMap {
        let count = self.u64();
        let mut map = PropMap::new();
        for _ in 0..count {
            let key = PropKey::try_from(self.u64() as u16).expect("key");
            if let Some(value) = self.value() {
                map.insert(key, value);
            }
        }
        map
    }
    fn opt_props(&mut self) -> Option<PropMap> {
        let mut peek = self.0.clone();
        if peek.next() == Some("-") {
            self.tok();
            None
        } else {
            Some(self.props())
        }
    }
    fn rect(&mut self) -> Rect {
        Rect::new(self.f32(), self.f32(), self.f32(), self.f32())
    }
    fn kind(&mut self) -> NodeKind {
        NodeKind::try_from(self.u64() as u8).expect("kind")
    }
    fn ids(&mut self) -> Vec<NodeId> {
        let n = self.u64();
        (0..n).map(|_| self.u64()).collect()
    }
}

// ---- function cases -----------------------------------------------------------------------

const KEYS_EXTRA: [u16; 2] = [1, 5];

fn props_case(w: &mut W, t: &mut T) {
    let base = t.props();
    let overlays = [t.opt_props(), t.opt_props(), t.opt_props()];
    let props = Props::with_overlays(
        &base,
        [overlays[0].as_ref(), overlays[1].as_ref(), overlays[2].as_ref()],
    );
    let mut keys: Vec<u16> = base.keys().map(|k| *k as u16).collect();
    for map in overlays.iter().flatten() {
        keys.extend(map.keys().map(|k| *k as u16));
    }
    keys.extend(KEYS_EXTRA);
    keys.sort_unstable();
    keys.dedup();
    for key in keys {
        let k = PropKey::try_from(key).unwrap();
        w.u(u64::from(key));
        w.b(props.has(k));
        prop_value(w, props.raw(k));
        w.of(props.number(k));
        w.f(props.number_or(k, 7.5));
        match props.integer(k) {
            Some(v) => w.i(v),
            None => w.none(),
        }
        w.i(props.integer_or(k, -3));
        w.ou(props.flag(k).map(u64::from));
        w.b(props.flag_or(k, true));
        match props.text(k) {
            Some(s) => w.s(s),
            None => w.none(),
        }
        w.s(props.text_or_empty(k));
        match props.bytes(k) {
            Some(b) => w.y(b),
            None => w.none(),
        }
        w.oc(props.color(k));
    }
    w.insets(props.padding());
}

fn json_dump(w: &mut W, v: &serde_json::Value) {
    use serde_json::Value;
    match v {
        Value::Null => w.w("n"),
        Value::Bool(b) => w.w(if *b { "t" } else { "f" }),
        Value::Number(n) => {
            if let Some(u) = n.as_u64() {
                let _ = write!(w.0, " u{u}");
            } else if n.is_i64() {
                let _ = write!(w.0, " i{}", n.as_i64().unwrap());
            } else {
                let _ = write!(w.0, " f{:016x}", n.as_f64().unwrap().to_bits());
            }
            w.d(v.as_f64().unwrap());
            match v.as_i64() {
                Some(i) => w.i(i),
                None => w.none(),
            }
        }
        Value::String(s) => w.s(s),
        Value::Array(items) => {
            let _ = write!(w.0, " a{}", items.len());
            for item in items {
                json_dump(w, item);
            }
        }
        Value::Object(map) => {
            let _ = write!(w.0, " o{}", map.len());
            for (k, v) in map {
                w.s(k);
                json_dump(w, v);
            }
        }
    }
}

fn wire_error(e: &WireMapError) -> u64 {
    match e {
        WireMapError::Truncated => 1,
        WireMapError::InvalidKey => 2,
        WireMapError::DuplicateKey => 3,
        WireMapError::InvalidValue => 4,
        WireMapError::TrailingBytes => 5,
        WireMapError::TooLarge => 6,
    }
}

fn gradient_extras(w: &mut W, g: &Gradient, size: Size) {
    match g.line(size) {
        Some((a, b)) => {
            w.point(a);
            w.point(b);
        }
        None => w.none(),
    }
    match g.radii(size) {
        Some((h, v)) => {
            w.f(h);
            w.f(v);
        }
        None => w.none(),
    }
    for offset in [-0.5, 0.0, 0.3, 0.5, 0.999, 1.0, 1.5, f32::NAN] {
        w.c(g.color_at(offset));
    }
}

fn function_case(op: &str, t: &mut T, w: &mut W) {
    match op {
        "pf32" => match t.string().parse::<f32>() {
            Ok(v) => w.f(v),
            Err(_) => w.w("err"),
        },
        "pf64" => match t.string().parse::<f64>() {
            Ok(v) => w.d(v),
            Err(_) => w.w("err"),
        },
        "pusize" => match t.string().parse::<usize>() {
            Ok(v) => w.u(v as u64),
            Err(_) => w.w("err"),
        },
        "pi64" => match t.string().parse::<i64>() {
            Ok(v) => w.i(v),
            Err(_) => w.w("err"),
        },
        "case" => {
            let s = t.string();
            w.s(&s.to_uppercase());
            w.s(&s.to_lowercase());
            for transform in 0..=5 {
                w.s(&text::transform_text(&s, transform));
            }
        }
        "char" => {
            let c = char::from_u32(t.u64() as u32).unwrap();
            w.b(c.is_whitespace());
            w.b(c.is_alphanumeric());
            let upper: Vec<char> = c.to_uppercase().collect();
            w.u(upper.len() as u64);
            for u in upper {
                w.u(u64::from(u32::from(u)));
            }
            let lower: Vec<char> = c.to_lowercase().collect();
            w.u(lower.len() as u64);
            for l in lower {
                w.u(u64::from(u32::from(l)));
            }
        }
        "json" => match serde_json::from_str::<serde_json::Value>(&t.string()) {
            Ok(v) => json_dump(w, &v),
            Err(_) => w.w("err"),
        },
        "color" => {
            let a = Color::from_argb(t.u64() as u32);
            let b = Color::from_argb(t.u64() as u32);
            let t1 = t.f32();
            let t2 = t.f32();
            let wire = t.i64();
            w.c(a);
            w.u(u64::from(a.to_argb()));
            w.b(a.is_transparent());
            w.b(a.is_opaque());
            w.c(a.with_alpha(t1));
            for v in a.to_f32() {
                w.f(v);
            }
            w.c(a.lerp(b, t2));
            w.f(a.luminance());
            w.c(Color::from_wire(wire));
        }
        "rect" => {
            let r = t.rect();
            let o = t.rect();
            let scale = t.f32();
            let p = Point::new(t.f32(), t.f32());
            let amount = t.f32();
            let insets = Insets::new(o.x, o.y, o.width, o.height);
            w.f(r.right());
            w.f(r.bottom());
            w.point(r.center());
            w.b(r.is_empty());
            w.b(r.contains(p));
            w.rect(r.translate(p.x, p.y));
            w.rect(r.outset(amount));
            w.rect(r.outset_by(insets));
            w.rect(r.inset_by(insets));
            match r.intersect(o) {
                Some(x) => w.rect(x),
                None => w.none(),
            }
            w.b(r.intersects(o));
            w.rect(r.union(o));
            w.rect(r.snapped(scale));
            w.point(p.offset(amount, scale));
            w.f(p.distance(r.origin()));
            w.b(r.size().is_empty());
            w.rect(Rect::from_size(r.size()));
            w.b(insets.is_zero());
            w.f(insets.horizontal());
            w.f(insets.vertical());
            w.insets(Insets::all(amount));
        }
        "affine" => {
            let mut m = [0.0f32; 12];
            for v in &mut m {
                *v = t.f32();
            }
            let a = Affine {
                a: m[0],
                b: m[1],
                c: m[2],
                d: m[3],
                tx: m[4],
                ty: m[5],
            };
            let b = Affine {
                a: m[6],
                b: m[7],
                c: m[8],
                d: m[9],
                tx: m[10],
                ty: m[11],
            };
            let p = Point::new(t.f32(), t.f32());
            let degrees = t.f32();
            let r = t.rect();
            w.b(a.is_identity());
            w.b(a.is_translation());
            w.affine(&a.then(&b));
            w.affine(&a.around(p));
            w.point(a.apply(p));
            w.f(a.determinant());
            match a.invert() {
                Some(i) => w.affine(&i),
                None => w.none(),
            }
            w.rect(a.bounds(r));
            w.affine(&Affine::rotation(degrees));
            w.affine(&Affine::translation(p.x, p.y));
            w.affine(&Affine::scaling(p.x, p.y));
        }
        "radii" => {
            let r = Radii {
                top_left: t.f32(),
                top_right: t.f32(),
                bottom_right: t.f32(),
                bottom_left: t.f32(),
            };
            let size = Size::new(t.f32(), t.f32());
            let amount = t.f32();
            w.b(r.is_zero());
            w.b(r.is_uniform());
            for v in r.as_array() {
                w.f(v);
            }
            w.radii(r.clamped(size));
            w.radii(r.outset(amount));
        }
        "deco" => {
            let kind = t.kind();
            let map = t.props();
            let d = Decoration::resolve(kind, Props::new(&map));
            decoration(w, &d);
            w.b(d.is_plain());
            w.b(d.has_outer_shadow());
            let rect = Rect::new(10.0, 20.0, 100.0, 50.0);
            w.rect(d.overflow_bounds(rect));
            w.b(d.border.is_visible());
            w.b(d.border.is_uniform());
            w.b(d.border.has_width());
            for g in d.gradients.iter().chain(d.border_gradient.iter()) {
                gradient_extras(w, g, rect.size());
            }
            for s in &d.shadows {
                w.rect(s.bounds(rect));
            }
        }
        "grad" => {
            let wire = t.string();
            let size = Size::new(t.f32(), t.f32());
            let gradients = style::parse_gradients(&wire);
            w.u(gradients.len() as u64);
            for g in &gradients {
                gradient(w, g);
                gradient_extras(w, g, size);
            }
        }
        "shadows" => {
            let shadows = style::parse_shadows(&t.string());
            w.u(shadows.len() as u64);
            for s in &shadows {
                shadow(w, s);
                w.rect(s.bounds(Rect::new(-5.0, 3.0, 40.0, 30.0)));
            }
        }
        "matrix" => match style::parse_color_matrix(&t.string()) {
            Some(m) => {
                for v in m {
                    w.f(v);
                }
            }
            None => w.none(),
        },
        "xform" => {
            let map = t.props();
            let size = Size::new(t.f32(), t.f32());
            let v = [t.f32(), t.f32(), t.f32(), t.f32(), t.f32()];
            let props = Props::new(&map);
            w.affine(&style::resolve_transform(props, size));
            let origin = style::transform_origin(props, size);
            w.point(origin);
            w.affine(&style::compose_transform(v[0], v[1], v[2], v[3], v[4], origin));
        }
        "props" => props_case(w, t),
        "wire" => match WireMap::decode(&t.bytes()) {
            Ok(map) => {
                w.w("ok");
                w.u(map.len() as u64);
                w.b(map.is_empty());
                for (key, value) in map.iter() {
                    w.s(key);
                    match value {
                        WireValue::Text(s) => {
                            w.w("T");
                            w.s(s);
                        }
                        WireValue::Integer(i) => {
                            w.w("I");
                            w.i(*i);
                        }
                        WireValue::Float(f) => {
                            w.w("F");
                            w.d(*f);
                        }
                        WireValue::Boolean(b) => {
                            w.w("B");
                            w.b(*b);
                        }
                        WireValue::Bytes(b) => {
                            w.w("Y");
                            w.y(b);
                        }
                    }
                }
                w.y(&map.encode());
                for key in ["a", "b", "name"] {
                    match map.text(key) {
                        Some(s) => w.s(s),
                        None => w.none(),
                    }
                    match map.integer(key) {
                        Some(i) => w.i(i),
                        None => w.none(),
                    }
                    match map.number(key) {
                        Some(d) => w.d(d),
                        None => w.none(),
                    }
                    w.ou(map.boolean(key).map(u64::from));
                    match map.bytes(key) {
                        Some(b) => w.y(b),
                        None => w.none(),
                    }
                }
            }
            Err(e) => {
                w.w("err");
                w.u(wire_error(&e));
            }
        },
        "strlist" => match wiremap::decode_string_list(&t.bytes()) {
            Some(items) => {
                w.u(items.len() as u64);
                for item in &items {
                    w.s(item);
                }
                w.y(&wiremap::encode_string_list(&items));
            }
            None => w.none(),
        },
        "text" => {
            let kind = t.kind();
            let font_scale = t.f32();
            let map = t.props();
            let max_width = t.f32();
            let color = match t.value() {
                Some(PropValue::Integer(i)) => Some(Color::from_wire(i)),
                _ => None,
            };
            let decoration_kind = t.i64();
            let props = Props::new(&map);
            let s = TextSource::from_props(kind, props, font_scale);
            w.s(s.text);
            w.s(s.spans);
            w.s(s.boxes);
            w.s(s.family);
            w.s(s.features);
            w.f(s.font_size);
            w.f(s.font_scale);
            w.f(s.letter_spacing);
            w.f(s.line_height);
            w.u(u64::from(s.weight));
            w.b(s.italic);
            w.i(s.transform);
            w.u(u64::from(s.max_lines));
            w.i(s.break_strategy);
            w.i(s.hyphenation);
            w.b(s.nowrap);
            let (runs, boxes) = s.styled(color, decoration_kind);
            let styled = TextBlock {
                runs,
                boxes,
                ..TextBlock::default()
            };
            w.w("|");
            text_block(w, &styled);
            let block = s.measure_block();
            w.w("|");
            text_block(w, &block);
            w.w("|");
            for b in [&styled, &block] {
                w.b(b.is_empty());
                let plain = b.plain_text();
                w.s(&plain);
                let spacers = b.spacers();
                w.u(spacers.len() as u64);
                for sp in &spacers {
                    w.u(sp.run as u64);
                    w.u(u64::from(u32::from(sp.character)));
                    w.f(sp.width);
                    w.u(sp.box_index as u64);
                }
                let map = b.spacer_map();
                w.b(map.is_empty());
                let len = text::utf16_len(&plain);
                for i in 0..=len + spacers.len() as u32 + 1 {
                    w.u(u64::from(map.layout_index(i, false)));
                    w.u(u64::from(map.layout_index(i, true)));
                    w.u(u64::from(map.paragraph_index(i)));
                }
                let _ = write!(w.0, " {:016x}", b.layout_key(max_width));
                let _ = write!(w.0, " {:016x}", b.layout_key(f32::INFINITY));
            }
            w.f(text::effective_font_scale(props, font_scale));
            let len = text::utf16_len(s.text);
            w.u(u64::from(len));
            for i in 0..=len + 1 {
                w.u(u64::from(text::utf16_to_char_offset(s.text, i)));
                w.u(u64::from(text::char_to_utf16_offset(s.text, i)));
            }
            for v in [0.0f32, 1.0, 17.3, 20.0, -2.5, 1.0 / 128.0, 1e9] {
                w.f(text::layout_unit(v));
            }
        }
        "a11y" => {
            let kind = t.kind();
            let pressable = t.u64() == 1;
            let map = t.props();
            let a = Accessibility::resolve(kind, Props::new(&map), pressable);
            accessibility(w, a.as_ref());
            if let Some(a) = &a {
                let _ = write!(w.0, " {:016x}", a.fingerprint());
            }
        }
        "cursor" => w.u(Cursor::parse(&t.string()) as u64),
        "jnum" => {
            let Some(PropValue::Float(value)) = t.value() else {
                panic!("jnum")
            };
            w.s(&serde_json::Value::from(value).to_string());
            w.s(&serde_json::Value::from(value as f32).to_string());
        }
        "jstr" => w.s(&serde_json::Value::from(t.string()).to_string()),
        "idmap" => {
            let mut map: IdMap<u64> = IdMap::default();
            let n = t.u64();
            let mut counter = 0u64;
            for _ in 0..n {
                let o = t.tok();
                counter += 1;
                let (code, rest) = o.split_at(1);
                match code {
                    "i" => {
                        map.insert(rest.parse().unwrap(), counter);
                    }
                    "r" => {
                        w.ou(map.remove(&rest.parse().unwrap()));
                    }
                    "e" => {
                        *map.entry(rest.parse().unwrap()).or_insert(0) += counter;
                    }
                    "c" => map.clear(),
                    _ => {
                        w.w("[");
                        for (k, v) in &map {
                            w.u(*k);
                            w.u(*v);
                        }
                        w.w("]");
                    }
                }
            }
        }
        _ => panic!("unknown op {op}"),
    }
}

// ---- scene ------------------------------------------------------------------------------

#[derive(Default)]
struct Rec(W);

impl Rec {
    fn head(&mut self, name: &str, id: u64) {
        self.0 .0.push_str("> ");
        self.0 .0.push_str(name);
        self.0.u(id);
    }
}

impl Backend for Rec {
    fn open_window(&mut self, _window: WindowId, _config: &WindowConfig) {
        unreachable!()
    }
    fn close_window(&mut self, _window: WindowId) {
        unreachable!()
    }
    fn window_metrics(&self, _window: WindowId) -> WindowMetrics {
        unreachable!()
    }
    fn set_window_root(&mut self, window: WindowId, root: Option<NodeId>) {
        self.head("root", u64::from(window));
        self.0.ou(root);
        self.0.end();
    }
    fn set_window_overlays(&mut self, window: WindowId, overlays: &[NodeId]) {
        self.head("overlays", u64::from(window));
        self.0.u(overlays.len() as u64);
        for o in overlays {
            self.0.u(*o);
        }
        self.0.end();
    }
    fn create_view(&mut self, id: NodeId, class: ViewClass) {
        self.head("create", id);
        self.0.u(class as u64);
        self.0.end();
    }
    fn destroy_view(&mut self, id: NodeId) {
        self.head("destroy", id);
        self.0.end();
    }
    fn set_children(&mut self, parent: NodeId, children: &[NodeId]) {
        self.head("children", parent);
        self.0.u(children.len() as u64);
        for c in children {
            self.0.u(*c);
        }
        self.0.end();
    }
    fn set_frame(&mut self, id: NodeId, frame: Rect) {
        self.head("frame", id);
        self.0.rect(frame);
        self.0.end();
    }
    fn set_decoration(&mut self, id: NodeId, d: &Decoration) {
        self.head("decoration", id);
        decoration(&mut self.0, d);
        self.0.end();
    }
    fn set_layer(&mut self, id: NodeId, layer: &LayerState) {
        self.head("layer", id);
        self.0.f(layer.opacity);
        self.0.affine(&layer.transform);
        self.0.b(layer.visible);
        self.0.end();
    }
    fn set_text(&mut self, id: NodeId, text: Option<&TextContent>) {
        self.head("text", id);
        match text {
            Some(t) => {
                text_block(&mut self.0, &t.block);
                self.0.insets(t.insets);
                self.0.u(t.vertical as u64);
                self.0.b(t.inline);
            }
            None => self.0.none(),
        }
        self.0.end();
    }
    fn set_text_geometry(&mut self, id: NodeId, g: TextGeometry) {
        self.head("textgeom", id);
        self.0.f(g.wrap_width);
        self.0.f(g.offset_x);
        self.0.f(g.offset_y);
        self.0.f(g.height);
        self.0.end();
    }
    fn set_focusable(&mut self, id: NodeId, focusable: bool) {
        self.head("focusable", id);
        self.0.b(focusable);
        self.0.end();
    }
    fn set_key_capture(&mut self, id: NodeId, keys: &str) {
        self.head("keys", id);
        self.0.s(keys);
        self.0.end();
    }
    fn set_text_input(&mut self, id: NodeId, enabled: bool) {
        self.head("textinput", id);
        self.0.b(enabled);
        self.0.end();
    }
    fn set_pointer_events(&mut self, id: NodeId, target_self: bool, target_children: bool) {
        self.head("pointer", id);
        self.0.b(target_self);
        self.0.b(target_children);
        self.0.end();
    }
    fn set_accessibility(&mut self, id: NodeId, a: Option<&Accessibility>) {
        self.head("a11y", id);
        accessibility(&mut self.0, a);
        self.0.end();
    }
    fn focus(&mut self, _id: Option<NodeId>) {
        unreachable!()
    }
    fn set_input_config(&mut self, _id: NodeId, _config: &InputConfig) {
        unreachable!()
    }
    fn set_input_text(&mut self, _id: NodeId, _text: &str, _selection: Option<(u32, u32)>) {
        unreachable!()
    }
    fn set_input_selection(&mut self, _id: NodeId, _start: u32, _end: u32) {
        unreachable!()
    }
    fn load_image(&mut self, _key: ImageKey, _source: ImageSource, _max: Option<u32>) {
        unreachable!()
    }
    fn release_image(&mut self, _key: ImageKey) {
        unreachable!()
    }
    fn set_image(&mut self, _id: NodeId, _image: Option<&ImageContent>) {
        unreachable!()
    }
    fn text_index_at(&self, _id: NodeId, _point: Point) -> Option<u32> {
        unreachable!()
    }
    fn set_text_selection(&mut self, _id: NodeId, _range: Option<(u32, u32)>) {
        unreachable!()
    }
    fn begin_text_drag(&mut self, _window: WindowId, _source: NodeId, _text: &str) {
        unreachable!()
    }
    fn set_media(&mut self, _id: NodeId, _state: &pam_desktop_ui::backend::MediaState) {
        unreachable!()
    }
    fn media_position(&self, _id: NodeId) -> Option<(f64, f64)> {
        unreachable!()
    }
    fn set_web_view(&mut self, _id: NodeId, _state: &pam_desktop_ui::backend::WebViewState) {
        unreachable!()
    }
    fn set_drawing(&mut self, _id: NodeId, _commands: &[pam_desktop_ui::backend::DrawCommand]) {
        unreachable!()
    }
    fn set_scroll_content(&mut self, id: NodeId, size: Size) {
        self.head("scrollcontent", id);
        self.0.size(size);
        self.0.end();
    }
    fn set_scroll_config(&mut self, id: NodeId, c: &ScrollConfig) {
        self.head("scrollconfig", id);
        self.0.b(c.horizontal);
        self.0.b(c.both);
        self.0.b(c.enabled);
        self.0.b(c.shows_indicators);
        self.0.of(c.scrollbar_thickness);
        self.0.oc(c.scrollbar_color);
        self.0.oc(c.scrollbar_track);
        self.0.b(c.reserved_gutter);
        self.0.f(c.thumb_inset);
        self.0.end();
    }
    fn scroll_to(&mut self, _id: NodeId, _offset: Point, _animated: bool) {
        unreachable!()
    }
    fn measure_text(&mut self, _block: &TextBlock, _max_width: f32) -> TextMetrics {
        unreachable!()
    }
    fn request_frame(&mut self) {
        unreachable!()
    }
    fn schedule_wake(&mut self, _delay_ms: u32) {
        unreachable!()
    }
    fn clipboard_set_text(&mut self, _text: &str) {
        unreachable!()
    }
    fn clipboard_text(&mut self, _done: Box<dyn FnOnce(Option<String>)>) {
        unreachable!()
    }
    fn show_alert(
        &mut self,
        _window: WindowId,
        _alert: &AlertConfig,
        _done: Box<dyn FnOnce(Option<usize>)>,
    ) {
        unreachable!()
    }
    fn set_appearance(&mut self, _dark: Option<bool>) {
        unreachable!()
    }
    fn set_menu_bar(&mut self, _menu: &[MenuNode]) {
        unreachable!()
    }
    fn popup_menu(
        &mut self,
        _window: WindowId,
        _position: Point,
        _menu: &[MenuNode],
        _done: Box<dyn FnOnce(Option<String>)>,
    ) {
        unreachable!()
    }
    fn set_tray(&mut self, _tray: Option<&TrayConfig>) {
        unreachable!()
    }
    fn pick_files(
        &mut self,
        _window: WindowId,
        _config: &FileDialogConfig,
        _done: Box<dyn FnOnce(Vec<std::path::PathBuf>)>,
    ) {
        unreachable!()
    }
    fn notify(&mut self, _notification: &NotificationConfig) {
        unreachable!()
    }
    fn window_command(&mut self, _window: WindowId, _command: &WindowCommand) {
        unreachable!()
    }
    fn window_state(&self, _window: WindowId) -> WindowState {
        unreachable!()
    }
    fn set_shortcuts(&mut self, _shortcuts: &[Shortcut]) {
        unreachable!()
    }
    fn set_cursor(&mut self, id: NodeId, cursor: Cursor) {
        self.head("cursor", id);
        self.0.u(cursor as u64);
        self.0.end();
    }
    fn set_tooltip(&mut self, id: NodeId, text: Option<&str>) {
        self.head("tooltip", id);
        match text {
            Some(s) => self.0.s(s),
            None => self.0.none(),
        }
        self.0.end();
    }
    fn begin_window_drag(&mut self, _window: WindowId) {
        unreachable!()
    }
    fn quit(&mut self) {
        unreachable!()
    }
}

const MOTION: [MotionProperty; 6] = [
    MotionProperty::Opacity,
    MotionProperty::TranslateX,
    MotionProperty::TranslateY,
    MotionProperty::ScaleX,
    MotionProperty::ScaleY,
    MotionProperty::Rotate,
];

fn motion_index(p: MotionProperty) -> u64 {
    MOTION.iter().position(|m| *m == p).unwrap() as u64
}

fn style_value(w: &mut W, v: Option<StyleValue>) {
    match v {
        None => w.none(),
        Some(StyleValue::Color(c)) => {
            w.w("c");
            w.u(u64::from(c));
        }
        Some(StyleValue::Length(l)) => {
            w.w("l");
            w.f(l);
        }
    }
}

fn action(w: &mut W, a: Option<Action>) {
    match a {
        None => w.none(),
        Some(Action::TabSelect { host, index }) => {
            w.u(0);
            w.u(host);
            w.u(u64::from(index));
        }
        Some(Action::ModalBackdrop { modal }) => {
            w.u(1);
            w.u(modal);
        }
        Some(Action::NavigationBack { host }) => {
            w.u(2);
            w.u(host);
        }
        Some(Action::Toggle { id }) => {
            w.u(3);
            w.u(id);
        }
        Some(Action::Chrome { command }) => {
            w.u(4);
            w.u(u64::from(command));
        }
    }
}

fn read_action(t: &mut T) -> Option<Action> {
    let kind = t.tok();
    Some(match kind {
        "-" => return None,
        "0" => Action::TabSelect {
            host: t.u64(),
            index: t.u64() as u32,
        },
        "1" => Action::ModalBackdrop { modal: t.u64() },
        "2" => Action::NavigationBack { host: t.u64() },
        "3" => Action::Toggle { id: t.u64() },
        _ => Action::Chrome {
            command: t.u64() as u16,
        },
    })
}

fn query(w: &mut W, scene: &Scene) {
    w.w("query");
    w.u(scene.root());
    w.u(scene.len() as u64);
    w.b(scene.is_empty());
    w.w("nodes");
    for node in scene.nodes() {
        w.u(node.id);
    }
    w.w("overlays");
    for o in scene.overlays() {
        w.u(*o);
    }
    let stats = scene.stats;
    w.u(stats.batches);
    w.u(stats.mutations);
    w.u(stats.commands);
    w.end();
    let root = scene.root();
    let order = scene.nodes_in_order();
    for &id in &order {
        let Some(node) = scene.node(id) else {
            w.w("missing");
            w.u(id);
            w.end();
            continue;
        };
        w.w("node");
        w.u(id);
        w.u(u64::from(node.kind as u8));
        w.u(node.parent);
        w.u(u64::from(node.index));
        w.rect(node.frame);
        w.u(node.class as u64);
        w.u(node.children.len() as u64);
        for c in &node.children {
            w.u(*c);
        }
        propmap(w, &node.props);
        w.w("|");
        decoration(w, &node.decoration);
        w.w("|");
        w.f(node.layer.opacity);
        w.affine(&node.layer.transform);
        w.b(node.layer.visible);
        action(w, node.action);
        w.b(node.is_pressable());
        w.b(node.is_synthetic());
        w.b(node.is_text_bearing());
        w.b(node.handles(PropKey::Text));
        w.b(node.handles(PropKey::Value));
        w.w("|");
        let ordered = scene.ordered_children(id);
        w.u(ordered.len() as u64);
        for c in ordered {
            w.u(c);
        }
        w.b(scene.is_effectively_visible(id));
        match scene.plain_text(id) {
            Some(s) => w.s(&s),
            None => w.none(),
        }
        match scene.text_insets(id) {
            Some(i) => w.insets(i),
            None => w.none(),
        }
        w.f(scene.visible_fraction(id, Size::new(400.0, 300.0)));
        w.point(scene.window_origin(id));
        w.point(scene.window_point(id, Point::new(3.0, 4.0)));
        w.point(scene.scroll_offset(id));
        w.size(scene.content_size(id));
        for p in MOTION {
            w.f(scene.displayed(id, p));
        }
        let motion = scene.motion(id);
        for p in MOTION {
            w.of(motion.get(p));
        }
        for slot in [LayerSlot::Presenter, LayerSlot::Interaction] {
            let o = scene.layer_override(id, slot);
            w.f(o.opacity);
            w.affine(&o.transform);
            w.b(o.hidden);
        }
        for key in TRANSITION_STYLES {
            style_value(w, scene.styled_value(id, key));
        }
        for layer in [
            StyleLayer::Interaction,
            StyleLayer::Presenter,
            StyleLayer::Transition,
        ] {
            match scene.style_overlay(id, layer) {
                Some(map) => propmap(w, map),
                None => w.none(),
            }
        }
        let boxes = scene.backdrop_boxes(id);
        w.u(boxes.len() as u64);
        for b in boxes {
            backdrop_box(w, b);
        }
        w.b(scene.fill_composited(id));
        match scene.effective_props(id) {
            Some(p) => {
                w.insets(p.padding());
                w.of(p.number(PropKey::Opacity));
            }
            None => w.none(),
        }
        w.b(scene.is_within(id, root));
        w.b(scene.is_within(root, id));
        w.w("|");
        match scene.text_block(id) {
            Some(b) => text_block(w, &b),
            None => w.none(),
        }
        w.end();
    }
    for reference in ["a", "b", "c"] {
        w.ou(scene.find_native_ref(root, reference));
        if let Some(&first) = order.first() {
            w.ou(scene.find_native_ref(first, reference));
        }
    }
    w.w("hits");
    for y in (0..=300).step_by(25) {
        for x in (0..=400).step_by(25) {
            w.ou(scene.hit_test(Point::new(x as f32 + 0.25, y as f32 + 0.25)));
        }
    }
    w.end();
    w.w("dump");
    w.s(&frame_dump::document(scene, 1).to_string());
    w.end();
}

fn changes(w: &mut W, scene: &mut Scene) {
    w.w("changes");
    for change in scene.take_changes() {
        match change {
            Change::Created(id, kind) => {
                w.w("C");
                w.u(id);
                w.u(u64::from(kind as u8));
            }
            Change::Removed(id, kind) => {
                w.w("R");
                w.u(id);
                w.u(u64::from(kind as u8));
            }
            Change::Updated(id, key) => {
                w.w("U");
                w.u(id);
                w.u(u64::from(key as u16));
            }
            Change::Motion {
                id,
                property,
                previous,
            } => {
                w.w("M");
                w.u(id);
                w.u(motion_index(property));
                w.of(previous);
            }
            Change::Style { id, key, previous } => {
                w.w("S");
                w.u(id);
                w.u(u64::from(key as u16));
                style_value(w, previous);
            }
            Change::Children(id) => {
                w.w("H");
                w.u(id);
            }
            Change::Frame(id) => {
                w.w("F");
                w.u(id);
            }
        }
    }
    w.end();
}

const DIRTY: [Dirty; 9] = [
    Dirty::CREATED,
    Dirty::CHILDREN,
    Dirty::FRAME,
    Dirty::DECORATION,
    Dirty::LAYER,
    Dirty::TEXT,
    Dirty::CONFIG,
    Dirty::ORDER,
    Dirty::CHILD_TEXT,
];

fn mutation(t: &mut T) -> Mutation {
    assert_eq!(t.tok(), "m");
    match t.tok() {
        "create" => {
            let id = t.u64();
            let parent = t.u64();
            let index = t.u64() as u32;
            let kind = t.kind();
            Mutation::Create(Node {
                id,
                parent,
                index,
                kind,
                properties: t.props(),
            })
        }
        "remove" => Mutation::Remove { id: t.u64() },
        "update" => Mutation::Update {
            id: t.u64(),
            key: PropKey::try_from(t.u64() as u16).unwrap(),
            value: t.value(),
        },
        "move" => Mutation::Move {
            id: t.u64(),
            parent: t.u64(),
            index: t.u64() as u32,
        },
        "layout" => Mutation::Layout {
            id: t.u64(),
            frame: Layout {
                x: t.f32(),
                y: t.f32(),
                width: t.f32(),
                height: t.f32(),
            },
        },
        "root" => Mutation::SetRoot { id: t.u64() },
        other => panic!("bad mutation {other}"),
    }
}

fn scene_script(lines: &[&str], w: &mut W) {
    let mut scene = Scene::new();
    let mut rec = Rec::default();
    let mut presenters = presenters::State::default();
    let mut i = 0;
    while i < lines.len() {
        let mut t = T(lines[i].split_whitespace());
        i += 1;
        let op = t.tok();
        match op {
            "apply" => {
                let n = t.u64() as usize;
                let batch: Vec<Mutation> = lines[i..i + n]
                    .iter()
                    .map(|line| mutation(&mut T(line.split_whitespace())))
                    .collect();
                i += n;
                scene.apply(batch);
            }
            "flush" => {
                let window = t.u64() as WindowId;
                scene.flush(&mut rec, window);
            }
            "clear" => scene.clear(&mut rec),
            "query" => query(w, &scene),
            "changes" => changes(w, &mut scene),
            "layer_override" => {
                let id = t.u64();
                let slot = if t.u64() == 0 {
                    LayerSlot::Presenter
                } else {
                    LayerSlot::Interaction
                };
                let opacity = t.f32();
                let m = [t.f32(), t.f32(), t.f32(), t.f32(), t.f32(), t.f32()];
                let hidden = t.u64() == 1;
                scene.set_layer_override(
                    id,
                    slot,
                    LayerOverride {
                        opacity,
                        transform: Affine {
                            a: m[0],
                            b: m[1],
                            c: m[2],
                            d: m[3],
                            tx: m[4],
                            ty: m[5],
                        },
                        hidden,
                    },
                );
            }
            "text_painted" => {
                let id = t.u64();
                scene.set_text_painted(id, t.u64() == 1);
            }
            "motion" => {
                let id = t.u64();
                let mut values = MotionValues::default();
                for p in MOTION {
                    values.set(p, t.of32());
                }
                scene.set_motion(id, values);
            }
            "style_overlay" => {
                let id = t.u64();
                let layer = match t.u64() {
                    0 => StyleLayer::Interaction,
                    1 => StyleLayer::Presenter,
                    _ => StyleLayer::Transition,
                };
                let overlay = t.opt_props();
                scene.set_style_overlay(id, layer, overlay);
            }
            "backdrop" => {
                let id = t.u64();
                let n = t.u64();
                let mut boxes = Vec::new();
                for _ in 0..n {
                    let rect = t.rect();
                    let radii = Radii {
                        top_left: t.f32(),
                        top_right: t.f32(),
                        bottom_right: t.f32(),
                        bottom_left: t.f32(),
                    };
                    let mut peek = t.0.clone();
                    let shadow = if peek.next() == Some("-") {
                        t.tok();
                        None
                    } else {
                        Some(Shadow {
                            offset: Point::new(t.f32(), t.f32()),
                            blur: t.f32(),
                            spread: t.f32(),
                            color: Color::from_wire(t.i64()),
                            inset: t.u64() == 1,
                        })
                    };
                    let fill = match t.value() {
                        Some(PropValue::Integer(c)) => Some(Color::from_wire(c)),
                        _ => None,
                    };
                    let mut peek = t.0.clone();
                    let clip = if peek.next() == Some("-") {
                        t.tok();
                        None
                    } else {
                        Some(t.rect())
                    };
                    boxes.push(BackdropBox {
                        rect,
                        radii,
                        shadow,
                        fill,
                        clip,
                    });
                }
                scene.set_backdrop_boxes(id, boxes);
            }
            "fill_composited" => {
                let id = t.u64();
                scene.set_fill_composited(id, t.u64() == 1);
            }
            "overlays" => scene.set_overlays(t.ids()),
            "passive" => scene.set_passive_overlays(t.ids()),
            "window_roots" => scene.set_window_roots(t.ids()),
            "host_overlays" => scene.set_host_overlays(t.ids()),
            "pointer_root" => {
                let token = t.tok();
                scene.set_pointer_root((token != "-").then(|| token.parse().unwrap()));
            }
            "scroll_offset" => {
                let id = t.u64();
                scene.set_scroll_offset(id, Point::new(t.f32(), t.f32()));
            }
            "synthetic" => {
                let parent = t.u64();
                let kind = t.kind();
                let props = t.props();
                let frame = t.rect();
                let order = t.u64() as u32;
                let a = read_action(&mut t);
                let id = scene.add_synthetic(parent, kind, props, frame, order, a);
                w.w("synthetic");
                w.u(id);
                w.end();
            }
            "remove_synthetic" => scene.remove_synthetic(t.u64()),
            "set_prop" => {
                let id = t.u64();
                let key = PropKey::try_from(t.u64() as u16).unwrap();
                scene.set_prop(id, key, t.value());
            }
            "synthetic_frame" => {
                let id = t.u64();
                scene.set_synthetic_frame(id, t.rect());
            }
            "invalidate_all" => scene.invalidate_all(),
            "touch" => {
                let id = t.u64();
                let bits = t.u64();
                let mut dirty = Dirty::NONE;
                for (bit, flag) in DIRTY.iter().enumerate() {
                    if bits & (1 << bit) != 0 {
                        dirty.insert(*flag);
                    }
                }
                scene.touch(id, dirty);
            }
            "environment" => {
                scene.environment.scale = t.f32();
                scene.environment.font_scale = t.f32();
            }
            other if presenters::op(&mut presenters, &mut scene, other, &mut t, w) => {}
            other => panic!("bad scene op {other}"),
        }
        if !rec.0 .0.is_empty() {
            w.0.push_str(&rec.0 .0);
            rec.0 .0.clear();
        }
    }
}

fn main() {
    let mut input = String::new();
    std::io::stdin().read_to_string(&mut input).unwrap();
    let lines: Vec<&str> = input.lines().collect();
    let stdout = std::io::stdout();
    let mut out = stdout.lock();
    if std::env::var_os("PD_PANIC_VERBOSE").is_none() {
        std::panic::set_hook(Box::new(|_| {}));
    }
    let mut i = 0;
    while i < lines.len() {
        let line = lines[i];
        i += 1;
        let mut w = W::default();
        if line == "media" {
            let start = i;
            while lines[i] != "endmedia" {
                i += 1;
            }
            let script = &lines[start..i];
            i += 1;
            w.0.push_str("media\n");
            let result = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
                let mut inner = W::default();
                media::media_script(script, &mut inner);
                inner.0
            }));
            match result {
                Ok(text) => w.0.push_str(&text),
                Err(_) => w.0.push_str("PANIC\n"),
            }
            w.0.push_str("endmedia\n");
        } else if line == "session" {
            let start = i;
            while lines[i] != "endsession" {
                i += 1;
            }
            let script = &lines[start..i];
            i += 1;
            w.0.push_str("session\n");
            let result = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
                let mut inner = W::default();
                controllers::session(script, &mut inner);
                inner.0
            }));
            match result {
                Ok(text) => w.0.push_str(&text),
                Err(_) => w.0.push_str("PANIC\n"),
            }
            w.0.push_str("endsession\n");
        } else if line == "scene" {
            let start = i;
            while lines[i] != "endscene" {
                i += 1;
            }
            let script = &lines[start..i];
            i += 1;
            w.0.push_str("scene\n");
            let result = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
                let mut inner = W::default();
                scene_script(script, &mut inner);
                inner.0
            }));
            match result {
                Ok(text) => w.0.push_str(&text),
                Err(_) => w.0.push_str("PANIC\n"),
            }
            w.0.push_str("endscene\n");
        } else {
            let mut t = T(line.split_whitespace());
            let op = t.tok();
            let result = std::panic::catch_unwind(std::panic::AssertUnwindSafe(|| {
                let mut inner = W::default();
                if !media::function_case(op, &mut T(t.0.clone()), &mut inner) {
                    function_case(op, &mut T(t.0.clone()), &mut inner);
                }
                inner.0
            }));
            w.0.push_str(op);
            match result {
                Ok(text) => w.0.push_str(&text),
                Err(_) => w.0.push_str(" PANIC"),
            }
            w.end();
        }
        out.write_all(w.0.as_bytes()).unwrap();
    }
}
