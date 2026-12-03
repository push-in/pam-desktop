/* view.rs: the views behind a scene node.
 *
 * PABPamView is the view of every node: it is placed at the frame the layout
 * engine computed and paints the node's decoration, image, drawing and text.
 * A box that is only a solid, uniformly rounded and bordered rectangle is
 * painted by its layer's own properties and never gets a backing store;
 * anything richer is drawn with Core Graphics in drawRect:.
 *
 * PABNodeView adds what one view cannot do: outer shadows live in a sibling
 * view right below the node's (a layer never paints outside its backing
 * store), and `overflow: hidden` moves the node's content into an inner view
 * that clips to the rounded padding box. */
#import "view.h"
#import "backdrop.h"
#import "paint.h"
#import "shell.h"
#import "values.h"

#import <CoreImage/CoreImage.h>
#import <Metal/Metal.h>

#include "pam_desktop_pixels.h"

/* Layer geometry inside a window's content view has its origin at the
   top-left corner, like the views: every view of this backend is flipped. */
#define LAYERS_Y_DOWN 1

static pab_rounded_rect layer_shape(pab_rounded_rect shape, float height)
{
#if LAYERS_Y_DOWN
    (void)height;
    return shape;
#else
    pab_rounded_rect out = shape;
    out.rect.y = height - (shape.rect.y + shape.rect.height);
    memcpy(out.corners[0], shape.corners[3], sizeof out.corners[0]);
    memcpy(out.corners[1], shape.corners[2], sizeof out.corners[0]);
    memcpy(out.corners[2], shape.corners[1], sizeof out.corners[0]);
    memcpy(out.corners[3], shape.corners[0], sizeof out.corners[0]);
    return out;
#endif
}

static pam_desktop_rect layer_rect(pam_desktop_rect rect, float height)
{
#if LAYERS_Y_DOWN
    (void)height;
    return rect;
#else
    return (pam_desktop_rect){rect.x, height - (rect.y + rect.height), rect.width, rect.height};
#endif
}

static CGSize layer_offset(pam_desktop_point offset)
{
    return CGSizeMake((CGFloat)offset.x, (CGFloat)(LAYERS_Y_DOWN ? offset.y : -offset.y));
}

static pam_desktop_affine affine_then(pam_desktop_affine self, pam_desktop_affine next)
{
    return (pam_desktop_affine){
        next.a * self.a + next.c * self.b,
        next.b * self.a + next.d * self.b,
        next.a * self.c + next.c * self.d,
        next.b * self.c + next.d * self.d,
        next.a * self.tx + next.c * self.ty + next.tx,
        next.b * self.tx + next.d * self.ty + next.ty,
    };
}

static pam_desktop_affine affine_around(pam_desktop_affine self, pam_desktop_point origin)
{
    pam_desktop_affine to = {1, 0, 0, 1, -origin.x, -origin.y};
    pam_desktop_affine back = {1, 0, 0, 1, origin.x, origin.y};
    return affine_then(affine_then(to, self), back);
}

static bool affine_eq(pam_desktop_affine a, pam_desktop_affine b)
{
    return a.a == b.a && a.b == b.b && a.c == b.c && a.d == b.d && a.tx == b.tx && a.ty == b.ty;
}

/* Sets the layer transform of a view so that `transform` acts around the
   view's own origin, wherever AppKit put the layer's anchor point. */
static void apply_layer_transform(NSView *view, pam_desktop_affine transform)
{
    CALayer *layer = view.layer;
    if (!layer)
        return;
    CGPoint anchor = layer.anchorPoint;
    NSRect bounds = view.bounds;
    CGFloat anchor_y = LAYERS_Y_DOWN ? anchor.y : 1.0 - anchor.y;
    pam_desktop_point pivot = {(float)-(anchor.x * bounds.size.width), (float)-(anchor_y * bounds.size.height)};
    pam_desktop_affine around = pivot.x == 0.0f && pivot.y == 0.0f ? transform : affine_around(transform, pivot);
#if !LAYERS_Y_DOWN
    around = (pam_desktop_affine){around.a, -around.b, -around.c, around.d, around.tx, -around.ty};
#endif
    layer.affineTransform = cg_affine(around);
}

static const pam_desktop_affine AFFINE_IDENTITY = {1, 0, 0, 1, 0, 0};

/* The scale, rotation and skew of a view, kept on its layer.
 *
 * AppKit owns the geometry of a view's layer: it sets the transform back to
 * identity whenever the view moves or resizes, and once more when the view
 * is first shown in a window. The translation of a node therefore goes into
 * the view's frame, and only what a frame cannot express is put on the
 * layer, watched, and put back when AppKit clears it. */
@interface PABKeptTransform : NSObject {
  @public
    pam_desktop_affine linear;
    CALayer *watched;
    bool paused;
}
- (void)place:(NSView *)view frame:(pam_desktop_rect)frame linear:(pam_desktop_affine)linear;
- (void)restore:(NSView *)view;
- (void)layerChanged:(NSView *)view layer:(CALayer *)layer;
- (void)forget:(NSView *)view;
@end

/* The one observer of every kept transform. */
@interface PABTransformKeeper : NSObject
@end

static PABTransformKeeper *keeper(void)
{
    static PABTransformKeeper *shared;
    if (!shared)
        shared = [PABTransformKeeper new];
    return shared;
}

@implementation PABKeptTransform
- (instancetype)init
{
    if ((self = [super init]))
        linear = AFFINE_IDENTITY;
    return self;
}

- (void)place:(NSView *)view frame:(pam_desktop_rect)frame linear:(pam_desktop_affine)next
{
    pam_desktop_affine previous = linear;
    linear = next;
    paused = true;
    if (!affine_is_identity(previous) && view.layer) {
        /* AppKit computes the layer's geometry from the frame: it must not
           see a transform while it does. */
        view.layer.affineTransform = CGAffineTransformIdentity;
    }
    view.frame = cg_rect(frame);
    paused = false;
    [self restore:view];
}

