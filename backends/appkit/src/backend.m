/* backend.rs: the AppKit implementation of the Backend trait (the vtable of
 * pam_desktop_backend.h) and the application's run loop. Each vtable entry
 * is the Rust method of the same name with an `appkit_` prefix (several
 * names are also module functions: window_state, set_appearance…). */
#import "accessibility.h"
#import "backdrop.h"
#import "capture.h"
#import "fonts.h"
#import "image.h"
#import "input.h"
#import "media.h"
#import "printing.h"
#import "scroll.h"
#import "shell.h"
#import "text.h"
#import "values.h"
#import "view.h"
#import "webview.h"
#import "window.h"

@interface PABViewEntry : NSObject {
  @public
    /* The node's view, its shadows and its clip. */
    PABNodeView *node;
    /* The viewport of a scroll view; children live in its document. */
    PABScrollHost *scroll;
    /* The native text control of input classes. */
    PABInputHost *input;
    /* The player of a media view. */
    PABMediaHost *media;
    /* The page of a web view. */
    PABWebHost *web;
    /* What assistive technology was told, when it is more than the defaults
       (owned, accessibility_free). */
    pam_desktop_accessibility *accessibility;
    /* The text the view shows, its accessible name unless a label was given. */
    NSString *plain_text;
    PABApplied *applied;
}
@end

@implementation PABViewEntry
- (void)dealloc { accessibility_free(accessibility); }

/* Native views of the node itself, below its children. */
- (void)nativeViews:(NSMutableArray<NSView *> *)into
{
    if (scroll)
        [into addObject:[scroll view]];
    if (input)
        [into addObject:[input view]];
    NSView *player = [media view];
    if (player)
        [into addObject:player];
    NSView *page = [web view];
    if (page)
        [into addObject:page];
}

- (void)applyAccessibility
{
    NSView *control = input ? [input focusTarget] : nil;
    accessibility_apply(node.view, control, node.view.nodeId, accessibility, plain_text, applied);
}
@end

@interface PABWindowEntry : NSObject {
  @public
    PABWindow *window;
    /* Kept alive: a window references its delegate weakly. */
    PABWindowDelegate *delegate;
    /* The content view: parent of the root node and the overlays. */
    PABHostView *host;
    bool presented;
    bool has_root;
    pam_desktop_node_id root;
    NSArray<NSNumber *> *overlays;
    /* The window this one belongs to, and whether it blocks it. */
    bool has_parent;
    pam_desktop_window_id parent;
    bool modal;
}
@end

@implementation PABWindowEntry
@end

@interface PABBackend : NSObject {
  @public
    /* Node id + 1 (a plain integer key, no boxing) to its PABViewEntry,
       retained. */
    CFMutableDictionaryRef views;
    NSMutableDictionary<NSNumber *, PABWindowEntry *> *windows;
    PABFrameClock *frames;
    PABWakeTimer *wake;
    PABShell *shell;
    /* The appearance the application forces, if any (PAM_DESKTOP_UNSET). */
    int8_t forced_dark;
    /* Windows are kept out of screenshots and recordings. */
    bool content_protected;
    /* Watches the display options of the system (reduce motion). */
    id display_options;
}
@end

static void release_services(PABBackend *self);

@implementation PABBackend
- (instancetype)init
{
    if ((self = [super init])) {
        shell = [PABShell new];
        [shell setMenuBar:(pam_desktop_menu){NULL, 0}];
        display_options = watch_display_options();
        image_store_install();
        frames = [PABFrameClock new];
        wake = [PABWakeTimer new];
        views = CFDictionaryCreateMutable(NULL, 0, NULL, &kCFTypeDictionaryValueCallBacks);
        windows = [NSMutableDictionary new];
        forced_dark = PAM_DESKTOP_UNSET;
    }
    return self;
}

- (void)dealloc
{
    release_services(self);
    CFRelease(views);
}
@end

#define BACKEND(pointer) ((__bridge PABBackend *)(pointer))

#define VIEW_KEY(id) ((const void *)(uintptr_t)((id) + 1))

static PABViewEntry *_Nullable view_in(CFDictionaryRef views, pam_desktop_node_id id)
{
    return (__bridge PABViewEntry *)CFDictionaryGetValue(views, VIEW_KEY(id));
}

static PABViewEntry *_Nullable view_entry(PABBackend *self, pam_desktop_node_id id) { return view_in(self->views, id); }

static PABWindowEntry *_Nullable window_entry(PABBackend *self, pam_desktop_window_id id)
{
    return self->windows[@(id)];
}

/* Nil-safe accessors: an ivar of a nil entry would be a NULL access. */
static NSWindow *_Nullable native_window(PABBackend *self, pam_desktop_window_id window)
{
    PABWindowEntry *entry = window_entry(self, window);
    return entry ? entry->window : nil;
}

