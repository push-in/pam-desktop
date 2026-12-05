/* scroll.rs: scrolling viewports, an NSScrollView whose document view holds
 * the node's children at their content coordinates. */
#import "scroll.h"

/* The track of a classic bar: its fill and, for Chromium's default bar on
   macOS, a 1 pt line on the content side and one on the outer edge. */
typedef struct track_style {
    pam_desktop_color fill;
    bool has_inner, has_outer;
    pam_desktop_color inner, outer;
} track_style;

/* Light colour scheme: track, content-side line, outer line, thumb. */
static const uint8_t LIGHT[4] = {250, 232, 237, 193};

static pam_desktop_color grey(uint8_t value) { return (pam_desktop_color){value, value, value, 255}; }

/* Chromium's default classic bar on macOS (legacy scrollers, measured on
   Electron 37): dark track #2C2C2C between a #3D3D3D line on the content
   side and a #515151 line on the outer edge, thumb #6B6B6B; light track
   #FAFAFA, lines #E8E8E8 and #EDEDED, thumb #C1C1C1. */
static track_style default_bar_colors(bool dark, pam_desktop_color *thumb)
{
    if (dark) {
        *thumb = grey(107);
        return (track_style){grey(44), true, true, grey(61), grey(81)};
    }
    *thumb = grey(LIGHT[3]);
    return (track_style){grey(LIGHT[0]), true, true, grey(LIGHT[1]), grey(LIGHT[2])};
}

pab_bar_geometry bar_geometry_for_config(bool has_thickness, float thickness, float inset)
{
    if (!has_thickness)
        return (pab_bar_geometry){15.0, 8.0, 3.0, 3.0};
    if (inset > 0.0f)
        return (pab_bar_geometry){(double)PAM_DESKTOP_SCROLLBAR_GUTTER_THIN, 6.0, 2.0, 3.0};
    double t = (double)pab_clampf(thickness, 0.0f, 64.0f);
    double i = pab_clamp((double)inset, 0.0, t / 4.0);
    return (pab_bar_geometry){t, t - 2.0 * i, i, i + 1.0};
}

@class PABScrollView;

/* The thumb of a classic scrollbar, painted by its layer. */
@interface PABScrollBar : NSView {
  @public
    __weak PABScrollView *scroll;
    pab_bar_geometry geometry;
    /* Pointer position along the track and the offset when grabbed. */
    bool grabbed;
    double grab_along, grab_offset;
    /* A horizontal bar along the bottom edge. */
    bool horizontal;
}
@end

@interface PABScrollView : NSScrollView {
  @public
    pam_desktop_node_id node_id;
    /* User scrolling is allowed. */
    bool enabled;
    /* The offset last reported, to report each one once. */
    pam_desktop_point reported;
    /* The host itself is moving or resizing the viewport. */
    bool applying;
    /* An offset asked for before the content was laid out that far. */
    bool has_pending;
    pam_desktop_point pending;
    /* The classic bars drawn in reserved gutters: vertical, then horizontal. */
    NSMutableArray<PABScrollBar *> *bars;
    /* Width of the vertical gutter, height of the horizontal one. */
    double gutters[2];
    /* The content's size from the engine. */
    CGSize content;
    /* Fill, content-side line and outer line views of each track. */
    NSMutableArray<NSArray<PABPlainView *> *> *tracks;
    bool has_track;
    track_style track;
    /* Chromium's default bar: its colours follow the page behind it. */
    bool default_bar;
}
- (pam_desktop_point)offset;
- (void)extent:(bool)horizontal viewport:(double *)viewport content:(double *)content;
- (void)userScrollTo:(bool)horizontal value:(double)value;
- (bool)updateGutters;
- (void)updateBar;
- (void)retile;
@end

@implementation PABScrollBar
- (instancetype)initWithScroll:(PABScrollView *)owner
{
    if ((self = [super initWithFrame:NSZeroRect])) {
        scroll = owner;
        geometry = bar_geometry_for_config(false, 0.0f, 0.0f);
        self.wantsLayer = YES;
    }
    return self;
}

