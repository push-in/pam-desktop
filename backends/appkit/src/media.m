/* media.rs: audio and video with AVFoundation. The video shows in a
 * layer-hosting view around an AVPlayerLayer, or in AVKit's player view
 * when the node asks for controls. */
#import "media.h"
#import "values.h"

#import <AVFoundation/AVFoundation.h>
#import <AVKit/AVKit.h>

/* Units per second of the times handed to the player. */
static const int32_t TIMESCALE = 600;

pam_desktop_rect surface_frame(pam_desktop_size bounds, pam_desktop_image_fit fit, pam_desktop_size natural)
{
    bool own_size = (fit == PAM_DESKTOP_IMAGE_FIT_CENTER || fit == PAM_DESKTOP_IMAGE_FIT_REPEAT) &&
                    natural.width > 0.0f && natural.height > 0.0f && natural.width <= bounds.width &&
                    natural.height <= bounds.height;
    if (own_size)
        return (pam_desktop_rect){floorf((bounds.width - natural.width) / 2.0f),
                                  floorf((bounds.height - natural.height) / 2.0f), natural.width, natural.height};
    return (pam_desktop_rect){0.0f, 0.0f, bounds.width, bounds.height};
}

static double seconds(CMTime time)
{
    double value = CMTimeGetSeconds(time);
    return isfinite(value) ? fmax(value, 0.0) : 0.0;
}

static CMTime media_time(double value) { return CMTimeMakeWithSeconds(fmax(value, 0.0), TIMESCALE); }

/* State shared with the observer of the player. */
@interface PABMediaShared : NSObject {
  @public
    pam_desktop_node_id node_id;
    AVPlayer *player;
    /* What shows the video: a layer-hosting view around a player layer, or
       AVKit's player view with its inline controls. */
    NSView *surface_view;
    AVPlayerLayer *surface_layer;
    AVPlayerView *surface_controls;
    /* Position to start at once the item is ready, in seconds. */
    double start_at;
    bool play_when_ready;
    float rate;
    bool looping;
    /* What was reported, to report each change once. */
    bool ready, failed, rendered, buffering, playing;
    /* Playback reached the end and nothing moved it since. */
    bool ended;
    pam_desktop_size bounds;
    pam_desktop_image_fit fit;
    pam_desktop_size natural;
}
@end

@implementation PABMediaShared
- (bool)hasSurface { return surface_view != nil || surface_controls != nil; }
- (NSView *)surfaceView { return surface_controls ?: surface_view; }
/* The object whose readyForDisplay tells that a frame is on screen. */
- (NSObject *)display { return surface_controls ?: (NSObject *)surface_layer; }
- (bool)readyForDisplay
{
    return surface_controls ? surface_controls.readyForDisplay : surface_layer.readyForDisplay;
}
- (void)setSurfacePlayer:(nullable AVPlayer *)value
{
    if (surface_controls)
        surface_controls.player = value;
    else
        surface_layer.player = value;
}

- (void)emit:(pam_desktop_media_event)media
{
    pam_desktop_backend_event event = {.kind = PAM_DESKTOP_EVENT_MEDIA};
    event.u.media.id = node_id;
    event.u.media.event = media;
    events_push(&event);
}

- (void)emitKind:(pam_desktop_media_event_kind)kind flag:(bool)flag
{
    pam_desktop_media_event media = {.kind = kind, .flag = flag, .message = {"", 0}};
    [self emit:media];
}

- (void)emitFailure:(NSString *)message
{
    pam_desktop_media_event media = {.kind = PAM_DESKTOP_MEDIA_FAILED};
    media.message = pab_str(message);
    [self emit:media];
}

/* Puts the surface where the fit, the box and the video say. */
- (void)placeSurface
{
    if (![self hasSurface])
        return;
    pam_desktop_image_fit chosen = surface_controls ? PAM_DESKTOP_IMAGE_FIT_CONTAIN : fit;
    pam_desktop_rect frame = surface_frame(bounds, chosen, natural);
    [self surfaceView].frame = CGRectMake((CGFloat)frame.x, (CGFloat)frame.y, (CGFloat)frame.width, (CGFloat)frame.height);
}

