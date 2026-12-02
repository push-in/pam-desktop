//! `TracingBackend` writes one `>` line per `Backend` call (with its answer)
//! and forwards it; `ScriptedBackend` is the backend of a driven runtime:
//! it answers with the recorded answers, or a deterministic fake.

use super::codec::{Pdt, Writer};
use super::{output, recorded_answer};
use crate::backend::{
    AlertConfig, BackdropBoxes, Backend, DrawCommand, ImageContent, ImageKey, ImageSource,
    InputConfig, MediaState, NodeId, ScrollConfig, TextContent, TextGeometry, ViewClass,
    WebViewState, WindowConfig, WindowId, WindowMetrics,
};
use crate::geometry::{Point, Rect, Size};
use crate::shell::{
    Cursor, FileDialogConfig, MenuNode, NotificationConfig, ShareRequest, Shortcut, TrayConfig,
    WindowCommand, WindowState,
};
use crate::style::{Decoration, LayerState};
use crate::text::{CharMetrics, TextBlock, TextMetrics};

/// Forwards every call to `inner` and traces it.
pub struct TracingBackend<B> {
    pub inner: B,
}

impl<B> TracingBackend<B> {
    pub fn new(inner: B) -> Self {
        Self { inner }
    }
}

/// Builds a call line.
struct Line(Writer);

impl Line {
    fn new(method: &str) -> Self {
        Self(Writer::new(method))
    }

    fn arg<T: Pdt>(mut self, value: &T) -> Self {
        value.put(&mut self.0);
        self
    }

    fn slice<T: Pdt + Clone>(mut self, values: &[T]) -> Self {
        self.0.open('[');
        for value in values {
            value.put(&mut self.0);
        }
        self.0.close(']');
        self
    }

    fn emit(self) {
        output(&self.0.finish());
    }

    fn answer<T: Pdt>(mut self, value: &T) {
        self.0.atom("=>");
        value.put(&mut self.0);
        output(&self.0.finish());
    }
}

impl<B: Backend> Backend for TracingBackend<B> {
    fn set_asset_root(&mut self, root: &std::path::Path) {
        self.inner.set_asset_root(root);
        Line::new("set_asset_root").arg(&root.to_path_buf()).emit();
    }

    fn open_window(&mut self, window: WindowId, config: &WindowConfig) {
        self.inner.open_window(window, config);
        Line::new("open_window").arg(&window).arg(config).emit();
    }

    fn close_window(&mut self, window: WindowId) {
        self.inner.close_window(window);
        Line::new("close_window").arg(&window).emit();
    }

    fn window_metrics(&self, window: WindowId) -> WindowMetrics {
        let metrics = self.inner.window_metrics(window);
        Line::new("window_metrics").arg(&window).answer(&metrics);
        metrics
    }

    fn set_window_root(&mut self, window: WindowId, root: Option<NodeId>) {
        self.inner.set_window_root(window, root);
        Line::new("set_window_root").arg(&window).arg(&root).emit();
    }

    fn set_window_overlays(&mut self, window: WindowId, overlays: &[NodeId]) {
        self.inner.set_window_overlays(window, overlays);
        Line::new("set_window_overlays")
            .arg(&window)
            .slice(overlays)
            .emit();
    }

    fn create_view(&mut self, id: NodeId, class: ViewClass) {
        self.inner.create_view(id, class);
        Line::new("create_view").arg(&id).arg(&class).emit();
    }

    fn destroy_view(&mut self, id: NodeId) {
        self.inner.destroy_view(id);
        Line::new("destroy_view").arg(&id).emit();
    }

    fn set_children(&mut self, parent: NodeId, children: &[NodeId]) {
        self.inner.set_children(parent, children);
        Line::new("set_children")
            .arg(&parent)
            .slice(children)
            .emit();
    }

    fn set_frame(&mut self, id: NodeId, frame: Rect) {
        self.inner.set_frame(id, frame);
        Line::new("set_frame").arg(&id).arg(&frame).emit();
    }

    fn set_decoration(&mut self, id: NodeId, decoration: &Decoration) {
        self.inner.set_decoration(id, decoration);
        Line::new("set_decoration").arg(&id).arg(decoration).emit();
    }

    fn set_layer(&mut self, id: NodeId, layer: &LayerState) {
        self.inner.set_layer(id, layer);
        Line::new("set_layer").arg(&id).arg(layer).emit();
    }

    fn set_text(&mut self, id: NodeId, text: Option<&TextContent>) {
        self.inner.set_text(id, text);
        Line::new("set_text").arg(&id).arg(&text.cloned()).emit();
    }