static PABPamView *_Nullable pam_view(PABBackend *self, pam_desktop_node_id id)
{
    PABViewEntry *entry = view_entry(self, id);
    return entry ? entry->node.view : nil;
}

static PABScrollHost *_Nullable scroll_host(PABBackend *self, pam_desktop_node_id id)
{
    PABViewEntry *entry = view_entry(self, id);
    return entry ? entry->scroll : nil;
}

/* The window host holds the root view and, above it, the overlays. */
static void arrange_window(PABWindowEntry *entry, CFDictionaryRef views)
{
    NSMutableArray<NSView *> *wanted = [NSMutableArray new];
    NSMutableArray<NSNumber *> *ids = [NSMutableArray new];
    if (entry->has_root && ![entry->overlays containsObject:@(entry->root)])
        [ids addObject:@(entry->root)];
    if (entry->overlays)
        [ids addObjectsFromArray:entry->overlays];
    for (NSNumber *id in ids) {
        PABViewEntry *view = view_in(views, id.unsignedLongLongValue);
        if (view)
            [view->node stack:wanted];
    }
    arrange(entry->host, wanted);
}

/* Shows a window for the first time: on its own, attached to its parent, or
   as a sheet that blocks it. */
static void present(PABBackend *self, pam_desktop_window_id window)
{
    PABWindowEntry *entry = window_entry(self, window);
    if (!entry)
        return;
    PABWindow *parent = entry->has_parent ? (PABWindow *)native_window(self, entry->parent) : nil;
    if (parent && entry->modal) {
        [parent beginSheet:entry->window completionHandler:nil];
    } else if (parent) {
        [parent addChildWindow:entry->window ordered:NSWindowAbove];
        [entry->window makeKeyAndOrderFront:nil];
    } else {
        [entry->window makeKeyAndOrderFront:nil];
        [NSApp activateIgnoringOtherApps:YES];
    }
}

/* Stops what would outlive the windows: the pending wake-up, the status
   item, the shortcut monitor and the decoding threads. */
static void release_services(PABBackend *self)
{
    [self->wake cancel];
    if (self->display_options) {
        unwatch_display_options(self->display_options);
        self->display_options = nil;
    }
    [self->shell shutdown];
    image_store_uninstall();
}

/* Where the children of a node go, and the node's own native views that
   stay below them. */
static NSView *_Nullable container(PABBackend *self, pam_desktop_node_id id, bool has_children,
                                   NSMutableArray<NSView *> *native)
{
    PABViewEntry *entry = view_entry(self, id);
    if (!entry)
        return nil;
    if (entry->scroll)
        return entry->scroll.document;
    NSView *view = has_children ? [entry->node contentParent] : [entry->node contentView];
    [entry nativeViews:native];
    return view;
}

static void appkit_request_frame(void *backend);

static void appkit_set_asset_root(void *backend, pam_desktop_str root)
{
    char *path = strndup(root.ptr ? root.ptr : "", root.len);
    fonts_set_root(path);
    free(path);
}

static void appkit_open_window(void *backend, pam_desktop_window_id window, const pam_desktop_window_config *config)
{
    PABBackend *self = BACKEND(backend);
    PABWindowEntry *existing = window_entry(self, window);
    if (existing) {
        existing->window.title = ns_string(config->title);
        pam_desktop_window_command resizable = {.kind = PAM_DESKTOP_WINDOW_SET_RESIZABLE, .flag = config->resizable};
        window_command(existing->window, &resizable);
        float scale;
        pam_desktop_size size = content_metrics(existing->window, &scale);
        if (window != PAM_DESKTOP_MAIN_WINDOW && (size.width != config->size.width || size.height != config->size.height))
            [existing->window setContentSize:cg_size(config->size)];
        return;
    }
    NSWindowStyleMask style = NSWindowStyleMaskTitled | NSWindowStyleMaskClosable | NSWindowStyleMaskMiniaturizable;
    if (config->resizable)
        style |= NSWindowStyleMaskResizable;
    if (!config->decorated)
        style |= NSWindowStyleMaskFullSizeContentView;
    NSRect content = {CGPointZero, cg_size(config->size)};
    PABWindow *native = [[PABWindow alloc] initWithId:window content:content style:style];
    native.title = ns_string(config->title);
    if (!config->decorated) {
        native.titlebarAppearsTransparent = YES;
        native.titleVisibility = NSWindowTitleHidden;
        for (NSWindowButton button = NSWindowCloseButton; button <= NSWindowZoomButton; button++)
            [native standardWindowButton:button].hidden = YES;
    }
    if (config->has_min_size)
        native.contentMinSize = cg_size(config->min_size);
    if (self->content_protected)
        native.sharingType = NSWindowSharingNone;
    native.tabbingMode = NSWindowTabbingModeDisallowed;
    native.autorecalculatesKeyViewLoop = YES;
    PABHostView *host = [[PABHostView alloc] initWithWindowId:window];
    native.contentView = host;
    [native center];
    PABWindowDelegate *delegate = [[PABWindowDelegate alloc] initWithId:window window:native];
    native.delegate = delegate;
    PABWindowEntry *entry = [PABWindowEntry new];
    entry->window = native;
    entry->delegate = delegate;
    entry->host = host;
    entry->overlays = @[];
    entry->has_parent = config->has_parent && config->parent != window;
    entry->parent = config->parent;
    entry->modal = config->modal;
    self->windows[@(window)] = entry;
}