- (void)restore:(NSView *)view
{
    CALayer *layer = view.layer;
    CALayer *wanted = affine_is_identity(linear) ? nil : layer;
    if (watched != wanted) {
        [watched removeObserver:keeper() forKeyPath:@"transform"];
        [wanted addObserver:keeper() forKeyPath:@"transform" options:NSKeyValueObservingOptionNew context:NULL];
        watched = wanted;
    }
    if (!affine_is_identity(linear)) {
        paused = true;
        apply_layer_transform(view, linear);
        paused = false;
    }
}

- (void)layerChanged:(NSView *)view layer:(CALayer *)layer
{
    if (paused || affine_is_identity(linear))
        return;
    CGAffineTransform current = layer.affineTransform;
    if (current.a == 1.0 && current.b == 0.0 && current.c == 0.0 && current.d == 1.0) {
        paused = true;
        apply_layer_transform(view, linear);
        paused = false;
    }
}

- (void)forget:(NSView *)view
{
    linear = AFFINE_IDENTITY;
    [self restore:view];
}
@end

/* Views draw past their bounds unless told otherwise (macOS 14 made it the
   default; before, the property does not exist and the layer decides). */
static void set_clips(NSView *view, bool clips)
{
    if ([view respondsToSelector:@selector(setClipsToBounds:)])
        [(id)view setClipsToBounds:clips];
    view.layer.masksToBounds = clips;
}

float view_scale(NSView *view)
{
    NSWindow *window = view.window;
    return fmaxf(window ? (float)window.backingScaleFactor : 1.0f, 1.0f);
}

static void state_clear(pab_view_state *state)
{
    decoration_clear(&state->decoration);
    if (state->has_text)
        text_content_clear(&state->text);
    state->has_text = false;
    draw_commands_free(state->drawing, state->drawing_count);
    state->drawing = NULL;
    state->drawing_count = 0;
}

@interface PABPamView ()
- (void)setAuthoredBackground:(pam_desktop_color)color;
@end

@implementation PABPamView {
    pam_desktop_node_id node_id;
    pab_view_state state;
    PABParagraph *paragraph;
    id image; /* CGImageRef */
    /* The mode chosen by needs_drawing. */
    bool draws;
    /* The box shows something, so it covers what is behind it. */
    bool solid;
  @public
    PABKeptTransform *kept;
  @private
    bool focusable;
    NSString *capture_keys;
    bool target_self;
    pam_desktop_color authored_background;
    bool target_children;
    pam_desktop_cursor cursor;
    bool pressable;
    pab_focus_listener focus_listener;
    bool context_menu_hidden;
    /* Text that overflows the box (`overflow: visible`) is drawn in this
       sublayer: a layer-backed view only paints inside its bounds. */
    CALayer *overflow;
}

- (instancetype)initWithId:(pam_desktop_node_id)nodeId
{
    if (!(self = [super initWithFrame:NSZeroRect]))
        return nil;
    node_id = nodeId;
    decoration_init(&state.decoration);
    kept = [PABKeptTransform new];
    capture_keys = @"";
    target_self = true;
    target_children = true;
    cursor = PAM_DESKTOP_CURSOR_DEFAULT;
    self.wantsLayer = YES;
    /* Pixels are redrawn when the view says so, not on every move. */
    self.layerContentsRedrawPolicy = NSViewLayerContentsRedrawOnSetNeedsDisplay;
    set_clips(self, false);
    return self;
}

- (void)dealloc { state_clear(&state); }

- (pam_desktop_node_id)nodeId { return node_id; }
- (const pab_view_state *)state { return &state; }
- (PABParagraph *)paragraph { return paragraph; }
- (CGImageRef)image { return (__bridge CGImageRef)image; }

/* Whether the box shows anything of its own. */
- (bool)isSolid
{
    const pam_desktop_decoration *d = &state.decoration;
    return state.has_text || state.has_image || state.drawing_count > 0 || !color_is_transparent(d->background) ||
           d->gradient_count > 0 || border_is_visible(&d->border) ||
           (d->border_gradient && border_has_width(&d->border)) || d->backdrop_blur > 0.0f;
}

/* Whether the box needs Core Graphics; otherwise its layer's own
   background, corner radius and border paint it. */
- (bool)needsDrawing
{
    const pam_desktop_decoration *d = &state.decoration;
    const pam_desktop_border *border = &d->border;
    if (state.has_text || state.has_image || state.drawing_count > 0 || d->gradient_count > 0 ||
        (d->border_gradient && border_has_width(border)))
        return true;
    for (size_t i = 0; i < d->shadow_count; i++)
        if (d->shadows[i].inset && !color_is_transparent(d->shadows[i].color))
            return true;
    return !radii_is_uniform(d->radii) ||
           (border_is_visible(border) && (!border_is_uniform(border) || border->style != PAM_DESKTOP_BORDER_SOLID));
}

- (BOOL)isFlipped { return YES; }

/* Layer-painted boxes never get a backing store. */
- (BOOL)wantsUpdateLayer { return !draws; }

- (void)updateLayer
{
    /* nil drops pixels drawn while the view still needed Core Graphics. */
    self.layer.contents = nil;
    [self applyLayerPaint];
}

- (void)drawRect:(NSRect)dirty
{
    NSGraphicsContext *graphics = NSGraphicsContext.currentContext;
    if (graphics)
        [self paint:graphics.CGContext];
}

/* A box that shows nothing is only a container: native controls behind it
   stay reachable. The core does its own hit testing of pointer events. */
- (NSView *)hitTest:(NSPoint)point
{
    if (!target_self && !target_children)
        return nil;
    NSView *hit = [super hitTest:point];
    bool own = hit == self;
    if (!target_children && hit)
        return self;
    if (!own || (target_self && (solid || focusable)))
        return hit;
    return nil;
}

/* A press focuses native controls only; boxes are reached with Tab. */
- (BOOL)acceptsFirstResponder { return focusable && !EVENTS.dispatching_mouse_down; }

/* The window is moved through begin_window_drag only. */
- (BOOL)mouseDownCanMoveWindow { return NO; }

/* The focus ring follows the rounded outline of the box, after a keyboard
   focus change only. */
- (void)drawFocusRingMask
{
    if (!EVENTS.focus_visible)
        return;
    NSGraphicsContext *graphics = NSGraphicsContext.currentContext;
    if (!graphics)
        return;
    CGContextRef context = graphics.CGContext;
    pam_desktop_size size = pab_size(self.bounds.size);
    pab_rounded_rect outline = rounded_rect_new(size, state.decoration.radii, (pam_desktop_insets){0, 0, 0, 0});
    CGContextBeginPath(context);
    rounded_rect_add_to_context(&outline, context);
    CGContextFillPath(context);
}