    fn set_text_geometry(&mut self, id: NodeId, geometry: TextGeometry) {
        self.inner.set_text_geometry(id, geometry);
        Line::new("set_text_geometry")
            .arg(&id)
            .arg(&geometry)
            .emit();
    }

    fn set_focusable(&mut self, id: NodeId, focusable: bool) {
        self.inner.set_focusable(id, focusable);
        Line::new("set_focusable").arg(&id).arg(&focusable).emit();
    }

    fn set_key_capture(&mut self, id: NodeId, keys: &str) {
        self.inner.set_key_capture(id, keys);
        Line::new("set_key_capture")
            .arg(&id)
            .arg(&keys.to_owned())
            .emit();
    }

    fn set_text_input(&mut self, id: NodeId, enabled: bool) {
        self.inner.set_text_input(id, enabled);
        Line::new("set_text_input").arg(&id).arg(&enabled).emit();
    }

    fn set_pointer_events(&mut self, id: NodeId, target_self: bool, target_children: bool) {
        self.inner
            .set_pointer_events(id, target_self, target_children);
        Line::new("set_pointer_events")
            .arg(&id)
            .arg(&target_self)
            .arg(&target_children)
            .emit();
    }

    fn set_accessibility(
        &mut self,
        id: NodeId,
        accessibility: Option<&crate::accessibility::Accessibility>,
    ) {
        self.inner.set_accessibility(id, accessibility);
        Line::new("set_accessibility")
            .arg(&id)
            .arg(&accessibility.cloned())
            .emit();
    }

    fn focus(&mut self, id: Option<NodeId>) {
        self.inner.focus(id);
        Line::new("focus").arg(&id).emit();
    }

    fn set_input_config(&mut self, id: NodeId, config: &InputConfig) {
        self.inner.set_input_config(id, config);
        Line::new("set_input_config").arg(&id).arg(config).emit();
    }

    fn set_input_text(&mut self, id: NodeId, text: &str, selection: Option<(u32, u32)>) {
        self.inner.set_input_text(id, text, selection);
        Line::new("set_input_text")
            .arg(&id)
            .arg(&text.to_owned())
            .arg(&selection)
            .emit();
    }

    fn set_input_selection(&mut self, id: NodeId, start: u32, end: u32) {
        self.inner.set_input_selection(id, start, end);
        Line::new("set_input_selection")
            .arg(&id)
            .arg(&start)
            .arg(&end)
            .emit();
    }

    fn load_image(&mut self, key: ImageKey, source: ImageSource, max_dimension: Option<u32>) {
        let line = Line::new("load_image")
            .arg(&key)
            .arg(&source)
            .arg(&max_dimension);
        self.inner.load_image(key, source, max_dimension);
        line.emit();
    }

    fn release_image(&mut self, key: ImageKey) {
        self.inner.release_image(key);
        Line::new("release_image").arg(&key).emit();
    }

    fn set_image(&mut self, id: NodeId, image: Option<&ImageContent>) {
        self.inner.set_image(id, image);
        Line::new("set_image").arg(&id).arg(&image.copied()).emit();
    }

    fn text_index_at(&self, id: NodeId, point: Point) -> Option<u32> {
        let index = self.inner.text_index_at(id, point);
        Line::new("text_index_at")
            .arg(&id)
            .arg(&point)
            .answer(&index);
        index
    }

    fn set_text_selection(&mut self, id: NodeId, range: Option<(u32, u32)>) {
        self.inner.set_text_selection(id, range);
        Line::new("set_text_selection").arg(&id).arg(&range).emit();
    }

    fn begin_text_drag(&mut self, window: WindowId, source: NodeId, text: &str) {
        self.inner.begin_text_drag(window, source, text);
        Line::new("begin_text_drag")
            .arg(&window)
            .arg(&source)
            .arg(&text.to_owned())
            .emit();
    }

    fn announce(&mut self, message: &str, assertive: bool) -> bool {
        let handed = self.inner.announce(message, assertive);
        Line::new("announce")
            .arg(&message.to_owned())
            .arg(&assertive)
            .answer(&handed);
        handed
    }

    fn print_document(
        &mut self,
        window: WindowId,
        document: crate::printing::Document,
        complete: crate::printing::PrintCompletion,
    ) {
        let line = Line::new("print_document").arg(&window).arg(&document);
        self.inner.print_document(window, document, complete);
        line.emit();
    }

    fn share(&mut self, window: WindowId, request: &ShareRequest) -> bool {
        let opened = self.inner.share(window, request);
        Line::new("share").arg(&window).arg(request).answer(&opened);
        opened
    }