static void appkit_close_window(void *backend, pam_desktop_window_id window)
{
    PABBackend *self = BACKEND(backend);
    PABWindowEntry *entry = window_entry(self, window);
    if (!entry)
        return;
    [self->windows removeObjectForKey:@(window)];
    PABWindowEntry *parent = entry->has_parent ? window_entry(self, entry->parent) : nil;
    if (parent) {
        if (entry->presented && entry->modal)
            [parent->window endSheet:entry->window];
        else if (entry->presented)
            [parent->window removeChildWindow:entry->window];
    }
    bool pending = [self->frames isRequested];
    [self->frames reset];
    [entry->window makeFirstResponder:nil];
    entry->window.delegate = nil;
    [entry->window close];
    events_defer(^{
      (void)entry;
    });
    if (pending)
        appkit_request_frame(backend);
}

static void appkit_window_metrics(void *backend, pam_desktop_window_id window, pam_desktop_window_metrics *out)
{
    PABBackend *self = BACKEND(backend);
    PABWindowEntry *entry = window_entry(self, window);
    *out = (pam_desktop_window_metrics){0};
    if (!entry)
        return;
    float scale;
    pam_desktop_size size = content_metrics(entry->window, &scale);
    float refresh_rate = 60.0f;
    NSScreen *screen = entry->window.screen;
    if (screen && [screen respondsToSelector:@selector(maximumFramesPerSecond)]) {
        float rate = (float)screen.maximumFramesPerSecond;
        if (rate > 1.0f)
            refresh_rate = rate;
    }
    out->size = size;
    out->scale = scale;
    out->font_scale = 1.0f;
    out->dark = system_is_dark(self->forced_dark != PAM_DESKTOP_UNSET);
    out->refresh_rate = refresh_rate;
    out->reduced_motion = reduced_motion();
}

static void appkit_set_window_root(void *backend, pam_desktop_window_id window, bool has_root, pam_desktop_node_id root)
{
    PABBackend *self = BACKEND(backend);
    PABWindowEntry *entry = window_entry(self, window);
    if (!entry)
        return;
    entry->has_root = has_root;
    entry->root = root;
    arrange_window(entry, self->views);
    if (has_root && !entry->presented) {
        entry->presented = true;
        present(self, window);
    }
}

static void appkit_set_window_overlays(void *backend, pam_desktop_window_id window,
                                       const pam_desktop_node_id *overlays, size_t count)
{
    PABBackend *self = BACKEND(backend);
    PABWindowEntry *entry = window_entry(self, window);
    if (!entry)
        return;
    NSMutableArray<NSNumber *> *list = [NSMutableArray arrayWithCapacity:count];
    for (size_t i = 0; i < count; i++)
        [list addObject:@(overlays[i])];
    entry->overlays = list;
    arrange_window(entry, self->views);
    if (count && !entry->presented) {
        entry->presented = true;
        present(self, window);
    }
}

static void appkit_create_view(void *backend, pam_desktop_node_id id, pam_desktop_view_class view_class)
{
    PABBackend *self = BACKEND(backend);
    PABViewEntry *entry = [PABViewEntry new];
    entry->node = [[PABNodeView alloc] initWithId:id];
    NSView *parent = [entry->node contentView];
    if (view_class == PAM_DESKTOP_VIEW_SCROLL)
        entry->scroll = [[PABScrollHost alloc] initWithId:id parent:parent];
    if (view_class == PAM_DESKTOP_VIEW_INPUT || view_class == PAM_DESKTOP_VIEW_TEXT_AREA)
        entry->input = [[PABInputHost alloc] initWithId:id
                                              multiline:view_class == PAM_DESKTOP_VIEW_TEXT_AREA
                                              container:entry->node.view
                                                 parent:parent];
    if (view_class == PAM_DESKTOP_VIEW_MEDIA)
        entry->media = [[PABMediaHost alloc] initWithId:id];
    if (view_class == PAM_DESKTOP_VIEW_WEB_VIEW)
        entry->web = [[PABWebHost alloc] initWithId:id];
    entry->applied = [PABApplied new];
    CFDictionarySetValue(self->views, VIEW_KEY(id), (__bridge const void *)entry);
}

