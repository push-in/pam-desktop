// Copied verbatim from core/tests/parity/recorder/src/main.rs (stage 5a):
// the output writer, the case tokenizer and the recording backend, so the
// chrome parity check prints backend calls exactly as the scene check does.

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