- (NSRect)focusRingMaskBounds { return self.bounds; }

- (void)resetCursorRects
{
    NSCursor *native = native_cursor(cursor);
    if (native)
        [self addCursorRect:self.bounds cursor:native];
}

/* AppKit may rebuild the layer's geometry when the view moves in the
   hierarchy: what was set on the layer is set again. */
- (void)viewDidMoveToWindow { [self restoreLayer]; }
- (void)viewDidMoveToSuperview { [self restoreLayer]; }

- (void)viewDidChangeBackingProperties
{
    [super viewDidChangeBackingProperties];
    [self repaint];
}

/* Light or dark changed: text without a color follows the system. */
- (void)viewDidChangeEffectiveAppearance
{
    [super viewDidChangeEffectiveAppearance];
    [self repaint];
}

/* The default action of assistive technology. */
- (BOOL)accessibilityPerformPress
{
    if (pressable) {
        pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_ACCESSIBILITY_ACTION};
        event.u.accessibility_action.id = node_id;
        event.u.accessibility_action.name = pab_lit("activate");
        events_push(&event);
    }
    return pressable;
}

/* Only pressable roles offer the press action. */
- (BOOL)isAccessibilitySelectorAllowed:(SEL)selector
{
    if (selector == @selector(accessibilityPerformPress))
        return pressable;
    return [super isAccessibilitySelectorAllowed:selector];
}

- (void)setPointerEventsSelf:(bool)targetSelf children:(bool)targetChildren
{
    target_self = targetSelf;
    target_children = targetChildren;
}

/* Redraws a box that is painted with Core Graphics. */
- (void)repaint
{
    if (draws)
        self.needsDisplay = YES;
}

/* Picks the paint mode for the current state and applies it. */
- (void)refresh
{
    bool next = [self needsDrawing];
    solid = [self isSolid];
    bool changed = draws != next;
    draws = next;
    [self applyLayerPaint];
    if (next || changed)
        self.needsDisplay = YES;
}

/* Background, corner radius and border of a layer-painted box. */
- (void)applyLayerPaint
{
    CALayer *layer = self.layer;
    if (!layer)
        return;
    const pam_desktop_decoration *decoration = &state.decoration;
    if (draws) {
        layer.backgroundColor = NULL;
        layer.borderWidth = 0.0;
        layer.cornerRadius = 0.0;
        return;
    }
    pam_desktop_size size = pab_size(self.bounds.size);
    if (color_is_transparent(decoration->background)) {
        layer.backgroundColor = NULL;
    } else {
        CGColorRef color = cg_color(decoration->background);
        layer.backgroundColor = color;
        CGColorRelease(color);
    }
    layer.cornerRadius = (CGFloat)pam_desktop_radii_clamped(decoration->radii, size).top_left;
    /* AppKit turns a rounded layer of a view into a clip of its subviews;
       CSS rounds only the box's own paint. */
    set_clips(self, false);
    if (border_is_visible(&decoration->border)) {
        layer.borderWidth = (CGFloat)decoration->border.widths[0];
        CGColorRef color = cg_color(decoration->border.colors[0]);
        layer.borderColor = color;
        CGColorRelease(color);
    } else {
        layer.borderWidth = 0.0;
    }
}

- (void)restoreLayer
{
    [self applyLayerPaint];
    [kept restore:self];
}

- (void)setDecoration:(const pam_desktop_decoration *)decoration
{
    decoration_clear(&state.decoration);
    decoration_copy(&state.decoration, decoration);
    [self refresh];
    /* The focus ring follows the outline. */
    if (focusable)
        [self noteFocusRingMaskChanged];
}

- (void)setText:(const pam_desktop_text_content *)content
{
    if (state.has_text)
        text_content_clear(&state.text);
    state.has_text = content != NULL;
    paragraph = nil;
    if (content) {
        text_content_copy(&state.text, content);
        paragraph = [[PABParagraph alloc] initWithBlock:&state.text.block];
    }
    state.has_selection = false;
    [self refresh];
}

- (void)setTextGeometry:(pam_desktop_text_geometry)geometry
{
    const pam_desktop_text_geometry *g = &state.text_geometry;
    if (state.has_text_geometry && g->wrap_width == geometry.wrap_width && g->offset_x == geometry.offset_x &&
        g->offset_y == geometry.offset_y && g->height == geometry.height)
        return;
    state.has_text_geometry = true;
    state.text_geometry = geometry;
    [self refresh];
}

- (void)setImage:(const pam_desktop_image_content *)content image:(CGImageRef)cg
{
    state.has_image = content != NULL && cg != NULL;
    if (state.has_image) {
        state.image = *content;
        image = (__bridge id)cg;
    } else {
        image = nil;
    }
    [self refresh];
}

- (void)setDrawing:(const pam_desktop_draw_command *)commands count:(size_t)count
{
    draw_commands_free(state.drawing, state.drawing_count);
    state.drawing = draw_commands_copy(commands, count);
    state.drawing_count = commands ? count : 0;
    [self refresh];
}

- (void)setTextSelection:(const uint32_t *)range
{
    bool changed = state.has_selection != (range != NULL) ||
                   (range && (state.selection[0] != range[0] || state.selection[1] != range[1]));
    state.has_selection = range != NULL;
    if (range) {
        state.selection[0] = range[0];
        state.selection[1] = range[1];
    }
    if (changed)
        self.needsDisplay = YES;
}

/* Called after the frame changed size. */
- (void)sizeChanged
{
    /* Corner radii are clamped to the box, and the pixels are stale. */
    [self refresh];
    if (cursor != PAM_DESKTOP_CURSOR_DEFAULT)
        [self invalidateCursor];
}

- (void)place:(pam_desktop_rect)frame linear:(pam_desktop_affine)linear
{
    [kept place:self frame:frame linear:linear];
}

- (void)retire { [kept forget:self]; }

- (void)setKeyCapture:(pam_desktop_str)keys { capture_keys = ns_string(keys); }