static void appkit_destroy_view(void *backend, pam_desktop_node_id id)
{
    PABBackend *self = BACKEND(backend);
    backdrop_invalidate();
    PABViewEntry *entry = view_entry(self, id);
    if (!entry)
        return;
    CFDictionaryRemoveValue(self->views, VIEW_KEY(id));
    [entry->input destroy];
    [entry->media destroy];
    [entry->web destroy];
    [entry->scroll destroy];
    [entry->node detach];
    events_defer(^{
      (void)entry;
    });
}

static void appkit_set_children(void *backend, pam_desktop_node_id parent, const pam_desktop_node_id *children,
                                size_t count)
{
    PABBackend *self = BACKEND(backend);
    backdrop_invalidate();
    NSMutableArray<NSView *> *wanted = [NSMutableArray new];
    NSView *into = container(self, parent, count > 0, wanted);
    if (!into)
        return;
    for (size_t i = 0; i < count; i++) {
        PABViewEntry *entry = view_entry(self, children[i]);
        if (entry)
            [entry->node stack:wanted];
    }
    arrange(into, wanted);
}

static void appkit_set_frame(void *backend, pam_desktop_node_id id, pam_desktop_rect frame)
{
    PABBackend *self = BACKEND(backend);
    backdrop_invalidate();
    PABViewEntry *entry = view_entry(self, id);
    if (!entry)
        return;
    pam_desktop_rect old = [entry->node frame];
    bool resized = old.width != frame.width || old.height != frame.height;
    [entry->node setFrame:frame];
    if (!resized)
        return;
    pam_desktop_size size = {frame.width, frame.height};
    [entry->scroll setViewport:size];
    [entry->input layout:size];
    [entry->media layout:size];
    [entry->web layout:size];
}

static void appkit_set_decoration(void *backend, pam_desktop_node_id id, const pam_desktop_decoration *decoration)
{
    backdrop_invalidate();
    PABViewEntry *entry = view_entry(BACKEND(backend), id);
    if (entry)
        [entry->node setDecoration:decoration];
}

static void appkit_set_layer(void *backend, pam_desktop_node_id id, const pam_desktop_layer_state *layer)
{
    backdrop_invalidate();
    PABViewEntry *entry = view_entry(BACKEND(backend), id);
    if (entry)
        [entry->node setLayer:layer];
}

static void appkit_set_text(void *backend, pam_desktop_node_id id, const pam_desktop_text_content *text)
{
    backdrop_invalidate();
    PABViewEntry *entry = view_entry(BACKEND(backend), id);
    if (!entry)
        return;
    [entry->node.view setText:text];
    entry->plain_text = nil;
    if (text) {
        size_t len = 0;
        char *plain = text_block_plain_text(&text->block, &len);
        entry->plain_text = ns_string((pam_desktop_str){plain, len});
        free(plain);
    }
    [entry applyAccessibility];
}

static void appkit_set_text_geometry(void *backend, pam_desktop_node_id id, pam_desktop_text_geometry geometry)
{
    [pam_view(BACKEND(backend), id) setTextGeometry:geometry];
}

static void appkit_set_focusable(void *backend, pam_desktop_node_id id, bool focusable)
{
    [pam_view(BACKEND(backend), id) setFocusable:focusable];
}

static void appkit_set_key_capture(void *backend, pam_desktop_node_id id, pam_desktop_str keys)
{
    [pam_view(BACKEND(backend), id) setKeyCapture:keys];
}

/* The trait's default: AppKit text input needs no switch. */
static void appkit_set_text_input(void *backend, pam_desktop_node_id id, bool enabled) {}

static void appkit_set_pointer_events(void *backend, pam_desktop_node_id id, bool target_self, bool target_children)
{
    [pam_view(BACKEND(backend), id) setPointerEventsSelf:target_self children:target_children];
}

static void appkit_set_accessibility(void *backend, pam_desktop_node_id id,
                                     const pam_desktop_accessibility *accessibility)
{
    PABViewEntry *entry = view_entry(BACKEND(backend), id);
    if (!entry)
        return;
    accessibility_free(entry->accessibility);
    entry->accessibility = accessibility ? accessibility_dup(accessibility) : NULL;
    [entry applyAccessibility];
}

static void appkit_focus(void *backend, bool has_id, pam_desktop_node_id id)
{
    PABBackend *self = BACKEND(backend);
    PABViewEntry *entry = has_id ? view_entry(self, id) : nil;
    if (entry) {
        if (entry->input) {
            [entry->input focus];
        } else {
            NSWindow *window = entry->node.view.window;
            [window makeFirstResponder:entry->node.view];
        }
        return;
    }
    for (PABWindowEntry *window in self->windows.allValues)
        [window->window makeFirstResponder:nil];
}