    fn set_content_protection(&mut self, enabled: bool) -> bool {
        let enforced = self.inner.set_content_protection(enabled);
        Line::new("set_content_protection")
            .arg(&enabled)
            .answer(&enforced);
        enforced
    }

    fn screen_reader_active(&self) -> bool {
        let active = self.inner.screen_reader_active();
        Line::new("screen_reader_active").answer(&active);
        active
    }

    fn composites_backdrop_boxes(&self) -> BackdropBoxes {
        let boxes = self.inner.composites_backdrop_boxes();
        Line::new("composites_backdrop_boxes").answer(&boxes);
        boxes
    }

    fn set_media(&mut self, id: NodeId, state: &MediaState) {
        self.inner.set_media(id, state);
        Line::new("set_media").arg(&id).arg(state).emit();
    }

    fn media_position(&self, id: NodeId) -> Option<(f64, f64)> {
        let position = self.inner.media_position(id);
        Line::new("media_position").arg(&id).answer(&position);
        position
    }

    fn set_web_view(&mut self, id: NodeId, state: &WebViewState) {
        self.inner.set_web_view(id, state);
        Line::new("set_web_view").arg(&id).arg(state).emit();
    }

    fn set_drawing(&mut self, id: NodeId, commands: &[DrawCommand]) {
        self.inner.set_drawing(id, commands);
        Line::new("set_drawing").arg(&id).slice(commands).emit();
    }

    fn set_scroll_content(&mut self, id: NodeId, size: Size) {
        self.inner.set_scroll_content(id, size);
        Line::new("set_scroll_content").arg(&id).arg(&size).emit();
    }

    fn set_scroll_config(&mut self, id: NodeId, config: &ScrollConfig) {
        self.inner.set_scroll_config(id, config);
        Line::new("set_scroll_config").arg(&id).arg(config).emit();
    }

    fn scroll_to(&mut self, id: NodeId, offset: Point, animated: bool) {
        self.inner.scroll_to(id, offset, animated);
        Line::new("scroll_to")
            .arg(&id)
            .arg(&offset)
            .arg(&animated)
            .emit();
    }

    fn measure_text(&mut self, block: &TextBlock, max_width: f32) -> TextMetrics {
        let metrics = self.inner.measure_text(block, max_width);
        Line::new("measure_text")
            .arg(block)
            .arg(&max_width)
            .answer(&metrics);
        metrics
    }

    fn text_control_metrics(&mut self, block: &TextBlock) -> Option<CharMetrics> {
        let metrics = self.inner.text_control_metrics(block);
        Line::new("text_control_metrics")
            .arg(block)
            .answer(&metrics);
        metrics
    }

    fn request_frame(&mut self) {
        self.inner.request_frame();
        Line::new("request_frame").emit();
    }

    fn schedule_wake(&mut self, delay_ms: u32) {
        self.inner.schedule_wake(delay_ms);
        Line::new("schedule_wake").arg(&delay_ms).emit();
    }

    fn clipboard_set_text(&mut self, text: &str) {
        self.inner.clipboard_set_text(text);
        Line::new("clipboard_set_text").arg(&text.to_owned()).emit();
    }

    fn clipboard_text(&mut self, done: Box<dyn FnOnce(Option<String>)>) {
        self.inner.clipboard_text(done);
        Line::new("clipboard_text").emit();
    }

    fn show_alert(
        &mut self,
        window: WindowId,
        alert: &AlertConfig,
        done: Box<dyn FnOnce(Option<usize>)>,
    ) {
        let line = Line::new("show_alert").arg(&window).arg(alert);
        self.inner.show_alert(window, alert, done);
        line.emit();
    }

    fn set_appearance(&mut self, dark: Option<bool>) {
        self.inner.set_appearance(dark);
        Line::new("set_appearance").arg(&dark).emit();
    }

    fn set_menu_bar(&mut self, menu: &[MenuNode]) {
        self.inner.set_menu_bar(menu);
        Line::new("set_menu_bar").slice(menu).emit();
    }

    fn popup_menu(
        &mut self,
        window: WindowId,
        position: Point,
        menu: &[MenuNode],
        done: Box<dyn FnOnce(Option<String>)>,
    ) {
        let line = Line::new("popup_menu")
            .arg(&window)
            .arg(&position)
            .slice(menu);
        self.inner.popup_menu(window, position, menu, done);
        line.emit();
    }

    fn set_tray(&mut self, tray: Option<&TrayConfig>) {
        self.inner.set_tray(tray);
        Line::new("set_tray").arg(&tray.cloned()).emit();
    }