- (bool)capturesKey:(NSString *)key
{
    NSString *wanted = [key isEqualToString:@" "] ? @"Space" : key;
    NSCharacterSet *space = NSCharacterSet.whitespaceAndNewlineCharacterSet;
    for (NSString *candidate in [capture_keys componentsSeparatedByString:@","])
        if ([[candidate stringByTrimmingCharactersInSet:space] isEqualToString:wanted])
            return true;
    return false;
}

- (void)setFocusable:(bool)value { focusable = value; }
- (bool)focusable { return focusable; }

- (void)setCursor:(pam_desktop_cursor)value
{
    if (cursor != value) {
        cursor = value;
        [self invalidateCursor];
    }
}

- (void)invalidateCursor { [self.window invalidateCursorRectsForView:self]; }

- (void)setPressable:(bool)value { pressable = value; }
- (void)setFocusListener:(pab_focus_listener)listener { focus_listener = listener; }

/* Tells the native control inside the view about keyboard focus. */
- (void)notifyFocus:(bool)focused
{
    pab_focus_listener listener = focus_listener;
    if (listener)
        listener(focused);
}

- (void)setContextMenuHidden:(bool)hidden { context_menu_hidden = hidden; }
- (bool)contextMenuHidden { return context_menu_hidden; }
- (pam_desktop_color)authoredBackground { return authored_background; }
- (void)setAuthoredBackground:(pam_desktop_color)color { authored_background = color; }

/* Where the text is painted: its top-left corner and wrapping width. */
- (pam_desktop_point)textPlacement:(pam_desktop_size)size width:(float *)out_width
{
    pam_desktop_insets insets = state.text.insets;
    /* The engine's exact width: the snapped frame can be a fraction wider
       or narrower and wrap the lines differently. */
    pam_desktop_text_geometry exact = {fmaxf(size.width - insets_horizontal(insets), 0.0f), 0.0f, 0.0f, size.height};
    if (state.has_text_geometry)
        exact = state.text_geometry;
    float available = exact.wrap_width, offset_x = exact.offset_x, offset_y = exact.offset_y;
    float free_space = exact.height - insets_vertical(insets) - [paragraph measure:available].height;
    float top = insets.top;
    switch (state.text.vertical) {
    case PAM_DESKTOP_VERTICAL_ALIGN_TOP: break;
    case PAM_DESKTOP_VERTICAL_ALIGN_CENTER:
        /* An inline box's line box overflows its content area by Blink's
           floored half-leading above. */
        top += state.text.is_inline ? ceilf(free_space / 2.0f) : fmaxf(free_space / 2.0f, 0.0f);
        break;
    case PAM_DESKTOP_VERTICAL_ALIGN_BOTTOM: top += fmaxf(free_space, 0.0f); break;
    }
    /* Whole device pixels keep the glyphs crisp; the line box snaps from the
       exact top, not from the snapped frame. */
    float scale = view_scale(self);
    float shift = [paragraph baselineShift:available];
    float exact_top = (offset_y + top) * scale;
    float snapped = floorf(exact_top + 0.5f);
    [paragraph setLinePhase:exact_top - snapped scale:scale];
    *out_width = available;
    return (pam_desktop_point){insets.left + offset_x, snapped / scale + shift};
}

- (bool)textIndexAt:(pam_desktop_point)point index:(uint32_t *)index
{
    if (!state.has_text)
        return false;
    float width;
    pam_desktop_point origin = [self textPlacement:pab_size(self.bounds.size) width:&width];
    *index = [paragraph indexAt:width
                          point:CGPointMake((CGFloat)(point.x - origin.x), (CGFloat)(point.y - origin.y))];
    return true;
}

/* Draws the paragraph into the overflow sublayer at `origin`, as large as
   its glyphs, so the part past the box shows like CSS `overflow: visible`. */
- (void)showOverflow:(pam_desktop_point)origin width:(float)width ink:(pam_desktop_size)ink
{
    CGRect rect = CGRectMake(0, 0, (CGFloat)fmaxf(ceilf(ink.width), 1.0f), (CGFloat)fmaxf(ceilf(ink.height), 1.0f));
    NSBitmapImageRep *bitmap = [self bitmapImageRepForCachingDisplayInRect:rect];
    if (!bitmap)
        return;
    NSGraphicsContext *bitmap_context = [NSGraphicsContext graphicsContextWithBitmapImageRep:bitmap];
    if (!bitmap_context)
        return;
    CGContextRef cg = bitmap_context.CGContext;
    /* TextKit draws in a flipped context, like the view. */
    CGContextTranslateCTM(cg, 0.0, rect.size.height);
    CGContextScaleCTM(cg, 1.0, -1.0);
    NSGraphicsContext *flipped = [NSGraphicsContext graphicsContextWithCGContext:cg flipped:YES];
    NSGraphicsContext *previous = NSGraphicsContext.currentContext;
    NSGraphicsContext.currentContext = flipped;
    [paragraph draw:cg origin:CGPointZero wrap:width selection:NULL];
    [flipped flushGraphics];
    NSGraphicsContext.currentContext = previous;
    NSImage *picture = [[NSImage alloc] initWithSize:rect.size];
    [picture addRepresentation:bitmap];
    CALayer *layer = self.layer;
    if (!layer)
        return;
    if (!overflow) {
        overflow = [CALayer layer];
        [layer addSublayer:overflow];
    }
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    overflow.frame = CGRectMake((CGFloat)origin.x, (CGFloat)origin.y, rect.size.width, rect.size.height);
    overflow.contents = picture;
    [CATransaction commit];
}

- (void)hideOverflow
{
    [overflow removeFromSuperlayer];
    overflow = nil;
}

