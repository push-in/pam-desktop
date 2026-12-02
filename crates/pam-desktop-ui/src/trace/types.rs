//! `.pdt` forms of every value a `Backend` method or a `BackendEvent`
//! carries. Struct fields are written in declaration order, which is also
//! the field order of `include/pam_desktop_backend.h`.

use super::codec::{Pdt, Reader, Result, Writer};
use crate::accessibility::{Accessibility, Action, Checked, LiveRegion, Role};
use crate::backend::{
    AlertButton, AlertButtonStyle, AlertConfig, BackdropBoxes, BackendEvent, Capitalization,
    DrawCommand, DrawPaint, DrawPathSegment, GesturePhase, ImageContent, ImageFit, ImageSource,
    InputConfig, InputEvent, InputPurpose, KeyEvent, MediaEvent, MediaSource, MediaState,
    Modifiers, PointerButton, PointerEvent, PointerPhase, ScrollConfig, TextContent, TextGeometry,
    VerticalAlign, ViewClass, WebSource, WebViewEvent, WebViewState, WindowConfig, WindowMetrics,
};
use crate::color::Color;
use crate::geometry::{Affine, Insets, Point, Rect, Size};
use crate::shell::{
    Accelerator, Cursor, FileDialogConfig, FileDialogKind, FileFilter, MenuNode, MenuRole,
    NotificationAction, NotificationConfig, ShareRequest, Shortcut, TrayConfig, WindowCommand,
    WindowState,
};
use crate::style::{
    BackdropBox, Border, BorderStyle, Decoration, Gradient, GradientShape, GradientStop,
    LayerState, RadialExtent, Radii, Shadow,
};
use crate::text::{
    CharMetrics, Ellipsize, FontSpec, InlineBox, TextAlign, TextBlock, TextMetrics, TextRun,
    TextShadow, TextWrap,
};
use crate::{pdt_enum, pdt_struct};

impl Pdt for Color {
    fn put(&self, w: &mut Writer) {
        w.atom(&format!(
            "%{:02x}{:02x}{:02x}{:02x}",
            self.r, self.g, self.b, self.a
        ));
    }
    fn get(r: &mut Reader) -> Result<Self> {
        let atom = r.atom()?;
        let value = atom
            .strip_prefix('%')
            .filter(|digits| digits.len() == 8)
            .and_then(|digits| u32::from_str_radix(digits, 16).ok())
            .ok_or_else(|| format!("bad color {atom}"))?;
        let [r, g, b, a] = value.to_be_bytes();
        Ok(Color { r, g, b, a })
    }
}

pdt_struct!(Point { x, y });
pdt_struct!(Size { width, height });
pdt_struct!(Rect {
    x,
    y,
    width,
    height
});
pdt_struct!(Insets {
    left,
    top,
    right,
    bottom
});
pdt_struct!(Affine { a, b, c, d, tx, ty });
pdt_struct!(Modifiers {
    shift,
    control,
    alt,
    meta
});

pdt_enum!(ViewClass {
    Box = "box",
    Scroll = "scroll",
    Input = "input",
    TextArea = "text-area",
    Surface = "surface",
    Media = "media",
    WebView = "web-view",
});
pdt_enum!(VerticalAlign {
    Top = "top",
    Center = "center",
    Bottom = "bottom",
});

// ---- decoration -----------------------------------------------------------

pdt_struct!(Radii {
    top_left,
    top_right,
    bottom_right,
    bottom_left
});
pdt_enum!(BorderStyle {
    Solid = "solid",
    Dashed = "dashed",
    Dotted = "dotted",
});
pdt_struct!(Border {
    widths,
    colors,
    style
});
pdt_struct!(GradientStop { color, offset });

impl Pdt for RadialExtent {
    fn put(&self, w: &mut Writer) {
        match self {
            Self::ClosestSide => w.atom("closest-side"),
            Self::ClosestCorner => w.atom("closest-corner"),
            Self::FarthestSide => w.atom("farthest-side"),
            Self::FarthestCorner => w.atom("farthest-corner"),
            Self::Explicit {
                horizontal,
                vertical,
            } => {
                w.open('{');
                w.atom("explicit");
                horizontal.put(w);
                vertical.put(w);
                w.close('}');
            }
        }
    }
    fn get(r: &mut Reader) -> Result<Self> {
        if r.peek_atom().is_none() {
            r.open('{')?;
            let name = r.atom()?;
            if name != "explicit" {
                return Err(format!("bad radial extent {name}"));
            }
            let value = Self::Explicit {
                horizontal: r.get()?,
                vertical: r.get()?,
            };
            r.close('}')?;
            return Ok(value);
        }
        match r.atom()?.as_str() {
            "closest-side" => Ok(Self::ClosestSide),
            "closest-corner" => Ok(Self::ClosestCorner),
            "farthest-side" => Ok(Self::FarthestSide),
            "farthest-corner" => Ok(Self::FarthestCorner),
            other => Err(format!("bad radial extent {other}")),
        }
    }
}