    fn pick_files(
        &mut self,
        window: WindowId,
        config: &FileDialogConfig,
        done: Box<dyn FnOnce(Vec<std::path::PathBuf>)>,
    ) {
        let line = Line::new("pick_files").arg(&window).arg(config);
        self.inner.pick_files(window, config, done);
        line.emit();
    }

    fn notify(&mut self, notification: &NotificationConfig) {
        self.inner.notify(notification);
        Line::new("notify").arg(notification).emit();
    }

    fn window_command(&mut self, window: WindowId, command: &WindowCommand) {
        self.inner.window_command(window, command);
        Line::new("window_command").arg(&window).arg(command).emit();
    }

    fn window_state(&self, window: WindowId) -> WindowState {
        let state = self.inner.window_state(window);
        Line::new("window_state").arg(&window).answer(&state);
        state
    }

    fn set_shortcuts(&mut self, shortcuts: &[Shortcut]) {
        self.inner.set_shortcuts(shortcuts);
        Line::new("set_shortcuts").slice(shortcuts).emit();
    }

    fn set_cursor(&mut self, id: NodeId, cursor: Cursor) {
        self.inner.set_cursor(id, cursor);
        Line::new("set_cursor").arg(&id).arg(&cursor).emit();
    }

    fn set_tooltip(&mut self, id: NodeId, text: Option<&str>) {
        self.inner.set_tooltip(id, text);
        Line::new("set_tooltip")
            .arg(&id)
            .arg(&text.map(str::to_owned))
            .emit();
    }

    fn begin_window_drag(&mut self, window: WindowId) {
        self.inner.begin_window_drag(window);
        Line::new("begin_window_drag").arg(&window).emit();
    }

    fn quit(&mut self) {
        self.inner.quit();
        Line::new("quit").emit();
    }
}

/// The backend of a driven runtime. Methods with an answer take the next
/// recorded answer of that method from the script; without one they answer
/// like `testing::RecordingBackend` (monospace text of `character_width`,
/// lines 1.25 × the first run's size, nothing focused or prepared). The
/// completions of dialogs are never called: what they post arrives as
/// recorded inbox items.
pub struct ScriptedBackend {
    pub metrics: WindowMetrics,
    pub character_width: f32,
}

impl Default for ScriptedBackend {
    fn default() -> Self {
        Self {
            metrics: WindowMetrics::default(),
            character_width: 8.0,
        }
    }
}

impl Backend for ScriptedBackend {
    fn open_window(&mut self, window: WindowId, config: &WindowConfig) {
        if window == crate::backend::MAIN_WINDOW {
            self.metrics.size = config.size;
        }
    }
    fn close_window(&mut self, _window: WindowId) {}
    fn window_metrics(&self, _window: WindowId) -> WindowMetrics {
        recorded_answer("window_metrics").unwrap_or(self.metrics)
    }
    fn set_window_root(&mut self, _window: WindowId, _root: Option<NodeId>) {}
    fn set_window_overlays(&mut self, _window: WindowId, _overlays: &[NodeId]) {}
    fn create_view(&mut self, _id: NodeId, _class: ViewClass) {}
    fn destroy_view(&mut self, _id: NodeId) {}
    fn set_children(&mut self, _parent: NodeId, _children: &[NodeId]) {}
    fn set_frame(&mut self, _id: NodeId, _frame: Rect) {}
    fn set_decoration(&mut self, _id: NodeId, _decoration: &Decoration) {}
    fn set_layer(&mut self, _id: NodeId, _layer: &LayerState) {}
    fn set_text(&mut self, _id: NodeId, _text: Option<&TextContent>) {}
    fn set_focusable(&mut self, _id: NodeId, _focusable: bool) {}
    fn set_accessibility(
        &mut self,
        _id: NodeId,
        _accessibility: Option<&crate::accessibility::Accessibility>,
    ) {
    }
    fn focus(&mut self, _id: Option<NodeId>) {}
    fn set_input_config(&mut self, _id: NodeId, _config: &InputConfig) {}
    fn set_input_text(&mut self, _id: NodeId, _text: &str, _selection: Option<(u32, u32)>) {}
    fn set_input_selection(&mut self, _id: NodeId, _start: u32, _end: u32) {}
    fn load_image(&mut self, _key: ImageKey, _source: ImageSource, _max: Option<u32>) {}
    fn release_image(&mut self, _key: ImageKey) {}
    fn set_image(&mut self, _id: NodeId, _image: Option<&ImageContent>) {}
    fn text_index_at(&self, _id: NodeId, _point: Point) -> Option<u32> {
        recorded_answer("text_index_at").unwrap_or(None)
    }
    fn set_text_selection(&mut self, _id: NodeId, _range: Option<(u32, u32)>) {}
    fn begin_text_drag(&mut self, _window: WindowId, _source: NodeId, _text: &str) {}
    fn announce(&mut self, _message: &str, _assertive: bool) -> bool {
        recorded_answer("announce").unwrap_or(false)
    }
    fn print_document(
        &mut self,
        _window: WindowId,
        _document: crate::printing::Document,
        _complete: crate::printing::PrintCompletion,
    ) {
    }
    fn share(&mut self, _window: WindowId, _request: &ShareRequest) -> bool {
        recorded_answer("share").unwrap_or(false)
    }
    fn set_content_protection(&mut self, _enabled: bool) -> bool {
        recorded_answer("set_content_protection").unwrap_or(false)
    }
    fn screen_reader_active(&self) -> bool {
        recorded_answer("screen_reader_active").unwrap_or(false)
    }
    fn composites_backdrop_boxes(&self) -> BackdropBoxes {
        recorded_answer("composites_backdrop_boxes").unwrap_or_default()
    }
    fn set_media(&mut self, _id: NodeId, _state: &MediaState) {}
    fn media_position(&self, _id: NodeId) -> Option<(f64, f64)> {
        recorded_answer("media_position").unwrap_or(None)
    }
    fn set_web_view(&mut self, _id: NodeId, _state: &WebViewState) {}
    fn set_drawing(&mut self, _id: NodeId, _commands: &[DrawCommand]) {}
    fn set_scroll_content(&mut self, _id: NodeId, _size: Size) {}
    fn set_scroll_config(&mut self, _id: NodeId, _config: &ScrollConfig) {}
    fn scroll_to(&mut self, _id: NodeId, _offset: Point, _animated: bool) {}