- (BOOL)isFlipped { return YES; }
- (BOOL)mouseDownCanMoveWindow { return NO; }
- (BOOL)acceptsFirstMouse:(NSEvent *)event { return YES; }

/* The pointer along the track, in the scroll view's coordinates. */
- (double)along:(NSEvent *)event
{
    NSView *parent = self.superview;
    if (parent) {
        NSPoint point = [parent convertPoint:event.locationInWindow fromView:nil];
        return horizontal ? point.x : parent.isFlipped ? point.y : -point.y;
    }
    return horizontal ? event.locationInWindow.x : event.locationInWindow.y;
}

- (void)mouseDown:(NSEvent *)event
{
    PABScrollView *owner = scroll;
    if (owner) {
        pam_desktop_point offset = [owner offset];
        grabbed = true;
        grab_along = [self along:event];
        grab_offset = (double)(horizontal ? offset.x : offset.y);
    }
}

- (void)mouseDragged:(NSEvent *)event
{
    PABScrollView *owner = scroll;
    if (!grabbed || !owner)
        return;
    double viewport, content;
    [owner extent:horizontal viewport:&viewport content:&content];
    CGSize size = self.frame.size;
    double track = viewport - 2.0 * geometry.margin - (horizontal ? size.width : size.height);
    if (track > 0.0) {
        double moved = ([self along:event] - grab_along) * (content - viewport) / track;
        [owner userScrollTo:horizontal value:grab_offset + moved];
    }
}

- (void)mouseUp:(NSEvent *)event { grabbed = false; }

- (void)style:(pab_bar_geometry)next color:(pam_desktop_color)color horizontal:(bool)along
{
    horizontal = along;
    geometry = next;
    CALayer *layer = self.layer;
    if (layer) {
        CGColorRef cg = cg_color(color);
        layer.backgroundColor = cg;
        CGColorRelease(cg);
        layer.cornerRadius = next.thumb / 2.0;
    }
}
@end

@implementation PABScrollView
/* A scroll view that is not user-scrollable lets the gesture through to
   whatever is behind it. */
- (void)scrollWheel:(NSEvent *)event
{
    if (enabled)
        [super scrollWheel:event];
    else
        [self.nextResponder scrollWheel:event];
}

/* Overlay scrollers always: AppKit switches scroll views to the system's
   preferred style, whose scroller takes room the engine gave the content. */
- (NSScrollerStyle)scrollerStyle { return NSScrollerStyleOverlay; }
- (void)setScrollerStyle:(NSScrollerStyle)style { [super setScrollerStyle:NSScrollerStyleOverlay]; }

/* The clip view leaves the classic bars' gutters to them. */
- (void)tile
{
    [super tile];
    double width = gutters[0], height = gutters[1];
    if (width > 0.0 || height > 0.0) {
        NSClipView *clip = self.contentView;
        NSRect frame = clip.frame;
        frame.size.width = fmax(frame.size.width - width, 0.0);
        frame.size.height = fmax(frame.size.height - height, 0.0);
        if (!self.isFlipped)
            frame.origin.y += height;
        clip.frame = frame;
    }
}

/* The clip view moved over the document (user or programmatic). */
- (void)clipBoundsChanged:(NSNotification *)notification
{
    if (!applying) {
        /* The user scrolled: an offset still waiting for its content is no
           longer wanted. */
        has_pending = false;
    }
    [self reportOffset];
    [self updateBar];
}

- (void)retile { [self tile]; }

/* The offset inside the scrollable range: the rubber band of an overscroll
   is a visual effect, not a position. */
- (pam_desktop_point)offset
{
    NSRect bounds = self.contentView.bounds;
    CGSize document = self.documentView ? self.documentView.frame.size : CGSizeZero;
    return (pam_desktop_point){
        (float)pab_clamp(bounds.origin.x, 0.0, fmax(document.width - bounds.size.width, 0.0)),
        (float)pab_clamp(bounds.origin.y, 0.0, fmax(document.height - bounds.size.height, 0.0)),
    };
}