- (void)seek:(AVPlayer *)target position:(double)position
{
    ended = false;
    CMTime exact = media_time(0.0);
    [target seekToTime:media_time(position) toleranceBefore:exact toleranceAfter:exact];
}

/* Compares the player with what was last reported and reports the
   differences. Called for every observed change. */
- (void)refresh
{
    AVPlayer *current = player;
    if (!current)
        return;
    AVPlayerItem *item = current.currentItem;
    float speed = current.rate;
    AVPlayerTimeControlStatus control = current.timeControlStatus;
    if (item) {
        AVPlayerItemStatus status = item.status;
        if (status == AVPlayerItemStatusReadyToPlay && !ready) {
            ready = true;
            CGSize size = item.presentationSize;
            pam_desktop_media_event media = {.kind = PAM_DESKTOP_MEDIA_READY, .message = {"", 0}};
            media.width = pab_u32(fmax(size.width, 0.0));
            media.height = pab_u32(fmax(size.height, 0.0));
            media.duration = seconds(item.duration);
            [self emit:media];
            natural = (pam_desktop_size){(float)fmax(size.width, 0.0), (float)fmax(size.height, 0.0)};
            [self placeSurface];
            if (start_at > 0.0)
                [self seek:current position:start_at];
            if (play_when_ready)
                current.rate = rate;
        } else if (status == AVPlayerItemStatusFailed && !failed) {
            failed = true;
            NSString *reason = item.error.localizedDescription ?: @"";
            [self emitFailure:[NSString stringWithFormat:@"Media playback failed (%@)", reason]];
        }
    }
    if (!ready)
        return;
    bool waiting = control == AVPlayerTimeControlStatusWaitingToPlayAtSpecifiedRate;
    if (buffering != waiting) {
        buffering = waiting;
        [self emitKind:PAM_DESKTOP_MEDIA_BUFFERING flag:waiting];
    }
    bool now_playing = speed != 0.0f;
    if (playing != now_playing) {
        playing = now_playing;
        [self emitKind:PAM_DESKTOP_MEDIA_PLAYING flag:now_playing];
    }
    bool shows = [self hasSurface] && [self readyForDisplay];
    bool has_video = item && item.presentationSize.width > 0.0;
    if (shows && has_video && !rendered) {
        rendered = true;
        [self emitKind:PAM_DESKTOP_MEDIA_RENDERED flag:false];
    }
}

- (void)reachedEnd
{
    AVPlayer *current = player;
    if (!current)
        return;
    if (looping) {
        [self seek:current position:0.0];
    } else {
        ended = true;
        [self emitKind:PAM_DESKTOP_MEDIA_ENDED flag:false];
    }
}
@end

@interface PABMediaObserver : NSObject {
  @public
    PABMediaShared *shared;
}
@end

@implementation PABMediaObserver
/* Key-value observation of the player, its item and its surface. */
- (void)observeValueForKeyPath:(NSString *)keyPath
                      ofObject:(id)object
                        change:(NSDictionary<NSKeyValueChangeKey, id> *)change
                       context:(void *)context
{
    if (NSThread.isMainThread)
        [shared refresh];
    else
        [self performSelectorOnMainThread:@selector(refresh:) withObject:nil waitUntilDone:NO];
}

- (void)refresh:(id)argument { [shared refresh]; }
@end

@implementation PABMediaHost {
    PABMediaShared *shared;
    PABMediaObserver *observer;
    /* Objects and key paths the observer is registered on. */
    NSMutableArray<NSObject *> *observed_objects;
    NSMutableArray<NSString *> *observed_keys;
    /* Notification registrations of the current item. */
    NSMutableArray<id> *tokens;
    /* What the player was last asked to be. */
    bool has_state;
    pam_desktop_media_state state;
    pam_desktop_size size;
}

- (instancetype)initWithId:(pam_desktop_node_id)nodeId
{
    if ((self = [super init])) {
        shared = [PABMediaShared new];
        shared->node_id = nodeId;
        shared->rate = 1.0f;
        shared->fit = PAM_DESKTOP_IMAGE_FIT_CONTAIN;
        observer = [PABMediaObserver new];
        observer->shared = shared;
        observed_objects = [NSMutableArray new];
        observed_keys = [NSMutableArray new];
        tokens = [NSMutableArray new];
    }
    return self;
}