- (void)paint:(CGContextRef)context
{
    pam_desktop_size size = pab_size(self.bounds.size);
    if (size_is_empty(size))
        return;
    const pam_desktop_decoration *decoration = &state.decoration;
    paint_background(context, size, decoration);
    paint_border(context, size, decoration);
    if (decoration->clip) {
        CGContextSaveGState(context);
        clip_to_padding_box(context, size, decoration);
    }
    if (state.has_image && image)
        paint_image(context, size, decoration, &state.image, (__bridge CGImageRef)image);
    if (state.drawing_count > 0) {
        float scale = view_scale(self);
        CGContextSaveGState(context);
        CGContextClipToRect(context, CGRectMake(0, 0, size.width, size.height));
        paint_drawing(context, state.drawing, state.drawing_count, 1.0f / scale);
        CGContextRestoreGState(context);
    }
    if (state.has_text) {
        float width;
        pam_desktop_point origin = [self textPlacement:size width:&width];
        pam_desktop_size ink = [paragraph inkSize:width];
        bool overflows = !decoration->clip && !state.has_selection &&
                         (origin.x + ink.width > size.width + 0.5f || origin.y + ink.height > size.height + 0.5f);
        if (overflows) {
            [self showOverflow:origin width:width ink:ink];
        } else {
            [self hideOverflow];
            [paragraph draw:context
                     origin:cg_point(origin)
                       wrap:width
                  selection:state.has_selection ? state.selection : NULL];
        }
    } else {
        [self hideOverflow];
    }
    if (decoration->clip)
        CGContextRestoreGState(context);
}
@end

/* A flipped view that paints nothing: the clip of a node's content, the host
   of its shadow layers, the placement of a native control. */
@implementation PABPlainView {
  @public
    PABKeptTransform *kept;
}

- (instancetype)initWithFrame:(NSRect)frame
{
    if ((self = [super initWithFrame:frame])) {
        kept = [PABKeptTransform new];
        self.wantsLayer = YES;
        set_clips(self, false);
    }
    return self;
}

- (BOOL)isFlipped { return YES; }
- (BOOL)mouseDownCanMoveWindow { return NO; }

/* Never a target itself: only what it contains. */
- (NSView *)hitTest:(NSPoint)point
{
    NSView *hit = [super hitTest:point];
    return hit == self ? nil : hit;
}

- (void)viewDidMoveToWindow { [kept restore:self]; }

- (void)place:(pam_desktop_rect)frame linear:(pam_desktop_affine)linear
{
    [kept place:self frame:frame linear:linear];
}

- (void)retire { [kept forget:self]; }
@end

@implementation PABTransformKeeper
/* The `transform` of a watched layer was written. */
- (void)observeValueForKeyPath:(NSString *)keyPath
                      ofObject:(id)object
                        change:(NSDictionary<NSKeyValueChangeKey, id> *)change
                       context:(void *)context
{
    if (![object isKindOfClass:CALayer.class])
        return;
    CALayer *layer = object;
    /* The delegate of a view's layer is the view. */
    id owner = layer.delegate;
    if ([owner isKindOfClass:PABPamView.class])
        [((PABPamView *)owner)->kept layerChanged:owner layer:layer];
    else if ([owner isKindOfClass:PABPlainView.class])
        [((PABPlainView *)owner)->kept layerChanged:owner layer:layer];
}
@end

/* Runs layer changes without the implicit animations of standalone layers. */
static void without_animation(void (^change)(void))
{
    [CATransaction begin];
    [CATransaction setDisableActions:YES];
    change();
    [CATransaction commit];
}

/* Blur, backdrop blur and color matrix last applied to a node's view. */
typedef struct filters {
    float blur;
    float backdrop_blur;
    bool has_color_matrix;
    float color_matrix[20];
} filters;

static bool filters_eq(const filters *a, const filters *b)
{
    if (a->blur != b->blur || a->backdrop_blur != b->backdrop_blur || a->has_color_matrix != b->has_color_matrix)
        return false;
    if (a->has_color_matrix)
        for (int i = 0; i < 20; i++)
            if (a->color_matrix[i] != b->color_matrix[i])
                return false;
    return true;
}

static CIFilter *_Nullable make_filter(NSString *name, NSDictionary<NSString *, id> *values)
{
    CIFilter *filter = [CIFilter filterWithName:name];
    if (!filter)
        return nil;
    [filter setDefaults];
    for (NSString *key in values)
        [filter setValue:values[key] forKey:key];
    return filter;
}

/* Whether the system has a Metal device, checked once. */
bool gpu_filters_available(void)
{
    static int available = -1;
    if (available < 0) {
        id<MTLDevice> device = MTLCreateSystemDefaultDevice();
        available = device != nil;
    }
    return available;
}

bool backdrop_is_dark(NSView *view, bool *known)
{
    for (NSView *parent = view.superview; parent; parent = parent.superview) {
        if ([parent isKindOfClass:PABPamView.class]) {
            pam_desktop_color color = [(PABPamView *)parent authoredBackground];
            if (color.a >= 128) {
                float luma = 0.2126f * (float)color.r + 0.7152f * (float)color.g + 0.0722f * (float)color.b;
                *known = true;
                return luma < 128.0f;
            }
        }
    }
    *known = false;
    return false;
}

static CIFilter *_Nullable gaussian_blur(float radius)
{
    return make_filter(@"CIGaussianBlur", @{@"inputRadius" : @(radius)});
}

/* Rows of R, G, B and A with an offset column, as a Core Image filter. */
static CIFilter *_Nullable color_matrix(const float matrix[20])
{
    CIVector * (^row)(int) = ^CIVector *(int index) {
      return [CIVector vectorWithX:(CGFloat)matrix[index * 5]
                                 Y:(CGFloat)matrix[index * 5 + 1]
                                 Z:(CGFloat)matrix[index * 5 + 2]
                                 W:(CGFloat)matrix[index * 5 + 3]];
    };
    CIVector *bias = [CIVector vectorWithX:(CGFloat)matrix[4]
                                         Y:(CGFloat)matrix[9]
                                         Z:(CGFloat)matrix[14]
                                         W:(CGFloat)matrix[19]];
    return make_filter(@"CIColorMatrix", @{
        @"inputRVector" : row(0),
        @"inputGVector" : row(1),
        @"inputBVector" : row(2),
        @"inputAVector" : row(3),
        @"inputBiasVector" : bias,
    });
}

/* What a CPU-blurred box was rendered from. */
typedef struct cpu_blur {
    float sigma;
    pam_desktop_size size;
    float scale;
    pam_desktop_color color;
    float radii[4];
} cpu_blur;

static bool cpu_blur_eq(const cpu_blur *a, const cpu_blur *b)
{
    return a->sigma == b->sigma && a->size.width == b->size.width && a->size.height == b->size.height &&
           a->scale == b->scale && color_eq(a->color, b->color) && a->radii[0] == b->radii[0] &&
           a->radii[1] == b->radii[1] && a->radii[2] == b->radii[2] && a->radii[3] == b->radii[3];
}