impl Pdt for GradientShape {
    fn put(&self, w: &mut Writer) {
        w.open('{');
        match self {
            Self::Linear { angle } => {
                w.atom("linear");
                angle.put(w);
            }
            Self::LinearPoints { start, end } => {
                w.atom("linear-points");
                start.put(w);
                end.put(w);
            }
            Self::Radial {
                center,
                circle,
                extent,
            } => {
                w.atom("radial");
                center.put(w);
                circle.put(w);
                extent.put(w);
            }
            Self::Conic { center, angle } => {
                w.atom("conic");
                center.put(w);
                angle.put(w);
            }
        }
        w.close('}');
    }
    fn get(r: &mut Reader) -> Result<Self> {
        r.open('{')?;
        let value = match r.atom()?.as_str() {
            "linear" => Self::Linear { angle: r.get()? },
            "linear-points" => Self::LinearPoints {
                start: r.get()?,
                end: r.get()?,
            },
            "radial" => Self::Radial {
                center: r.get()?,
                circle: r.get()?,
                extent: r.get()?,
            },
            "conic" => Self::Conic {
                center: r.get()?,
                angle: r.get()?,
            },
            other => return Err(format!("bad gradient shape {other}")),
        };
        r.close('}')?;
        Ok(value)
    }
}

pdt_struct!(Gradient {
    shape,
    stops,
    repeating
});
pdt_struct!(Shadow {
    offset,
    blur,
    spread,
    color,
    inset
});
pdt_struct!(BackdropBox {
    rect,
    radii,
    shadow,
    fill,
    clip
});
pdt_struct!(Decoration {
    background,
    gradients,
    radii,
    border,
    border_gradient,
    shadows,
    clip,
    blur,
    color_matrix,
    backdrop_blur,
    backdrop_boxes,
    fill_composited,
});
pdt_struct!(LayerState {
    opacity,
    transform,
    visible
});

// ---- text -----------------------------------------------------------------

pdt_struct!(FontSpec {
    family,
    size,
    weight,
    italic,
    features
});
pdt_struct!(TextRun {
    text,
    font,
    color,
    background,
    underline,
    strikethrough,
    letter_spacing,
    press,
});
pdt_enum!(TextAlign {
    Start = "start",
    Center = "center",
    End = "end",
    Justify = "justify",
});
pdt_enum!(TextWrap {
    Word = "word",
    WordChar = "word-char",
    Char = "char",
});
pdt_enum!(Ellipsize {
    Tail = "tail",
    Head = "head",
    Middle = "middle",
    Clip = "clip",
});
pdt_struct!(TextShadow {
    offset,
    radius,
    color
});
pdt_struct!(InlineBox {
    runs,
    padding,
    border,
    border_color,
    radius,
    background,
    line_height,
    inline_block,
});
pdt_struct!(TextBlock {
    runs,
    boxes,
    wrap,
    hyphens,
    align,
    max_lines,
    ellipsize,
    line_height,
    shadow,
    selectable,
    antialiased,
});
pdt_struct!(TextMetrics {
    width,
    height,
    first_baseline,
    line_count
});
pdt_struct!(CharMetrics { average, maximum });
pdt_struct!(TextContent {
    block,
    insets,
    vertical,
    inline
});
pdt_struct!(TextGeometry {
    wrap_width,
    offset_x,
    offset_y,
    height
});

// ---- inputs ---------------------------------------------------------------

pdt_enum!(InputPurpose {
    Text = "text",
    Email = "email",
    Number = "number",
    Decimal = "decimal",
    Phone = "phone",
    Url = "url",
    Search = "search",
});
pdt_enum!(Capitalization {
    None = "none",
    Sentences = "sentences",
    Words = "words",
    Characters = "characters",
});
pdt_struct!(InputConfig {
    placeholder,
    placeholder_color,
    font,
    color,
    align,
    vertical,
    insets,
    letter_spacing,
    line_height,
    antialiased,
    secure,
    editable,
    enabled,
    max_length,
    purpose,
    capitalization,
    spellcheck,
    selection_color,
    caret_color,
    caret_hidden,
    context_menu_hidden,
    select_on_focus,
    submit_on_enter,
});

// ---- accessibility --------------------------------------------------------