- (void)extent:(bool)horizontal viewport:(double *)viewport content:(double *)length
{
    CGSize size = self.contentView.bounds.size;
    CGSize document = self.documentView ? self.documentView.frame.size : CGSizeZero;
    *viewport = horizontal ? size.width : size.height;
    *length = horizontal ? document.width : document.height;
}

/* Moves the viewport for the user (the classic bar's thumb). */
- (void)userScrollTo:(bool)horizontal value:(double)value
{
    NSClipView *clip = self.contentView;
    NSRect wanted = clip.bounds;
    if (horizontal)
        wanted.origin.x = value;
    else
        wanted.origin.y = value;
    NSPoint target = [clip constrainBoundsRect:wanted].origin;
    [clip scrollToPoint:target];
    [self reflectScrolledClipView:clip];
}

/* Which classic bars show: the content overflows the clip view left by the
   other bar (CSS 2.1 §11.1.1). Returns whether the gutters changed. */
- (bool)updateGutters
{
    CGSize size = self.frame.size;
    double across = 0.0, along = 0.0;
    bool found_across = false, found_along = false;
    for (PABScrollBar *bar in bars) {
        if (!bar->horizontal && !found_across) {
            across = bar->geometry.thickness;
            found_across = true;
        }
        if (bar->horizontal && !found_along) {
            along = bar->geometry.thickness;
            found_along = true;
        }
    }
    double next[2] = {0.0, 0.0};
    for (int i = 0; i < 3; i++) {
        double width = across > 0.0 && content.height > size.height - next[1] + 0.5 ? across : 0.0;
        double height = along > 0.0 && content.width > size.width - next[0] + 0.5 ? along : 0.0;
        next[0] = width;
        next[1] = height;
    }
    bool changed = next[0] != gutters[0] || next[1] != gutters[1];
    gutters[0] = next[0];
    gutters[1] = next[1];
    return changed;
}

/* Shows the track along the whole gutter of a bar (the corner between two
   bars belongs to the vertical one), with its edge lines. */
- (void)paintTrack:(NSArray<PABPlainView *> *)parts
          geometry:(pab_bar_geometry)geometry
        horizontal:(bool)horizontal
              size:(CGSize)size
{
    if (!has_track) {
        for (PABPlainView *part in parts)
            part.hidden = YES;
        return;
    }
    double thickness = geometry.thickness;
    CGRect frame;
    if (horizontal) {
        double y = self.isFlipped ? size.height - thickness : 0.0;
        frame = CGRectMake(0.0, y, fmax(size.width - gutters[0], 0.0), thickness);
    } else {
        frame = CGRectMake(size.width - thickness, 0.0, thickness, size.height);
    }
    /* Across the bar: the content side first, the outer edge last. */
    CGRect (^line)(double) = ^CGRect(double across) {
      if (horizontal) {
          double y = self.isFlipped ? frame.origin.y + across : frame.origin.y + thickness - 1.0 - across;
          return CGRectMake(frame.origin.x, y, frame.size.width, 1.0);
      }
      return CGRectMake(frame.origin.x + across, frame.origin.y, 1.0, frame.size.height);
    };
    bool has[3] = {true, track.has_inner, track.has_outer};
    pam_desktop_color colors[3] = {track.fill, track.inner, track.outer};
    CGRect rects[3] = {frame, line(0.0), line(thickness - 1.0)};
    for (NSUInteger i = 0; i < parts.count && i < 3; i++) {
        PABPlainView *part = parts[i];
        CALayer *layer = part.layer;
        if (has[i] && layer) {
            part.frame = rects[i];
            CGColorRef cg = cg_color(colors[i]);
            layer.backgroundColor = cg;
            CGColorRelease(cg);
            part.hidden = NO;
        } else {
            part.hidden = YES;
        }
    }
}

/* Places each classic bar's thumb in its gutter (proportional, at least 40
   points long); hidden while everything fits. */