@implementation PABNodeView {
    PABPamView *view;
    /* The outer shadows of a node, composited by Core Animation. */
    PABPlainView *shadow_view;
    NSMutableArray<CALayer *> *shadow_layers;
    /* Inner view clipping the content to the rounded padding box. */
    PABPlainView *clip;
    bool clipping;
    pam_desktop_rect frame;
    pam_desktop_layer_state layer;
    filters applied;
    /* Shows the CPU-blurred backdrop when there is no Metal device. */
    PABPlainView *backdrop;
    /* The CPU `filter: blur()` of a plain box without a Metal device. */
    CALayer *blurred;
    cpu_blur blurred_for;
}

- (instancetype)initWithId:(pam_desktop_node_id)nodeId
{
    if ((self = [super init])) {
        view = [[PABPamView alloc] initWithId:nodeId];
        layer = (pam_desktop_layer_state){1.0f, AFFINE_IDENTITY, true};
    }
    return self;
}

- (PABPamView *)view { return view; }
- (pam_desktop_rect)frame { return frame; }

- (void)stack:(NSMutableArray<NSView *> *)into
{
    if (backdrop)
        [into addObject:backdrop];
    if (shadow_view)
        [into addObject:shadow_view];
    [into addObject:view];
}

- (NSView *)contentView { return clip ?: view; }

- (NSView *)contentParent
{
    if (clipping && !clip) {
        clip = [[PABPlainView alloc] initWithFrame:NSZeroRect];
        /* Whatever the view already holds moves inside, in order. */
        clip.subviews = view.subviews;
        [view addSubview:clip];
        [self layoutClip];
    }
    return [self contentView];
}

- (void)dissolveClip
{
    if (!clip)
        return;
    PABPlainView *old = clip;
    clip = nil;
    NSArray<NSView *> *content = old.subviews;
    [old removeFromSuperview];
    view.subviews = content;
}

/* Places the clip on the padding box. Its bounds keep the origin of the
   border box, so content frames mean the same with and without it. */
- (void)layoutClip
{
    if (!clip)
        return;
    const pam_desktop_decoration *decoration = &view.state->decoration;
    const float *w = decoration->border.widths;
    float left = w[0], top = w[1], right = w[2], bottom = w[3];
    pam_desktop_size size = {frame.width, frame.height};
    pab_rounded_rect inner = rounded_rect_new(size, decoration->radii, (pam_desktop_insets){left, top, right, bottom});
    clip.frame = cg_rect(inner.rect);
    [clip setBoundsOrigin:NSMakePoint((CGFloat)left, (CGFloat)top)];
    set_clips(clip, true);
    CALayer *clip_layer = clip.layer;
    if (!clip_layer)
        return;
    without_animation(^{
      float radius = 0.0f;
      bool uniform = rounded_rect_is_rect(&inner) || rounded_rect_uniform_radius(&inner, &radius);
      if (uniform) {
          clip_layer.cornerRadius = (CGFloat)radius;
          clip_layer.mask = nil;
      } else {
          /* Corners that differ need a shape. */
          CAShapeLayer *mask = [CAShapeLayer layer];
          mask.frame = cg_rect(inner.rect);
          pab_rounded_rect moved = rounded_rect_translate(&inner, -left, -top);
          pab_rounded_rect shape = layer_shape(moved, inner.rect.height);
          CGPathRef path = rounded_rect_path(&shape);
          mask.path = path;
          CGPathRelease(path);
          clip_layer.cornerRadius = 0.0;
          clip_layer.mask = mask;
      }
    });
}

static size_t outer_shadow_count(const pam_desktop_decoration *decoration)
{
    size_t count = 0;
    for (size_t i = 0; i < decoration->shadow_count; i++)
        count += !decoration->shadows[i].inset && !color_is_transparent(decoration->shadows[i].color);
    return count;
}

/* Where the view goes and what its layer adds: a node's translation moves
   the frame, the rest of its transform is the layer's. */
- (pam_desktop_rect)placement:(pam_desktop_affine *)linear
{
    pam_desktop_affine transform = layer.transform;
    *linear = transform;
    linear->tx = 0.0f;
    linear->ty = 0.0f;
    return (pam_desktop_rect){frame.x + transform.tx, frame.y + transform.ty, frame.width, frame.height};
}

/* Builds the shadow layers for the current decoration and size. */
- (void)layoutShadows
{
    pam_desktop_size size = {frame.width, frame.height};
    const pam_desktop_decoration *decoration = &view.state->decoration;
    size_t count = outer_shadow_count(decoration);
    bool opaque = color_is_opaque(decoration->background);
    if (count == 0) {
        if (shadow_view) {
            [shadow_view retire];
            [shadow_view removeFromSuperview];
            shadow_view = nil;
            shadow_layers = nil;
        }
        return;
    }
    if (!shadow_view) {
        PABPlainView *host = [[PABPlainView alloc] initWithFrame:NSZeroRect];
        pam_desktop_affine linear;
        pam_desktop_rect placed = [self placement:&linear];
        [host place:placed linear:linear];
        host.alphaValue = (CGFloat)layer.opacity;
        host.hidden = !layer.visible;
        [view.superview addSubview:host positioned:NSWindowBelow relativeTo:view];
        shadow_view = host;
        shadow_layers = [NSMutableArray new];
    }
    CALayer *root = shadow_view.layer;
    if (!root)
        return;
    NSMutableArray<CALayer *> *layers = shadow_layers;
    without_animation(^{
      while (layers.count > count) {
          [layers.lastObject removeFromSuperlayer];
          [layers removeLastObject];
      }
      while (layers.count < count) {
          CALayer *added = [CALayer layer];
          [root addSublayer:added];
          [layers addObject:added];
      }
      pam_desktop_rect bounds = {0, 0, size.width, size.height};
      pab_rounded_rect outline = rounded_rect_new(size, decoration->radii, (pam_desktop_insets){0, 0, 0, 0});
      /* The first shadow of the list is the topmost one. */
      size_t index = layers.count;
      for (size_t i = 0; i < decoration->shadow_count && index > 0; i++) {
          const pam_desktop_shadow *shadow = &decoration->shadows[i];
          if (shadow->inset || color_is_transparent(shadow->color))
              continue;
          CALayer *target = layers[--index];
          target.frame = cg_rect(bounds);
          pab_rounded_rect spread = rounded_rect_outset(&outline, shadow->spread);
          pab_rounded_rect shape = layer_shape(spread, size.height);
          CGPathRef path = rounded_rect_path(&shape);
          target.shadowPath = path;
          CGPathRelease(path);
          CGColorRef color = cg_color(shadow->color);
          target.shadowColor = color;
          CGColorRelease(color);
          target.shadowOpacity = 1.0f;
          target.shadowOffset = layer_offset(shadow->offset);
          /* A CSS blur radius is two standard deviations. */
          target.shadowRadius = (CGFloat)(fmaxf(shadow->blur, 0.0f) / 2.0f);
          if (opaque) {
              target.mask = nil;
          } else {
              /* A shadow never shows through a translucent box. */
              CAShapeLayer *mask = [CAShapeLayer layer];
              mask.frame = cg_rect(bounds);
              pam_desktop_rect around = layer_rect(rect_outset(pam_desktop_shadow_bounds(shadow, bounds), 8.0f), size.height);
              pab_rounded_rect cut = layer_shape(outline, size.height);
              CGPathRef cutout = rounded_rect_cutout_path(&cut, around);
              mask.path = cutout;
              CGPathRelease(cutout);
              mask.fillRule = kCAFillRuleEvenOdd;
              target.mask = mask;
          }
      }
    });
}