pdt_enum!(Role {
    Generic = "generic",
    Button = "button",
    TextInput = "text-input",
    Image = "image",
    Switch = "switch",
    Slider = "slider",
    Alert = "alert",
    Checkbox = "checkbox",
    ComboBox = "combo-box",
    Heading = "heading",
    Link = "link",
    Menu = "menu",
    MenuBar = "menu-bar",
    MenuItem = "menu-item",
    ProgressBar = "progress-bar",
    Radio = "radio",
    RadioGroup = "radio-group",
    ScrollBar = "scroll-bar",
    Search = "search",
    SpinButton = "spin-button",
    Summary = "summary",
    Tab = "tab",
    TabList = "tab-list",
    Text = "text",
    Timer = "timer",
    ToggleButton = "toggle-button",
    Toolbar = "toolbar",
    Grid = "grid",
    List = "list",
    ListItem = "list-item",
    Dialog = "dialog",
});
pdt_enum!(Checked {
    Unchecked = "unchecked",
    Checked = "checked",
    Mixed = "mixed",
});
pdt_enum!(LiveRegion {
    Off = "off",
    Polite = "polite",
    Assertive = "assertive",
});
pdt_struct!(Action { name, label });
pdt_struct!(Accessibility {
    role,
    hidden,
    hide_descendants,
    label,
    hint,
    identifier,
    value_text,
    range,
    checked,
    selected,
    expanded,
    disabled,
    busy,
    live,
    actions,
});

// ---- images, media, web views ---------------------------------------------

impl Pdt for ImageSource {
    fn put(&self, w: &mut Writer) {
        w.open('{');
        match self {
            Self::Bytes(bytes) => {
                w.atom("bytes");
                w.hex(bytes);
            }
            Self::File(path) => {
                w.atom("file");
                path.put(w);
            }
        }
        w.close('}');
    }
    fn get(r: &mut Reader) -> Result<Self> {
        r.open('{')?;
        let value = match r.atom()?.as_str() {
            "bytes" => Self::Bytes(r.hex()?.into()),
            "file" => Self::File(r.get()?),
            other => return Err(format!("bad image source {other}")),
        };
        r.close('}')?;
        Ok(value)
    }
}

pdt_enum!(ImageFit {
    Cover = "cover",
    Contain = "contain",
    Fill = "fill",
    Center = "center",
    Repeat = "repeat",
});
pdt_struct!(ImageContent {
    key,
    fit,
    tint,
    overlay,
    insets,
    opacity
});

impl Pdt for MediaSource {
    fn put(&self, w: &mut Writer) {
        w.open('{');
        match self {
            Self::Url(url) => {
                w.atom("url");
                url.put(w);
            }
            Self::File(path) => {
                w.atom("file");
                path.put(w);
            }
        }
        w.close('}');
    }
    fn get(r: &mut Reader) -> Result<Self> {
        r.open('{')?;
        let value = match r.atom()?.as_str() {
            "url" => Self::Url(r.get()?),
            "file" => Self::File(r.get()?),
            other => return Err(format!("bad media source {other}")),
        };
        r.close('}')?;
        Ok(value)
    }
}

pdt_struct!(MediaState {
    source,
    playing,
    seek,
    controls,
    looping,
    muted,
    volume,
    rate,
    fit,
});

impl Pdt for WebSource {
    fn put(&self, w: &mut Writer) {
        match self {
            Self::None => w.atom("none"),
            Self::Url(url) => {
                w.open('{');
                w.atom("url");
                url.put(w);
                w.close('}');
            }
            Self::Html(html) => {
                w.open('{');
                w.atom("html");
                html.put(w);
                w.close('}');
            }
        }
    }
    fn get(r: &mut Reader) -> Result<Self> {
        if r.peek_atom() == Some("none") {
            r.atom()?;
            return Ok(Self::None);
        }
        r.open('{')?;
        let value = match r.atom()?.as_str() {
            "url" => Self::Url(r.get()?),
            "html" => Self::Html(r.get()?),
            other => return Err(format!("bad web source {other}")),
        };
        r.close('}')?;
        Ok(value)
    }
}

pdt_struct!(WebViewState {
    source,
    stop,
    javascript,
    dom_storage,
    user_agent,
    injected_script,
    inline_media,
    allowed_hosts,
    scroll_enabled,
});

// ---- drawing --------------------------------------------------------------