- (NSView *)view { return [shared hasSurface] ? [shared surfaceView] : nil; }

- (void)observe:(NSObject *)object key:(NSString *)key
{
    [object addObserver:observer forKeyPath:key options:NSKeyValueObservingOptionNew context:NULL];
    [observed_objects addObject:object];
    [observed_keys addObject:key];
}

/* Unregisters every observation `keep` refuses. */
- (void)unobserve:(bool (^)(NSString *key))keep
{
    for (NSUInteger i = observed_keys.count; i-- > 0;) {
        if (keep(observed_keys[i]))
            continue;
        [observed_objects[i] removeObserver:observer forKeyPath:observed_keys[i]];
        [observed_objects removeObjectAtIndex:i];
        [observed_keys removeObjectAtIndex:i];
    }
}

/* Shows the video with or without the system's controls. */
- (void)setSurface:(bool)controls parent:(NSView *)parent
{
    if ([shared hasSurface] && (shared->surface_controls != nil) == controls)
        return;
    [self removeSurface];
    AVPlayer *player = shared->player;
    NSView *view;
    if (controls) {
        AVPlayerView *player_view = [[AVPlayerView alloc] initWithFrame:NSZeroRect];
        player_view.controlsStyle = AVPlayerViewControlsStyleInline;
        player_view.player = player;
        shared->surface_controls = player_view;
        view = player_view;
    } else {
        AVPlayerLayer *layer = [AVPlayerLayer playerLayerWithPlayer:player];
        view = [[NSView alloc] initWithFrame:NSZeroRect];
        view.layer = layer;
        view.wantsLayer = YES;
        shared->surface_view = view;
        shared->surface_layer = layer;
    }
    view.frame = CGRectMake(0, 0, (CGFloat)size.width, (CGFloat)size.height);
    [parent addSubview:view positioned:NSWindowBelow relativeTo:nil];
    [self observe:[shared display] key:@"readyForDisplay"];
    [shared placeSurface];
    shared->rendered = false;
}

- (void)removeSurface
{
    [self unobserve:^bool(NSString *key) {
      return ![key isEqualToString:@"readyForDisplay"];
    }];
    if ([shared hasSurface]) {
        NSView *view = [shared surfaceView];
        [shared setSurfacePlayer:nil];
        shared->surface_view = nil;
        shared->surface_layer = nil;
        shared->surface_controls = nil;
        [view removeFromSuperview];
    }
}

/* Stops the player and frees its decoder. */
- (void)releasePlayer
{
    [self unobserve:^bool(NSString *key) {
      return [key isEqualToString:@"readyForDisplay"];
    }];
    for (id token in tokens)
        [NSNotificationCenter.defaultCenter removeObserver:token];
    [tokens removeAllObjects];
    AVPlayer *player = shared->player;
    shared->player = nil;
    if (player) {
        [player pause];
        [player replaceCurrentItemWithPlayerItem:nil];
    }
    if ([shared hasSurface])
        [shared setSurfacePlayer:nil];
    shared->ready = false;
    shared->failed = false;
    shared->rendered = false;
    shared->buffering = false;
    shared->playing = false;
    shared->ended = false;
    shared->natural = (pam_desktop_size){0.0f, 0.0f};
}