/* Without a Metal device a backdrop blur is done on the CPU (backdrop.m)
   into a view just below the box. */
- (void)cpuBackdrop:(const pam_desktop_decoration *)decoration
{
    if (gpu_filters_available() || decoration->backdrop_blur <= 0.0f) {
        if (backdrop) {
            backdrop_unregister(backdrop);
            [backdrop retire];
            [backdrop removeFromSuperview];
            backdrop = nil;
        }
        return;
    }
    if (!backdrop) {
        PABPlainView *host = [[PABPlainView alloc] initWithFrame:NSZeroRect];
        pam_desktop_affine linear;
        pam_desktop_rect placed = [self placement:&linear];
        [host place:placed linear:linear];
        host.alphaValue = (CGFloat)layer.opacity;
        host.hidden = !layer.visible;
        NSView *below = shadow_view ?: view;
        [below.superview addSubview:host positioned:NSWindowBelow relativeTo:below];
        backdrop = host;
    }
    NSMutableArray<NSView *> *covers = [NSMutableArray new];
    if (shadow_view)
        [covers addObject:shadow_view];
    [covers addObject:view];
    pam_desktop_radii radii = decoration->radii;
    float corner = fminf(fmaxf(fmaxf(fmaxf(radii.top_left, radii.top_right), radii.bottom_right), radii.bottom_left),
                         fminf(frame.width, frame.height) / 2.0f);
    pam_desktop_color fill = {0, 0, 0, 0};
    bool has_fill = pam_desktop_backdrop_fill(decoration, &fill);
    backdrop_register(backdrop, covers, decoration->backdrop_blur, corner, has_fill, fill, decoration->backdrop_boxes,
                      decoration->backdrop_box_count);
}

- (void)applyFilters:(const pam_desktop_decoration *)decoration
{
    [self cpuBackdrop:decoration];
    /* Core Animation runs Core Image layer filters on the GPU. Without a
       Metal device a filtered layer, and everything a backdrop filter
       covers, renders empty: the view is shown unfiltered instead. */
    filters wanted = {0};
    if (gpu_filters_available()) {
        wanted.blur = decoration->blur;
        wanted.backdrop_blur = decoration->backdrop_blur;
        wanted.has_color_matrix = decoration->has_color_matrix;
        if (decoration->has_color_matrix)
            memcpy(wanted.color_matrix, decoration->color_matrix, sizeof wanted.color_matrix);
    }
    if (filters_eq(&wanted, &applied))
        return;
    applied = wanted;
    NSMutableArray<CIFilter *> *content = [NSMutableArray new];
    CIFilter *matrix = wanted.has_color_matrix ? color_matrix(wanted.color_matrix) : nil;
    if (matrix)
        [content addObject:matrix];
    CIFilter *blur = wanted.blur > 0.0f ? gaussian_blur(wanted.blur) : nil;
    if (blur)
        [content addObject:blur];
    NSMutableArray<CIFilter *> *behind = [NSMutableArray new];
    CIFilter *backdrop_filter = wanted.backdrop_blur > 0.0f ? gaussian_blur(wanted.backdrop_blur) : nil;
    if (backdrop_filter)
        [behind addObject:backdrop_filter];
    view.layerUsesCoreImageFilters = content.count > 0 || behind.count > 0;
    view.contentFilters = content;
    view.backgroundFilters = behind;
}

- (void)setDecoration:(const pam_desktop_decoration *)decoration
{
    [view setAuthoredBackground:decoration->background];
    /* Without Metal the CPU backdrop composites the box's translucent fill
       (Chromium's 8-bit blend); the box itself paints none. */
    pam_desktop_color fill;
    if (!gpu_filters_available() &&
        (pam_desktop_backdrop_fill(decoration, &fill) || decoration->fill_composited || [self cpuBlurs:decoration])) {
        pam_desktop_decoration painted = *decoration;
        painted.background = (pam_desktop_color){0, 0, 0, 0};
        [view setDecoration:&painted];
    } else {
        [view setDecoration:decoration];
    }
    clipping = decoration->clip;
    if (!clipping)
        [self dissolveClip];
    else if (!clip && view.subviews.count > 0)
        [self contentParent];
    else
        [self layoutClip];
    [self layoutShadows];
    [self applyFilters:decoration];
    [self cpuBlur:decoration];
}

/* Without a Metal device Core Animation drops a layer's `filter: blur()`: a
   box that only paints one background colour is blurred on the CPU like
   Skia instead. */
- (bool)cpuBlurs:(const pam_desktop_decoration *)decoration
{
    return !gpu_filters_available() && decoration->blur > 0.0f && decoration->background.a > 0 &&
           decoration->gradient_count == 0 && !border_is_visible(&decoration->border) &&
           decoration->shadow_count == 0 && view.subviews.count == 0 && !view.state->has_text &&
           !view.state->has_image;
}