impl Pdt for DrawPathSegment {
    fn put(&self, w: &mut Writer) {
        w.open('{');
        match self {
            Self::Move(point) => {
                w.atom("move");
                point.put(w);
            }
            Self::Line(point) => {
                w.atom("line");
                point.put(w);
            }
            Self::Cubic {
                control1,
                control2,
                to,
            } => {
                w.atom("cubic");
                control1.put(w);
                control2.put(w);
                to.put(w);
            }
            Self::Close => w.atom("close"),
        }
        w.close('}');
    }
    fn get(r: &mut Reader) -> Result<Self> {
        r.open('{')?;
        let value = match r.atom()?.as_str() {
            "move" => Self::Move(r.get()?),
            "line" => Self::Line(r.get()?),
            "cubic" => Self::Cubic {
                control1: r.get()?,
                control2: r.get()?,
                to: r.get()?,
            },
            "close" => Self::Close,
            other => return Err(format!("bad path segment {other}")),
        };
        r.close('}')?;
        Ok(value)
    }
}

impl Pdt for DrawPaint {
    fn put(&self, w: &mut Writer) {
        w.open('{');
        match self {
            Self::Solid(color) => {
                w.atom("solid");
                color.put(w);
            }
            Self::LinearGradient {
                from,
                to,
                start,
                end,
            } => {
                w.atom("linear-gradient");
                from.put(w);
                to.put(w);
                start.put(w);
                end.put(w);
            }
        }
        w.close('}');
    }
    fn get(r: &mut Reader) -> Result<Self> {
        r.open('{')?;
        let value = match r.atom()?.as_str() {
            "solid" => Self::Solid(r.get()?),
            "linear-gradient" => Self::LinearGradient {
                from: r.get()?,
                to: r.get()?,
                start: r.get()?,
                end: r.get()?,
            },
            other => return Err(format!("bad paint {other}")),
        };
        r.close('}')?;
        Ok(value)
    }
}

impl Pdt for DrawCommand {
    fn put(&self, w: &mut Writer) {
        w.open('{');
        match self {
            Self::Path {
                segments,
                fill,
                stroke,
                width,
            } => {
                w.atom("path");
                segments.put(w);
                fill.put(w);
                stroke.put(w);
                width.put(w);
            }
            Self::Text {
                text,
                baseline,
                font,
                color,
                align,
            } => {
                w.atom("text");
                text.put(w);
                baseline.put(w);
                font.put(w);
                color.put(w);
                align.put(w);
            }
            Self::Rect {
                rect,
                radius,
                color,
            } => {
                w.atom("rect");
                rect.put(w);
                radius.put(w);
                color.put(w);
            }
            Self::Circle {
                center,
                radius,
                color,
            } => {
                w.atom("circle");
                center.put(w);
                radius.put(w);
                color.put(w);
            }
            Self::Line {
                from,
                to,
                width,
                color,
            } => {
                w.atom("line");
                from.put(w);
                to.put(w);
                width.put(w);
                color.put(w);
            }
            Self::Stroke {
                points,
                width,
                color,
                erase,
            } => {
                w.atom("stroke");
                points.put(w);
                width.put(w);
                color.put(w);
                erase.put(w);
            }
            Self::PushGroup { clip } => {
                w.atom("push-group");
                clip.put(w);
            }
            Self::PopGroup => w.atom("pop-group"),
            Self::Bitmap {
                size,
                scale_x,
                scale_y,
            } => {
                w.atom("bitmap");
                size.put(w);
                scale_x.put(w);
                scale_y.put(w);
            }
        }
        w.close('}');
    }
    fn get(r: &mut Reader) -> Result<Self> {
        r.open('{')?;
        let value = match r.atom()?.as_str() {
            "path" => Self::Path {
                segments: r.get()?,
                fill: r.get()?,
                stroke: r.get()?,
                width: r.get()?,
            },
            "text" => Self::Text {
                text: r.get()?,
                baseline: r.get()?,
                font: r.get()?,
                color: r.get()?,
                align: r.get()?,
            },
            "rect" => Self::Rect {
                rect: r.get()?,
                radius: r.get()?,
                color: r.get()?,
            },
            "circle" => Self::Circle {
                center: r.get()?,
                radius: r.get()?,
                color: r.get()?,
            },
            "line" => Self::Line {
                from: r.get()?,
                to: r.get()?,
                width: r.get()?,
                color: r.get()?,
            },
            "stroke" => Self::Stroke {
                points: r.get()?,
                width: r.get()?,
                color: r.get()?,
                erase: r.get()?,
            },
            "push-group" => Self::PushGroup { clip: r.get()? },
            "pop-group" => Self::PopGroup,
            "bitmap" => Self::Bitmap {
                size: r.get()?,
                scale_x: r.get()?,
                scale_y: r.get()?,
            },
            other => return Err(format!("bad draw command {other}")),
        };
        r.close('}')?;
        Ok(value)
    }
}

// ---- dialogs, scrolling, windows ------------------------------------------