static void appkit_set_input_config(void *backend, pam_desktop_node_id id, const pam_desktop_input_config *config)
{
    PABViewEntry *entry = view_entry(BACKEND(backend), id);
    if (!entry)
        return;
    NSView *parent = [entry->node contentParent];
    [entry->input configure:config container:entry->node.view parent:parent];
}

static void appkit_set_input_text(void *backend, pam_desktop_node_id id, pam_desktop_str text, bool has_selection,
                                  uint32_t selection_start, uint32_t selection_end)
{
    backdrop_invalidate();
    PABViewEntry *entry = view_entry(BACKEND(backend), id);
    uint32_t selection[2] = {selection_start, selection_end};
    if (entry)
        [entry->input setText:text selection:has_selection ? selection : NULL];
}

static void appkit_set_input_selection(void *backend, pam_desktop_node_id id, uint32_t start, uint32_t end)
{
    PABViewEntry *entry = view_entry(BACKEND(backend), id);
    if (entry)
        [entry->input setSelectionStart:start end:end];
}

static void appkit_load_image(void *backend, pam_desktop_image_key key, const pam_desktop_image_source *source,
                              bool has_max_dimension, uint32_t max_dimension)
{
    image_store_load(key, source, has_max_dimension, max_dimension);
}

static void appkit_release_image(void *backend, pam_desktop_image_key key) { image_store_release(key); }

static void appkit_set_image(void *backend, pam_desktop_node_id id, const pam_desktop_image_content *image)
{
    backdrop_invalidate();
    PABViewEntry *entry = view_entry(BACKEND(backend), id);
    if (!entry)
        return;
    CGImageRef decoded = image ? image_store_get(image->key) : NULL;
    if (decoded)
        [entry->node.view setImage:image image:decoded];
    else
        [entry->node.view setImage:NULL image:NULL];
}

static bool appkit_text_index_at(void *backend, pam_desktop_node_id id, pam_desktop_point point, uint32_t *out)
{
    PABViewEntry *entry = view_entry(BACKEND(backend), id);
    return entry && [entry->node.view textIndexAt:point index:out];
}

static void appkit_set_text_selection(void *backend, pam_desktop_node_id id, bool has_range, uint32_t start,
                                      uint32_t end)
{
    uint32_t range[2] = {start, end};
    [pam_view(BACKEND(backend), id) setTextSelection:has_range ? range : NULL];
}

static void appkit_begin_text_drag(void *backend, pam_desktop_window_id window, pam_desktop_node_id source,
                                   pam_desktop_str text)
{
    PABBackend *self = BACKEND(backend);
    pam_desktop_backend_event failed = {.kind = PAM_DESKTOP_EVENT_DRAG_FINISHED};
    failed.u.drag_finished.source = source;
    failed.u.drag_finished.dropped = false;
    PABWindowEntry *entry = window_entry(self, window);
    PABViewEntry *node = view_entry(self, source);
    if (!entry || !node || (NSEvent.pressedMouseButtons & 1) == 0) {
        events_push(&failed);
        return;
    }
    NSEvent *event = NSApp.currentEvent;
    if (event && event.type != NSEventTypeLeftMouseDown && event.type != NSEventTypeLeftMouseDragged)
        event = nil;
    if (!event)
        event = [entry->window pressEvent];
    if (!event) {
        events_push(&failed);
        return;
    }
    PABPamView *view = node->node.view;
    NSRect bounds = view.bounds;
    NSDraggingItem *item = [[NSDraggingItem alloc] initWithPasteboardWriter:ns_string(text)];
    NSImage *snapshot = nil;
    NSBitmapImageRep *bitmap = [view bitmapImageRepForCachingDisplayInRect:bounds];
    if (bitmap) {
        [view cacheDisplayInRect:bounds toBitmapImageRep:bitmap];
        snapshot = [[NSImage alloc] initWithSize:bounds.size];
        [snapshot addRepresentation:bitmap];
    }
    NSRect frame = [entry->host convertRect:bounds fromView:view];
    [item setDraggingFrame:frame contents:snapshot];
    [entry->host setDragSource:source];
    [entry->host beginDraggingSessionWithItems:@[ item ] event:event source:entry->host];
}

static bool appkit_announce(void *backend, pam_desktop_str message, bool assertive)
{
    PABBackend *self = BACKEND(backend);
    PABWindowEntry *found = nil;
    for (PABWindowEntry *entry in self->windows.allValues)
        if (entry->window.isKeyWindow) {
            found = entry;
            break;
        }
    if (!found)
        found = window_entry(self, PAM_DESKTOP_MAIN_WINDOW);
    if (!found)
        return false;
    announce_in(found->window, ns_string(message), assertive);
    return screen_reader_active();
}