- (void)updateBar
{
    NSArray<PABScrollBar *> *all = [bars copy];
    NSArray<NSArray<PABPlainView *> *> *parts = [tracks copy];
    CGSize size = self.frame.size;
    /* The default bar takes the scheme of the page around it, which may only
       be known once the scroll view is in place. */
    bool known = false;
    bool dark = default_bar ? backdrop_is_dark(self, &known) : false;
    if (default_bar && known) {
        pam_desktop_color thumb;
        track = default_bar_colors(dark, &thumb);
        has_track = true;
        for (PABScrollBar *bar in all)
            [bar style:bar->geometry color:thumb horizontal:bar->horizontal];
    }
    for (NSUInteger index = 0; index < all.count; index++) {
        PABScrollBar *bar = all[index];
        NSArray<PABPlainView *> *part = index < parts.count ? parts[index] : nil;
        bool horizontal = bar->horizontal;
        double viewport, length;
        [self extent:horizontal viewport:&viewport content:&length];
        pab_bar_geometry geometry = bar->geometry;
        bool shown = (horizontal ? gutters[1] : gutters[0]) > 0.0;
        if (!shown || length <= viewport + 0.5 || viewport <= 0.0) {
            bar.hidden = YES;
            for (PABPlainView *piece in part)
                piece.hidden = YES;
            continue;
        }
        if (part)
            [self paintTrack:part geometry:geometry horizontal:horizontal size:size];
        double margin = geometry.margin;
        double run = fmax(viewport - 2.0 * margin, 0.0);
        double thumb = fmin(fmax(run * viewport / length, 40.0), run);
        pam_desktop_point offset = [self offset];
        double at = (double)(horizontal ? offset.x : offset.y);
        double along = margin + (run - thumb) * at / (length - viewport);
        double edge = geometry.thickness - geometry.outer - geometry.thumb;
        CGRect frame;
        if (horizontal) {
            double y = self.isFlipped ? size.height - geometry.thickness + edge : geometry.outer;
            frame = CGRectMake(along, y, thumb, geometry.thumb);
        } else {
            double y = self.isFlipped ? along : size.height - along - thumb;
            frame = CGRectMake(size.width - geometry.thickness + edge, y, geometry.thumb, thumb);
        }
        bar.frame = frame;
        bar.hidden = NO;
    }
}

- (void)reportOffset
{
    pam_desktop_point offset = [self offset];
    if (reported.x != offset.x || reported.y != offset.y) {
        reported = offset;
        pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_SCROLL_CHANGED};
        event.u.scroll_changed.id = node_id;
        event.u.scroll_changed.offset = offset;
        events_push(&event);
    }
}
@end

@implementation PABScrollHost {
    PABScrollView *scroll;
    PABPlainView *document;
    bool horizontal;
    /* `overflow: auto`: the document follows the content on both axes. */
    bool both;
    pam_desktop_size content;
}

- (instancetype)initWithId:(pam_desktop_node_id)nodeId parent:(NSView *)parent
{
    if (!(self = [super init]))
        return nil;
    scroll = [[PABScrollView alloc] initWithFrame:NSZeroRect];
    scroll->node_id = nodeId;
    scroll->enabled = true;
    scroll->bars = [NSMutableArray new];
    scroll->tracks = [NSMutableArray new];
    /* The node's own view paints the background and the border. */
    scroll.drawsBackground = NO;
    scroll.borderType = NSNoBorder;
    scroll.autohidesScrollers = YES;
    scroll.scrollerStyle = NSScrollerStyleOverlay;
    /* The engine already accounts for the title bar. */
    scroll.automaticallyAdjustsContentInsets = NO;
    document = [[PABPlainView alloc] initWithFrame:NSZeroRect];
    scroll.documentView = document;
    NSClipView *clip = scroll.contentView;
    clip.drawsBackground = NO;
    clip.postsBoundsChangedNotifications = YES;
    [NSNotificationCenter.defaultCenter addObserver:scroll
                                           selector:@selector(clipBoundsChanged:)
                                               name:NSViewBoundsDidChangeNotification
                                             object:clip];
    [parent addSubview:scroll];
    pam_desktop_scroll_config config = {.enabled = true, .shows_indicators = true};
    [self configure:&config];
    return self;
}

- (PABPlainView *)document { return document; }
- (NSView *)view { return scroll; }