pdt_enum!(AlertButtonStyle {
    Default = "default",
    Cancel = "cancel",
    Destructive = "destructive",
});
pdt_struct!(AlertButton { label, style });
pdt_struct!(AlertConfig {
    title,
    message,
    buttons
});
pdt_struct!(ScrollConfig {
    horizontal,
    both,
    enabled,
    shows_indicators,
    scrollbar_thickness,
    scrollbar_color,
    scrollbar_track,
    reserved_gutter,
    thumb_inset,
});
pdt_struct!(WindowConfig {
    title,
    size,
    min_size,
    resizable,
    decorated,
    parent,
    modal,
    remember,
});
pdt_enum!(GesturePhase {
    Begin = "begin",
    Update = "update",
    End = "end",
    Cancel = "cancel",
});
pdt_struct!(WindowMetrics {
    size,
    scale,
    font_scale,
    dark,
    refresh_rate,
    reduced_motion,
});
pdt_enum!(BackdropBoxes {
    None = "none",
    Topmost = "topmost",
    All = "all",
});

// ---- shell ----------------------------------------------------------------

pdt_struct!(Accelerator { modifiers, key });
pdt_enum!(MenuRole {
    Quit = "quit",
    About = "about",
    Preferences = "preferences",
    Undo = "undo",
    Redo = "redo",
    Cut = "cut",
    Copy = "copy",
    Paste = "paste",
    SelectAll = "select-all",
    Minimize = "minimize",
    Zoom = "zoom",
    ToggleFullScreen = "toggle-full-screen",
    CloseWindow = "close-window",
    Hide = "hide",
    HideOthers = "hide-others",
    ShowAll = "show-all",
});

impl Pdt for MenuNode {
    fn put(&self, w: &mut Writer) {
        match self {
            Self::Separator => w.atom("separator"),
            Self::Item {
                id,
                label,
                accelerator,
                enabled,
                checked,
                role,
                destructive,
            } => {
                w.open('{');
                w.atom("item");
                id.put(w);
                label.put(w);
                accelerator.put(w);
                enabled.put(w);
                checked.put(w);
                role.put(w);
                destructive.put(w);
                w.close('}');
            }
            Self::Submenu {
                label,
                enabled,
                children,
            } => {
                w.open('{');
                w.atom("submenu");
                label.put(w);
                enabled.put(w);
                children.put(w);
                w.close('}');
            }
        }
    }
    fn get(r: &mut Reader) -> Result<Self> {
        if r.peek_atom() == Some("separator") {
            r.atom()?;
            return Ok(Self::Separator);
        }
        r.open('{')?;
        let value = match r.atom()?.as_str() {
            "item" => Self::Item {
                id: r.get()?,
                label: r.get()?,
                accelerator: r.get()?,
                enabled: r.get()?,
                checked: r.get()?,
                role: r.get()?,
                destructive: r.get()?,
            },
            "submenu" => Self::Submenu {
                label: r.get()?,
                enabled: r.get()?,
                children: r.get()?,
            },
            other => return Err(format!("bad menu node {other}")),
        };
        r.close('}')?;
        Ok(value)
    }
}

pdt_enum!(FileDialogKind {
    Open = "open",
    OpenMultiple = "open-multiple",
    Save = "save",
    SelectFolder = "select-folder",
});
pdt_struct!(FileFilter { name, extensions });
pdt_struct!(FileDialogConfig {
    kind,
    title,
    default_name,
    directory,
    filters
});
pdt_struct!(TrayConfig {
    icon,
    tooltip,
    menu
});
pdt_struct!(NotificationAction { id, label });
pdt_struct!(NotificationConfig {
    id,
    title,
    body,
    actions
});
pdt_struct!(Shortcut {
    id,
    accelerator,
    global
});
pdt_struct!(ShareRequest { text, title, files });
pdt_struct!(WindowState {
    maximized,
    minimized,
    full_screen,
    focused
});
pdt_enum!(Cursor {
    Default = "default",
    Pointer = "pointer",
    Text = "text",
    Grab = "grab",
    Grabbing = "grabbing",
    NotAllowed = "not-allowed",
    Crosshair = "crosshair",
    Wait = "wait",
    Move = "move",
    ResizeHorizontal = "resize-horizontal",
    ResizeVertical = "resize-vertical",
});