static void appkit_print_document(void *backend, pam_desktop_window_id window,
                                  const pam_desktop_print_document *document, pam_desktop_print_done done,
                                  void *context)
{
    printing_print(document, done, context);
}

static bool appkit_share(void *backend, pam_desktop_window_id window, const pam_desktop_share_request *request)
{
    PABBackend *self = BACKEND(backend);
    PABWindowEntry *entry = window_entry(self, window) ?: window_entry(self, PAM_DESKTOP_MAIN_WINDOW);
    return entry && shell_share(entry->host, request);
}

static bool appkit_set_content_protection(void *backend, bool enabled)
{
    PABBackend *self = BACKEND(backend);
    self->content_protected = enabled;
    for (PABWindowEntry *entry in self->windows.allValues)
        entry->window.sharingType = enabled ? NSWindowSharingNone : NSWindowSharingReadOnly;
    return true;
}

static bool appkit_screen_reader_active(void *backend) { return screen_reader_active(); }

static pam_desktop_backdrop_boxes appkit_composites_backdrop_boxes(void *backend)
{
    return gpu_filters_available() ? PAM_DESKTOP_BACKDROP_BOXES_NONE : PAM_DESKTOP_BACKDROP_BOXES_ALL;
}

static void appkit_set_media(void *backend, pam_desktop_node_id id, const pam_desktop_media_state *state)
{
    PABViewEntry *entry = view_entry(BACKEND(backend), id);
    if (!entry)
        return;
    NSView *parent = [entry->node contentParent];
    [entry->media apply:state parent:parent];
}

static bool appkit_media_position(void *backend, pam_desktop_node_id id, double *position, double *duration)
{
    PABViewEntry *entry = view_entry(BACKEND(backend), id);
    return entry && entry->media && [entry->media position:position duration:duration];
}

static void appkit_set_web_view(void *backend, pam_desktop_node_id id, const pam_desktop_web_view_state *state)
{
    PABViewEntry *entry = view_entry(BACKEND(backend), id);
    if (!entry)
        return;
    NSView *parent = [entry->node contentParent];
    [entry->web apply:state parent:parent];
}

static void appkit_set_drawing(void *backend, pam_desktop_node_id id, const pam_desktop_draw_command *commands,
                               size_t count)
{
    backdrop_invalidate();
    [pam_view(BACKEND(backend), id) setDrawing:commands count:count];
}

static void appkit_set_scroll_content(void *backend, pam_desktop_node_id id, pam_desktop_size size)
{
    backdrop_invalidate();
    [scroll_host(BACKEND(backend), id) setContent:size];
}

static void appkit_set_scroll_config(void *backend, pam_desktop_node_id id, const pam_desktop_scroll_config *config)
{
    [scroll_host(BACKEND(backend), id) configure:config];
}

static void appkit_scroll_to(void *backend, pam_desktop_node_id id, pam_desktop_point offset, bool animated)
{
    backdrop_invalidate();
    [scroll_host(BACKEND(backend), id) scrollTo:offset animated:animated];
}

static void appkit_measure_text(void *backend, const pam_desktop_text_block *block, float max_width,
                                pam_desktop_text_metrics *out)
{
    *out = text_measure(block, max_width);
}

static bool appkit_text_control_metrics(void *backend, const pam_desktop_text_block *block,
                                        pam_desktop_char_metrics *out)
{
    return text_control_metrics(block, out);
}

static void appkit_request_frame(void *backend)
{
    PABBackend *self = BACKEND(backend);
    PABWindowEntry *entry = window_entry(self, PAM_DESKTOP_MAIN_WINDOW) ?: self->windows.allValues.firstObject;
    [self->frames request:entry ? entry->host : nil];
}

static void appkit_schedule_wake(void *backend, uint32_t delay_ms) { [BACKEND(backend)->wake schedule:delay_ms]; }

static void appkit_clipboard_set_text(void *backend, pam_desktop_str text)
{
    [BACKEND(backend)->shell clipboardSetText:text];
}

static void appkit_clipboard_text(void *backend, pam_desktop_clipboard_done done, void *context)
{
    [BACKEND(backend)->shell clipboardText:done context:context];
}

static NSWindow *_Nullable visible_window(PABBackend *self, pam_desktop_window_id window)
{
    NSWindow *native = native_window(self, window);
    return native.isVisible ? native : nil;
}

static void appkit_show_alert(void *backend, pam_desktop_window_id window, const pam_desktop_alert_config *alert,
                              pam_desktop_alert_done done, void *context)
{
    PABBackend *self = BACKEND(backend);
    [self->shell showAlert:visible_window(self, window) config:alert done:done context:context];
}