- (void)cpuBlur:(const pam_desktop_decoration *)decoration
{
    if (![self cpuBlurs:decoration]) {
        [blurred removeFromSuperlayer];
        blurred = nil;
        return;
    }
    float scale = view_scale(view);
    pam_desktop_size size = {frame.width, frame.height};
    pam_desktop_radii radii = pam_desktop_radii_clamped(decoration->radii, size);
    cpu_blur wanted = {decoration->blur, size, scale, decoration->background,
                       {radii.top_left, radii.top_right, radii.bottom_right, radii.bottom_left}};
    if (blurred && cpu_blur_eq(&blurred_for, &wanted))
        return;
    CALayer *own = view.layer;
    if (!own)
        return;
    float sigma = wanted.sigma * scale;
    float reach = (float)pam_desktop_pixels_blur_reach(sigma);
    size_t width = (size_t)pab_usize(ceilf(size.width * scale)) + 2 * (size_t)reach;
    size_t height = (size_t)pab_usize(ceilf(size.height * scale)) + 2 * (size_t)reach;
    pam_desktop_color color = wanted.color;
    float rect[4] = {reach, reach, reach + size.width * scale, reach + size.height * scale};
    float scaled[4];
    for (int i = 0; i < 4; i++)
        scaled[i] = wanted.radii[i] * scale;
    uint8_t rgba[4] = {color.r, color.g, color.b, color.a};
    uint8_t *pixels = malloc(width * height * 4 + 1);
    if (!pixels || pam_desktop_pixels_blurred_box(width, height, rect, scaled, rgba, sigma, pixels) != 0) {
        free(pixels);
        return;
    }
    CGSize points = CGSizeMake((CGFloat)width / (CGFloat)scale, (CGFloat)height / (CGFloat)scale);
    NSBitmapImageRep *bitmap = [view bitmapImageRepForCachingDisplayInRect:CGRectMake(0, 0, points.width, points.height)];
    if (!bitmap) {
        free(pixels);
        return;
    }
    NSBitmapFormat format = bitmap.bitmapFormat;
    unsigned char *data = bitmap.bitmapData;
    if (!data || bitmap.bitsPerSample != 8 || bitmap.samplesPerPixel != 4 || bitmap.isPlanar ||
        (size_t)bitmap.pixelsWide != width || (size_t)bitmap.pixelsHigh != height ||
        (format & NSBitmapFormatAlphaFirst) || (format & NSBitmapFormatAlphaNonpremultiplied) ||
        (format & NSBitmapFormatFloatingPointSamples)) {
        free(pixels);
        return;
    }
    size_t row = (size_t)bitmap.bytesPerRow;
    for (size_t y = 0; y < height; y++)
        memcpy(data + y * row, pixels + y * width * 4, width * 4);
    free(pixels);
    NSImage *picture = [[NSImage alloc] initWithSize:points];
    [picture addRepresentation:bitmap];
    CALayer *target = blurred;
    if (!target) {
        target = [CALayer layer];
        /* At the bottom of the view's own layer. */
        [own insertSublayer:target atIndex:0];
    }
    CGFloat margin = (CGFloat)(reach / scale);
    without_animation(^{
      target.frame = CGRectMake(-margin, -margin, points.width, points.height);
      target.contentsScale = (CGFloat)scale;
      target.contents = picture;
    });
    blurred = target;
    blurred_for = wanted;
}

- (void)place
{
    pam_desktop_affine linear;
    pam_desktop_rect placed = [self placement:&linear];
    [view place:placed linear:linear];
    [backdrop place:placed linear:linear];
    [shadow_view place:placed linear:linear];
}

- (void)setFrame:(pam_desktop_rect)next
{
    bool resized = next.width != frame.width || next.height != frame.height;
    frame = next;
    [self place];
    if (resized) {
        [view sizeChanged];
        [self layoutClip];
        [self layoutShadows];
        if (blurred) {
            pam_desktop_decoration decoration = view.state->decoration;
            decoration.background = [view authoredBackground];
            [self cpuBlur:&decoration];
        }
    }
}

- (void)setLayer:(const pam_desktop_layer_state *)next
{
    pam_desktop_layer_state previous = layer;
    layer = *next;
    if (previous.opacity != next->opacity)
        view.alphaValue = (CGFloat)next->opacity;
    if (previous.visible != next->visible)
        view.hidden = !next->visible;
    if (shadow_view) {
        shadow_view.alphaValue = (CGFloat)next->opacity;
        shadow_view.hidden = !next->visible;
    }
    if (backdrop) {
        backdrop.alphaValue = (CGFloat)next->opacity;
        backdrop.hidden = !next->visible;
    }
    if (!affine_eq(previous.transform, next->transform))
        [self place];
}

/* Takes the node out of its parent. */
- (void)detach
{
    if (backdrop) {
        backdrop_unregister(backdrop);
        [backdrop retire];
        [backdrop removeFromSuperview];
    }
    if (shadow_view) {
        [shadow_view retire];
        [shadow_view removeFromSuperview];
    }
    [clip retire];
    [view retire];
    [view removeFromSuperview];
}

/* A layer must not be released while its transform is still watched. */
- (void)dealloc
{
    if (backdrop) {
        backdrop_unregister(backdrop);
        [backdrop retire];
    }
    [shadow_view retire];
    [clip retire];
    [view retire];
}
@end

PABPamView *node_view_of(NSView *view)
{
    for (NSView *candidate = view; candidate; candidate = candidate.superview)
        if ([candidate isKindOfClass:PABPamView.class])
            return (PABPamView *)candidate;
    return nil;
}

void arrange(NSView *parent, NSArray<NSView *> *wanted)
{
    NSArray<NSView *> *current = parent.subviews;
    bool same = current.count == wanted.count;
    for (NSUInteger i = 0; same && i < current.count; i++)
        same = current[i] == wanted[i];
    if (!same)
        parent.subviews = wanted;
}

NSView *responder_view(NSResponder *responder)
{
    return [responder isKindOfClass:NSView.class] ? (NSView *)responder : nil;
}