impl Pdt for WindowCommand {
    fn put(&self, w: &mut Writer) {
        let unit = |w: &mut Writer, name: &str| w.atom(name);
        match self {
            Self::Minimize => return unit(w, "minimize"),
            Self::Maximize => return unit(w, "maximize"),
            Self::Restore => return unit(w, "restore"),
            Self::Focus => return unit(w, "focus"),
            Self::Center => return unit(w, "center"),
            Self::Show => return unit(w, "show"),
            Self::Hide => return unit(w, "hide"),
            Self::Close => return unit(w, "close"),
            _ => {}
        }
        w.open('{');
        match self {
            Self::SetTitle(title) => {
                w.atom("set-title");
                title.put(w);
            }
            Self::SetSize(size) => {
                w.atom("set-size");
                size.put(w);
            }
            Self::SetMinSize(size) => {
                w.atom("set-min-size");
                size.put(w);
            }
            Self::SetResizable(flag) => {
                w.atom("set-resizable");
                flag.put(w);
            }
            Self::SetFullScreen(flag) => {
                w.atom("set-full-screen");
                flag.put(w);
            }
            Self::SetAlwaysOnTop(flag) => {
                w.atom("set-always-on-top");
                flag.put(w);
            }
            Self::SetProgress(progress) => {
                w.atom("set-progress");
                progress.put(w);
            }
            Self::SetBadge(badge) => {
                w.atom("set-badge");
                badge.put(w);
            }
            _ => {}
        }
        w.close('}');
    }
    fn get(r: &mut Reader) -> Result<Self> {
        if let Some(atom) = r.peek_atom() {
            let value = match atom {
                "minimize" => Self::Minimize,
                "maximize" => Self::Maximize,
                "restore" => Self::Restore,
                "focus" => Self::Focus,
                "center" => Self::Center,
                "show" => Self::Show,
                "hide" => Self::Hide,
                "close" => Self::Close,
                other => return Err(format!("bad window command {other}")),
            };
            r.atom()?;
            return Ok(value);
        }
        r.open('{')?;
        let value = match r.atom()?.as_str() {
            "set-title" => Self::SetTitle(r.get()?),
            "set-size" => Self::SetSize(r.get()?),
            "set-min-size" => Self::SetMinSize(r.get()?),
            "set-resizable" => Self::SetResizable(r.get()?),
            "set-full-screen" => Self::SetFullScreen(r.get()?),
            "set-always-on-top" => Self::SetAlwaysOnTop(r.get()?),
            "set-progress" => Self::SetProgress(r.get()?),
            "set-badge" => Self::SetBadge(r.get()?),
            other => return Err(format!("bad window command {other}")),
        };
        r.close('}')?;
        Ok(value)
    }
}

// ---- printing -------------------------------------------------------------

pdt_struct!(crate::printing::TextBlock {
    text,
    x,
    y,
    width,
    height,
    size,
    bold,
    align,
});
pdt_struct!(crate::printing::Document {
    title,
    width,
    height,
    pages
});

// ---- events ---------------------------------------------------------------

pdt_enum!(PointerPhase {
    Down = "down",
    Up = "up",
    Move = "move",
    Cancel = "cancel",
    Leave = "leave",
});
pdt_enum!(PointerButton {
    Primary = "primary",
    Secondary = "secondary",
    Middle = "middle",
});
pdt_struct!(PointerEvent {
    window,
    phase,
    position,
    button,
    modifiers,
    click_count,
    time_ms,
});
pdt_struct!(KeyEvent {
    window,
    pressed,
    key,
    modifiers,
    repeat
});

impl Pdt for InputEvent {
    fn put(&self, w: &mut Writer) {
        w.open('{');
        match self {
            Self::Edited { text, selection } => {
                w.atom("edited");
                text.put(w);
                selection.put(w);
            }
            Self::SelectionChanged { start, end } => {
                w.atom("selection-changed");
                start.put(w);
                end.put(w);
            }
            Self::KeyPressed { key } => {
                w.atom("key-pressed");
                key.put(w);
            }
            Self::Submitted => w.atom("submitted"),
            Self::ContentSizeChanged { size } => {
                w.atom("content-size-changed");
                size.put(w);
            }
        }
        w.close('}');
    }
    fn get(r: &mut Reader) -> Result<Self> {
        r.open('{')?;
        let value = match r.atom()?.as_str() {
            "edited" => Self::Edited {
                text: r.get()?,
                selection: r.get()?,
            },
            "selection-changed" => Self::SelectionChanged {
                start: r.get()?,
                end: r.get()?,
            },
            "key-pressed" => Self::KeyPressed { key: r.get()? },
            "submitted" => Self::Submitted,
            "content-size-changed" => Self::ContentSizeChanged { size: r.get()? },
            other => return Err(format!("bad input event {other}")),
        };
        r.close('}')?;
        Ok(value)
    }
}