/* Runs a change of the host's own: the bounds changes it causes are not the
   user's. */
- (void)programmatic:(void (^)(void))change
{
    bool nested = scroll->applying;
    scroll->applying = true;
    change();
    scroll->applying = nested;
}

/* The document is as long as the content along the scrolling axis and
   exactly as wide as the clip view across it. */
- (void)layoutDocument
{
    scroll->content = cg_size(content);
    PABScrollView *view = scroll;
    if ([scroll updateGutters])
        [self programmatic:^{
          [view retile];
        }];
    CGSize clip = scroll.contentView.frame.size;
    pam_desktop_size viewport = {(float)clip.width, (float)clip.height};
    pam_desktop_size size;
    if (both)
        size = (pam_desktop_size){fmaxf(content.width, viewport.width), fmaxf(content.height, viewport.height)};
    else if (horizontal)
        size = (pam_desktop_size){fmaxf(content.width, viewport.width), viewport.height};
    else
        size = (pam_desktop_size){viewport.width, fmaxf(content.height, viewport.height)};
    PABPlainView *doc = document;
    [self programmatic:^{
      [doc setFrameSize:cg_size(size)];
    }];
    [scroll updateBar];
    /* An offset asked for earlier may be reachable now. */
    if (scroll->has_pending && [self moveTo:scroll->pending animated:false])
        scroll->has_pending = false;
}

- (void)setViewport:(pam_desktop_size)size
{
    PABScrollView *view = scroll;
    [self programmatic:^{
      view.frame = CGRectMake(0, 0, (CGFloat)size.width, (CGFloat)size.height);
    }];
    [self layoutDocument];
}

- (void)setContent:(pam_desktop_size)size
{
    content = size;
    [self layoutDocument];
}

- (void)configure:(const pam_desktop_scroll_config *)config
{
    horizontal = config->horizontal;
    both = config->both;
    scroll->enabled = config->enabled;
    bool indicators = config->enabled && config->shows_indicators &&
                      (!config->has_scrollbar_thickness || config->scrollbar_thickness > 0.0f);
    /* A bar in a reserved gutter is classic, like Chromium's with legacy
       scrollers. Without a gutter the system's overlay scroller stays. */
    bool styled = config->has_scrollbar_thickness || config->has_scrollbar_color;
    bool classic = indicators && config->reserved_gutter;
    bool default_bar = classic && !styled;
    scroll->default_bar = default_bar;
    bool has_style = classic;
    pab_bar_geometry geometry = {0};
    pam_desktop_color color = {0, 0, 0, 0};
    bool known;
    if (classic) {
        if (default_bar) {
            bool dark = backdrop_is_dark(scroll, &known);
            geometry = bar_geometry_for_config(false, 0.0f, 0.0f);
            default_bar_colors(known && dark, &color);
        } else {
            geometry = bar_geometry_for_config(config->has_scrollbar_thickness, config->scrollbar_thickness,
                                               config->thumb_inset);
            /* Without `scrollbar-color`: a neutral grey that reads on light
               and dark pages alike. */
            color = config->has_scrollbar_color ? config->scrollbar_color : (pam_desktop_color){128, 128, 128, 140};
        }
    }
    if (default_bar) {
        bool dark = backdrop_is_dark(scroll, &known);
        pam_desktop_color thumb;
        scroll->track = default_bar_colors(known && dark, &thumb);
        scroll->has_track = true;
    } else if (classic && config->has_scrollbar_track) {
        scroll->track = (track_style){config->scrollbar_track, false, false, {0, 0, 0, 0}, {0, 0, 0, 0}};
        scroll->has_track = true;
    } else {
        scroll->has_track = false;
    }
    bool axes_both[2] = {false, true}, axes_h[1] = {true}, axes_v[1] = {false};
    const bool *axes = config->both ? axes_both : config->horizontal ? axes_h : axes_v;
    size_t count = config->both ? 2 : 1;
    [self setClassicBars:axes count:classic ? count : 0 hasStyle:has_style geometry:geometry color:color];
    scroll.hasVerticalScroller = indicators && (config->both || !config->horizontal) && !classic;
    scroll.hasHorizontalScroller = indicators && (config->both || config->horizontal) && !classic;
    NSScrollElasticity along = NSScrollElasticityAutomatic, across = NSScrollElasticityNone;
    scroll.verticalScrollElasticity = config->horizontal && !config->both ? across : along;
    scroll.horizontalScrollElasticity = config->horizontal || config->both ? along : across;
    [self layoutDocument];
}