static void appkit_set_appearance(void *backend, int8_t dark)
{
    PABBackend *self = BACKEND(backend);
    self->forced_dark = dark;
    EVENTS.appearance_forced = dark != PAM_DESKTOP_UNSET;
    set_appearance(dark);
}

static void appkit_set_menu_bar(void *backend, pam_desktop_menu menu) { [BACKEND(backend)->shell setMenuBar:menu]; }

static void appkit_popup_menu(void *backend, pam_desktop_window_id window, pam_desktop_point position,
                              pam_desktop_menu menu, pam_desktop_menu_done done, void *context)
{
    PABBackend *self = BACKEND(backend);
    PABWindowEntry *entry = window_entry(self, window);
    if (entry && menu.count) {
        [self->shell popupMenu:entry->host position:position menu:menu done:done context:context];
        return;
    }
    events_defer(^{
      done(context, NULL);
    });
}

static void appkit_set_tray(void *backend, const pam_desktop_tray_config *tray) { [BACKEND(backend)->shell setTray:tray]; }

static void appkit_pick_files(void *backend, pam_desktop_window_id window, const pam_desktop_file_dialog_config *config,
                              pam_desktop_files_done done, void *context)
{
    PABBackend *self = BACKEND(backend);
    [self->shell pickFiles:visible_window(self, window) config:config done:done context:context];
}

static void appkit_notify(void *backend, const pam_desktop_notification_config *notification)
{
    [BACKEND(backend)->shell notify:notification];
}

static void appkit_window_command(void *backend, pam_desktop_window_id window, const pam_desktop_window_command *command)
{
    PABWindowEntry *entry = window_entry(BACKEND(backend), window);
    if (entry)
        window_command(entry->window, command);
}

static void appkit_window_state(void *backend, pam_desktop_window_id window, pam_desktop_window_state *out)
{
    PABWindowEntry *entry = window_entry(BACKEND(backend), window);
    *out = entry ? window_state(entry->window) : (pam_desktop_window_state){0};
}

static void appkit_set_shortcuts(void *backend, const pam_desktop_shortcut *shortcuts, size_t count)
{
    [BACKEND(backend)->shell setShortcuts:shortcuts count:count];
}

static void appkit_set_cursor(void *backend, pam_desktop_node_id id, pam_desktop_cursor cursor)
{
    [pam_view(BACKEND(backend), id) setCursor:cursor];
}

static void appkit_set_tooltip(void *backend, pam_desktop_node_id id, const pam_desktop_str *text)
{
    PABViewEntry *entry = view_entry(BACKEND(backend), id);
    if (entry)
        entry->node.view.toolTip = text ? ns_string(*text) : nil;
}

static void appkit_begin_window_drag(void *backend, pam_desktop_window_id window)
{
    [(PABWindow *)native_window(BACKEND(backend), window) beginDrag];
}

static void appkit_quit(void *backend)
{
    PABBackend *self = BACKEND(backend);
    for (NSNumber *window in self->windows.allKeys)
        appkit_close_window(backend, (pam_desktop_window_id)window.unsignedLongLongValue);
    release_services(self);
    [NSApp stop:nil];
    NSEvent *wake = [NSEvent otherEventWithType:NSEventTypeApplicationDefined
                                       location:NSZeroPoint
                                  modifierFlags:0
                                      timestamp:0
                                   windowNumber:0
                                        context:nil
                                        subtype:0
                                          data1:0
                                          data2:0];
    if (wake)
        [NSApp postEvent:wake atStart:YES];
}

const pam_desktop_backend_vtable PAM_DESKTOP_APPKIT_VTABLE = {
    PAM_DESKTOP_BACKEND_ABI_VERSION,
    sizeof(pam_desktop_backend_vtable),
    appkit_set_asset_root,
    appkit_open_window,
    appkit_close_window,
    appkit_window_metrics,
    appkit_set_window_root,
    appkit_set_window_overlays,
    appkit_create_view,
    appkit_destroy_view,
    appkit_set_children,
    appkit_set_frame,
    appkit_set_decoration,
    appkit_set_layer,
    appkit_set_text,
    appkit_set_text_geometry,
    appkit_set_focusable,
    appkit_set_key_capture,
    appkit_set_text_input,
    appkit_set_pointer_events,
    appkit_set_accessibility,
    appkit_focus,
    appkit_set_input_config,
    appkit_set_input_text,
    appkit_set_input_selection,
    appkit_load_image,
    appkit_release_image,
    appkit_set_image,
    appkit_text_index_at,
    appkit_set_text_selection,
    appkit_begin_text_drag,
    appkit_announce,
    appkit_print_document,
    appkit_share,
    appkit_set_content_protection,
    appkit_screen_reader_active,
    appkit_composites_backdrop_boxes,
    appkit_set_media,
    appkit_media_position,
    appkit_set_web_view,
    appkit_set_drawing,
    appkit_set_scroll_content,
    appkit_set_scroll_config,
    appkit_scroll_to,
    appkit_measure_text,
    appkit_text_control_metrics,
    appkit_request_frame,
    appkit_schedule_wake,
    appkit_clipboard_set_text,
    appkit_clipboard_text,
    appkit_show_alert,
    appkit_set_appearance,
    appkit_set_menu_bar,
    appkit_popup_menu,
    appkit_set_tray,
    appkit_pick_files,
    appkit_notify,
    appkit_window_command,
    appkit_window_state,
    appkit_set_shortcuts,
    appkit_set_cursor,
    appkit_set_tooltip,
    appkit_begin_window_drag,
    appkit_quit,
};