impl Pdt for MediaEvent {
    fn put(&self, w: &mut Writer) {
        w.open('{');
        match self {
            Self::Ready {
                width,
                height,
                duration,
            } => {
                w.atom("ready");
                width.put(w);
                height.put(w);
                duration.put(w);
            }
            Self::Rendered => w.atom("rendered"),
            Self::Buffering(flag) => {
                w.atom("buffering");
                flag.put(w);
            }
            Self::Ended => w.atom("ended"),
            Self::Failed(message) => {
                w.atom("failed");
                message.put(w);
            }
            Self::Playing(flag) => {
                w.atom("playing");
                flag.put(w);
            }
        }
        w.close('}');
    }
    fn get(r: &mut Reader) -> Result<Self> {
        r.open('{')?;
        let value = match r.atom()?.as_str() {
            "ready" => Self::Ready {
                width: r.get()?,
                height: r.get()?,
                duration: r.get()?,
            },
            "rendered" => Self::Rendered,
            "buffering" => Self::Buffering(r.get()?),
            "ended" => Self::Ended,
            "failed" => Self::Failed(r.get()?),
            "playing" => Self::Playing(r.get()?),
            other => return Err(format!("bad media event {other}")),
        };
        r.close('}')?;
        Ok(value)
    }
}

impl Pdt for WebViewEvent {
    fn put(&self, w: &mut Writer) {
        w.open('{');
        match self {
            Self::Loaded { url } => {
                w.atom("loaded");
                url.put(w);
            }
            Self::Failed(message) => {
                w.atom("failed");
                message.put(w);
            }
            Self::Blocked { url } => {
                w.atom("blocked");
                url.put(w);
            }
            Self::Message { message, url } => {
                w.atom("message");
                message.put(w);
                url.put(w);
            }
        }
        w.close('}');
    }
    fn get(r: &mut Reader) -> Result<Self> {
        r.open('{')?;
        let value = match r.atom()?.as_str() {
            "loaded" => Self::Loaded { url: r.get()? },
            "failed" => Self::Failed(r.get()?),
            "blocked" => Self::Blocked { url: r.get()? },
            "message" => Self::Message {
                message: r.get()?,
                url: r.get()?,
            },
            other => return Err(format!("bad web view event {other}")),
        };
        r.close('}')?;
        Ok(value)
    }
}