- (void)setClassicBars:(const bool *)axes
                 count:(size_t)count
              hasStyle:(bool)has_style
              geometry:(pab_bar_geometry)geometry
                 color:(pam_desktop_color)color
{
    NSMutableArray<PABScrollBar *> *bars = scroll->bars;
    while (bars.count > count) {
        [bars.lastObject removeFromSuperview];
        [bars removeLastObject];
    }
    while (bars.count < count) {
        PABScrollBar *bar = [[PABScrollBar alloc] initWithScroll:scroll];
        [scroll addSubview:bar];
        [bars addObject:bar];
    }
    NSMutableArray<NSArray<PABPlainView *> *> *tracks = scroll->tracks;
    while (tracks.count > count) {
        for (PABPlainView *part in tracks.lastObject)
            [part removeFromSuperview];
        [tracks removeLastObject];
    }
    while (tracks.count < count) {
        NSArray<PABPlainView *> *track = @[
            [[PABPlainView alloc] initWithFrame:NSZeroRect], [[PABPlainView alloc] initWithFrame:NSZeroRect],
            [[PABPlainView alloc] initWithFrame:NSZeroRect]
        ];
        for (PABPlainView *part in track) {
            part.hidden = YES;
            [scroll addSubview:part positioned:NSWindowBelow relativeTo:bars[tracks.count]];
        }
        [tracks addObject:track];
    }
    if (has_style)
        for (size_t i = 0; i < count; i++)
            [bars[i] style:geometry color:color horizontal:axes[i]];
    PABScrollView *view = scroll;
    if ([scroll updateGutters])
        [self programmatic:^{
          [view retile];
        }];
    [scroll updateBar];
}

/* Moves the viewport as close to `offset` as the content allows. Returns
   whether it got there. */
- (bool)moveTo:(pam_desktop_point)offset animated:(bool)animated
{
    NSClipView *clip = scroll.contentView;
    NSRect wanted = clip.bounds;
    wanted.origin = cg_point(offset);
    NSPoint target = [clip constrainBoundsRect:wanted].origin;
    PABScrollView *view = scroll;
    [self programmatic:^{
      if (animated) {
          /* Implicit animation of the layer-backed clip view. */
          [NSAnimationContext beginGrouping];
          NSAnimationContext *context = NSAnimationContext.currentContext;
          context.duration = 0.25;
          context.allowsImplicitAnimation = YES;
          [clip setBoundsOrigin:target];
          [NSAnimationContext endGrouping];
      } else {
          [clip scrollToPoint:target];
      }
      [view reflectScrolledClipView:clip];
    }];
    return fabs(target.x - wanted.origin.x) <= 0.5 && fabs(target.y - wanted.origin.y) <= 0.5;
}

/* An offset beyond the content laid out so far is remembered and lands as
   soon as the content reaches it. */
- (void)scrollTo:(pam_desktop_point)offset animated:(bool)animated
{
    pam_desktop_point target = {fmaxf(offset.x, 0.0f), fmaxf(offset.y, 0.0f)};
    bool reached = [self moveTo:target animated:animated];
    scroll->has_pending = !reached;
    scroll->pending = target;
}

- (void)destroy
{
    [NSNotificationCenter.defaultCenter removeObserver:scroll];
    for (PABScrollBar *bar in scroll->bars)
        [bar removeFromSuperview];
    [scroll->bars removeAllObjects];
    for (NSArray<PABPlainView *> *track in scroll->tracks)
        for (PABPlainView *part in track)
            [part removeFromSuperview];
    [scroll->tracks removeAllObjects];
    [scroll removeFromSuperview];
}
@end