- (void)open:(const pam_desktop_media_state *)source
{
    NSURL *url = source->source_kind == PAM_DESKTOP_MEDIA_SOURCE_FILE
                     ? [NSURL fileURLWithPath:ns_string(source->source)]
                     : [NSURL URLWithString:ns_string(source->source)];
    if (!url) {
        [shared emitFailure:@"Media playback failed (the address is not valid)"];
        return;
    }
    AVPlayerItem *item = [AVPlayerItem playerItemWithURL:url];
    AVPlayer *player = [AVPlayer playerWithPlayerItem:item];
    shared->player = player;
    [self observe:item key:@"status"];
    [self observe:player key:@"rate"];
    [self observe:player key:@"timeControlStatus"];
    NSNotificationCenter *center = NSNotificationCenter.defaultCenter;
    NSOperationQueue *queue = NSOperationQueue.mainQueue;
    PABMediaShared *owner = shared;
    [tokens addObject:[center addObserverForName:AVPlayerItemDidPlayToEndTimeNotification
                                          object:item
                                           queue:queue
                                      usingBlock:^(NSNotification *note) {
                                        [owner reachedEnd];
                                      }]];
    [tokens addObject:[center addObserverForName:AVPlayerItemFailedToPlayToEndTimeNotification
                                          object:item
                                           queue:queue
                                      usingBlock:^(NSNotification *note) {
                                        if (!owner->failed) {
                                            owner->failed = true;
                                            [owner emitFailure:@"Media playback failed (the stream stopped)"];
                                        }
                                      }]];
    if ([shared hasSurface])
        [shared setSurfacePlayer:player];
}

- (void)layout:(pam_desktop_size)next
{
    size = next;
    shared->bounds = next;
    [shared placeSurface];
}

- (void)apply:(const pam_desktop_media_state *)next parent:(NSView *)parent
{
    bool source_changed = !has_state || !media_source_eq(&state, next);
    bool seek_changed = has_state && state.seek_serial != next->seek_serial;
    bool rate_changed = has_state && state.rate != next->rate;
    shared->rate = pab_clampf(next->rate, 0.25f, 4.0f);
    shared->looping = next->looping;
    bool has_source = next->source_kind != PAM_DESKTOP_MEDIA_SOURCE_NONE;
    if (source_changed) {
        [self releasePlayer];
        shared->start_at = fmax(next->seek_position, 0.0);
        if (has_source)
            [self open:next];
    }
    shared->play_when_ready = next->playing;
    if (has_source)
        [self setSurface:next->controls parent:parent];
    else
        [self removeSurface];
    if ([shared hasSurface]) {
        AVLayerVideoGravity gravity = next->fit == PAM_DESKTOP_IMAGE_FIT_COVER  ? AVLayerVideoGravityResizeAspectFill
                                      : next->fit == PAM_DESKTOP_IMAGE_FIT_FILL ? AVLayerVideoGravityResize
                                                                                 : AVLayerVideoGravityResizeAspect;
        if (shared->surface_controls)
            shared->surface_controls.videoGravity = gravity;
        else
            shared->surface_layer.videoGravity = gravity;
    }
    shared->fit = next->fit;
    [shared placeSurface];
    if (has_state)
        media_state_clear(&state);
    media_state_copy(&state, next);
    has_state = true;
    AVPlayer *player = shared->player;
    if (!player)
        return;
    player.actionAtItemEnd = next->looping ? AVPlayerActionAtItemEndNone : AVPlayerActionAtItemEndPause;
    player.muted = next->muted;
    player.volume = pab_clampf(next->volume, 0.0f, 1.0f);
    if ([player respondsToSelector:@selector(setDefaultRate:)]) {
        if (@available(macOS 13.0, *))
            player.defaultRate = shared->rate;
    }
    if (seek_changed && !source_changed) {
        if (shared->ready)
            [shared seek:player position:next->seek_position];
        else
            shared->start_at = fmax(next->seek_position, 0.0);
    }
    if (shared->ready) {
        bool playing = player.rate != 0.0f;
        if (next->playing && (!playing || rate_changed)) {
            if (shared->ended)
                [shared seek:player position:0.0];
            player.rate = shared->rate;
        } else if (!next->playing && playing) {
            [player pause];
        }
    }
}

- (bool)position:(double *)position duration:(double *)duration
{
    AVPlayer *player = shared->player;
    if (!player || !shared->ready)
        return false;
    AVPlayerItem *item = player.currentItem;
    *duration = item ? seconds(item.duration) : 0.0;
    *position = seconds(player.currentTime);
    return true;
}

- (void)destroy
{
    [self releasePlayer];
    [self removeSurface];
}

/* The observer must not outlive its registrations. */
- (void)dealloc
{
    [self destroy];
    if (has_state)
        media_state_clear(&state);
}
@end