/// An event is written as its kebab-case variant name followed by its
/// fields, without braces (it is the rest of an `< event` line).
impl Pdt for BackendEvent {
    fn put(&self, w: &mut Writer) {
        match self {
            Self::Pointer(event) => {
                w.atom("pointer");
                event.put(w);
            }
            Self::Key(event) => {
                w.atom("key");
                event.put(w);
            }
            Self::BackRequested { window } => {
                w.atom("back-requested");
                window.put(w);
            }
            Self::FocusChanged { id, focused } => {
                w.atom("focus-changed");
                id.put(w);
                focused.put(w);
            }
            Self::Input { id, event } => {
                w.atom("input");
                id.put(w);
                event.put(w);
            }
            Self::TextCommitted { id, text } => {
                w.atom("text-committed");
                id.put(w);
                text.put(w);
            }
            Self::MenuAction { id } => {
                w.atom("menu-action");
                id.put(w);
            }
            Self::Shortcut { id } => {
                w.atom("shortcut");
                id.put(w);
            }
            Self::TrayActivated => w.atom("tray-activated"),
            Self::NotificationActivated { id, action } => {
                w.atom("notification-activated");
                id.put(w);
                action.put(w);
            }
            Self::FilesDropped {
                window,
                position,
                paths,
            } => {
                w.atom("files-dropped");
                window.put(w);
                position.put(w);
                paths.put(w);
            }
            Self::WindowStateChanged { window, state } => {
                w.atom("window-state-changed");
                window.put(w);
                state.put(w);
            }
            Self::WindowResized {
                window,
                size,
                scale,
            } => {
                w.atom("window-resized");
                window.put(w);
                size.put(w);
                scale.put(w);
            }
            Self::WindowCloseRequested { window } => {
                w.atom("window-close-requested");
                window.put(w);
            }
            Self::WindowFocusChanged { window, focused } => {
                w.atom("window-focus-changed");
                window.put(w);
                focused.put(w);
            }
            Self::AppearanceChanged { dark } => {
                w.atom("appearance-changed");
                dark.put(w);
            }
            Self::MetricsChanged => w.atom("metrics-changed"),
            Self::OpenUrl(url) => {
                w.atom("open-url");
                url.put(w);
            }
            Self::Frame { time_ms } => {
                w.atom("frame");
                time_ms.put(w);
            }
            Self::Wake => w.atom("wake"),
            Self::ScrollChanged { id, offset } => {
                w.atom("scroll-changed");
                id.put(w);
                offset.put(w);
            }
            Self::Wheel {
                window,
                position,
                delta,
                modifiers,
            } => {
                w.atom("wheel");
                window.put(w);
                position.put(w);
                delta.put(w);
                modifiers.put(w);
            }
            Self::Magnify {
                window,
                position,
                phase,
                scale,
            } => {
                w.atom("magnify");
                window.put(w);
                position.put(w);
                phase.put(w);
                scale.put(w);
            }
            Self::Rotate {
                window,
                position,
                phase,
                radians,
            } => {
                w.atom("rotate");
                window.put(w);
                position.put(w);
                phase.put(w);
                radians.put(w);
            }
            Self::DragMotion { window, position } => {
                w.atom("drag-motion");
                window.put(w);
                position.put(w);
            }
            Self::TextDropped {
                window,
                position,
                text,
            } => {
                w.atom("text-dropped");
                window.put(w);
                position.put(w);
                text.put(w);
            }
            Self::DragFinished { source, dropped } => {
                w.atom("drag-finished");
                source.put(w);
                dropped.put(w);
            }
            Self::Media { id, event } => {
                w.atom("media");
                id.put(w);
                event.put(w);
            }
            Self::WebView { id, event } => {
                w.atom("web-view");
                id.put(w);
                event.put(w);
            }
            Self::AccessibilityAction { id, name } => {
                w.atom("accessibility-action");
                id.put(w);
                name.put(w);
            }
            Self::ImageLoaded { key, size } => {
                w.atom("image-loaded");
                key.put(w);
                size.put(w);
            }
            Self::ImageFailed { key, message } => {
                w.atom("image-failed");
                key.put(w);
                message.put(w);
            }
        }
    }
    fn get(r: &mut Reader) -> Result<Self> {
        Ok(match r.atom()?.as_str() {
            "pointer" => Self::Pointer(r.get()?),
            "key" => Self::Key(r.get()?),
            "back-requested" => Self::BackRequested { window: r.get()? },
            "focus-changed" => Self::FocusChanged {
                id: r.get()?,
                focused: r.get()?,
            },
            "input" => Self::Input {
                id: r.get()?,
                event: r.get()?,
            },
            "text-committed" => Self::TextCommitted {
                id: r.get()?,
                text: r.get()?,
            },
            "menu-action" => Self::MenuAction { id: r.get()? },
            "shortcut" => Self::Shortcut { id: r.get()? },
            "tray-activated" => Self::TrayActivated,
            "notification-activated" => Self::NotificationActivated {
                id: r.get()?,
                action: r.get()?,
            },
            "files-dropped" => Self::FilesDropped {
                window: r.get()?,
                position: r.get()?,
                paths: r.get()?,
            },
            "window-state-changed" => Self::WindowStateChanged {
                window: r.get()?,
                state: r.get()?,
            },
            "window-resized" => Self::WindowResized {
                window: r.get()?,
                size: r.get()?,
                scale: r.get()?,
            },
            "window-close-requested" => Self::WindowCloseRequested { window: r.get()? },
            "window-focus-changed" => Self::WindowFocusChanged {
                window: r.get()?,
                focused: r.get()?,
            },
            "appearance-changed" => Self::AppearanceChanged { dark: r.get()? },
            "metrics-changed" => Self::MetricsChanged,
            "open-url" => Self::OpenUrl(r.get()?),
            "frame" => Self::Frame { time_ms: r.get()? },
            "wake" => Self::Wake,
            "scroll-changed" => Self::ScrollChanged {
                id: r.get()?,
                offset: r.get()?,
            },
            "wheel" => Self::Wheel {
                window: r.get()?,
                position: r.get()?,
                delta: r.get()?,
                modifiers: r.get()?,
            },
            "magnify" => Self::Magnify {
                window: r.get()?,
                position: r.get()?,
                phase: r.get()?,
                scale: r.get()?,
            },
            "rotate" => Self::Rotate {
                window: r.get()?,
                position: r.get()?,
                phase: r.get()?,
                radians: r.get()?,
            },
            "drag-motion" => Self::DragMotion {
                window: r.get()?,
                position: r.get()?,
            },
            "text-dropped" => Self::TextDropped {
                window: r.get()?,
                position: r.get()?,
                text: r.get()?,
            },
            "drag-finished" => Self::DragFinished {
                source: r.get()?,
                dropped: r.get()?,
            },
            "media" => Self::Media {
                id: r.get()?,
                event: r.get()?,
            },
            "web-view" => Self::WebView {
                id: r.get()?,
                event: r.get()?,
            },
            "accessibility-action" => Self::AccessibilityAction {
                id: r.get()?,
                name: r.get()?,
            },
            "image-loaded" => Self::ImageLoaded {
                key: r.get()?,
                size: r.get()?,
            },
            "image-failed" => Self::ImageFailed {
                key: r.get()?,
                message: r.get()?,
            },
            other => return Err(format!("bad event {other}")),
        })
    }
}