    fn measure_text(&mut self, block: &TextBlock, max_width: f32) -> TextMetrics {
        if let Some(metrics) = recorded_answer("measure_text") {
            return metrics;
        }
        let characters: usize = block.runs.iter().map(|run| run.text.chars().count()).sum();
        let font_size = block.runs.first().map_or(14.0, |run| run.font.size);
        let line_height = if block.line_height > 0.0 {
            block.line_height
        } else {
            font_size * 1.25
        };
        let natural = characters as f32 * self.character_width;
        let (width, mut lines) = if max_width.is_finite() && natural > max_width && max_width > 0.0
        {
            (max_width, (natural / max_width).ceil() as u32)
        } else {
            (natural, 1)
        };
        if block.max_lines > 0 {
            lines = lines.min(block.max_lines);
        }
        TextMetrics {
            width,
            height: lines as f32 * line_height,
            first_baseline: font_size,
            line_count: lines,
        }
    }

    fn text_control_metrics(&mut self, _block: &TextBlock) -> Option<CharMetrics> {
        recorded_answer("text_control_metrics").unwrap_or(None)
    }

    fn request_frame(&mut self) {}
    fn schedule_wake(&mut self, _delay_ms: u32) {}
    fn clipboard_set_text(&mut self, _text: &str) {}
    fn clipboard_text(&mut self, _done: Box<dyn FnOnce(Option<String>)>) {}
    fn show_alert(
        &mut self,
        _window: WindowId,
        _alert: &AlertConfig,
        _done: Box<dyn FnOnce(Option<usize>)>,
    ) {
    }
    fn set_appearance(&mut self, _dark: Option<bool>) {}
    fn set_menu_bar(&mut self, _menu: &[MenuNode]) {}
    fn popup_menu(
        &mut self,
        _window: WindowId,
        _position: Point,
        _menu: &[MenuNode],
        _done: Box<dyn FnOnce(Option<String>)>,
    ) {
    }
    fn set_tray(&mut self, _tray: Option<&TrayConfig>) {}
    fn pick_files(
        &mut self,
        _window: WindowId,
        _config: &FileDialogConfig,
        _done: Box<dyn FnOnce(Vec<std::path::PathBuf>)>,
    ) {
    }
    fn notify(&mut self, _notification: &NotificationConfig) {}
    fn window_command(&mut self, _window: WindowId, _command: &WindowCommand) {}
    fn window_state(&self, _window: WindowId) -> WindowState {
        recorded_answer("window_state").unwrap_or_default()
    }
    fn set_shortcuts(&mut self, _shortcuts: &[Shortcut]) {}
    fn set_cursor(&mut self, _id: NodeId, _cursor: Cursor) {}
    fn set_tooltip(&mut self, _id: NodeId, _text: Option<&str>) {}
    fn begin_window_drag(&mut self, _window: WindowId) {}
    fn quit(&mut self) {}
}