void *pam_desktop_appkit_new(void) { return (__bridge_retained void *)[PABBackend new]; }

void pam_desktop_appkit_free(void *backend)
{
    if (backend)
        (void)(__bridge_transfer PABBackend *)backend;
}

@interface PABApplicationDelegate : NSObject <NSApplicationDelegate>
@end

@implementation PABApplicationDelegate
- (BOOL)applicationSupportsSecureRestorableState:(NSApplication *)application { return YES; }

/* Quit (menu, Dock, Cmd-Q) asks the application like closing its main
   window does; the core quits through `quit`. */
- (NSApplicationTerminateReply)applicationShouldTerminate:(NSApplication *)sender
{
    push_window_event(PAM_DESKTOP_EVENT_WINDOW_CLOSE_REQUESTED, PAM_DESKTOP_MAIN_WINDOW);
    return NSTerminateCancel;
}

/* The core decides when the application ends. */
- (BOOL)applicationShouldTerminateAfterLastWindowClosed:(NSApplication *)sender { return NO; }

/* A click on the Dock icon brings back a main window that was hidden. */
- (BOOL)applicationShouldHandleReopen:(NSApplication *)sender hasVisibleWindows:(BOOL)visible
{
    if (!visible)
        for (NSWindow *window in sender.windows)
            if ([window isKindOfClass:PABWindow.class] && [(PABWindow *)window windowId] == PAM_DESKTOP_MAIN_WINDOW) {
                [window makeKeyAndOrderFront:nil];
                break;
            }
    return YES;
}

/* A registered URL scheme was activated, at launch or later. */
- (void)application:(NSApplication *)application openURLs:(NSArray<NSURL *> *)urls
{
    for (NSURL *url in urls) {
        NSString *text = url.absoluteString;
        if (!text)
            continue;
        pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_OPEN_URL};
        event.u.open_url.url = pab_str(text);
        events_push(&event);
    }
}
@end

static void wake_main(void *context) { main_thread_wake(); }

int pam_desktop_appkit_run(const char *application_id, pam_desktop_runtime_config *config)
{
    (void)application_id;
    if (!NSThread.isMainThread) {
        fprintf(stderr, "pam-desktop: the user interface must run on the main thread\n");
        return 1;
    }
    @autoreleasepool {
        NSApplication *application = NSApplication.sharedApplication;
        application.activationPolicy = NSApplicationActivationPolicyRegular;
        pam_desktop_event_queue *queue = pam_desktop_event_queue_new();
        events_install(queue);
        PABApplicationDelegate *delegate = [PABApplicationDelegate new];
        application.delegate = delegate;
        void *backend = pam_desktop_appkit_new();
        char error[512] = {0};
        pam_desktop_runtime *runtime =
            pam_desktop_runtime_start((pam_desktop_backend){&PAM_DESKTOP_APPKIT_VTABLE, backend}, queue, config,
                                      wake_main, NULL, error, sizeof error);
        if (!runtime) {
            fprintf(stderr, "pam-desktop: could not start the PHP worker: %s\n", error);
            pam_desktop_appkit_free(backend);
            events_uninstall();
            pam_desktop_event_queue_free(queue);
            return 1;
        }
        events_set_ready(true);
        pam_desktop_pump();
        capture_schedule();

        [application run];

        events_set_ready(false);
        pam_desktop_runtime_free(runtime);
        /* The process ends right after: the backend and its views are left
           to it, as in the Rust host. Releasing them took every view out of
           its window one by one (thousands of views: AppKit's teardown was
           a fifth of the Objective-C messages of a short run). */
        (void)backend;
        /* So are the closed windows that deferred work still holds: an
           NSWindow's dealloc walks every view of it again (its key view
           loop). */
        application.delegate = nil;
        events_uninstall();
        pam_desktop_event_queue_free(queue);
    }
    return 0;
}
